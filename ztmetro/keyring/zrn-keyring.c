/*
 * zrn-keyring: opens the session's Secret Service keyring with the lock
 * screen's passcode, so apps that keep secrets there (libsecret: ZapFast,
 * browsers, mail) find it unlocked after the first unlock of the screen.
 *
 *   zrn-keyring unlock [--collection NAME]   stdin: the passcode
 *   zrn-keyring change [--collection NAME]   stdin: old passcode, NUL, new
 *
 * The passcode only ever comes on stdin and goes to gnome-keyring-daemon
 * over the session bus, through its InternalUnsupportedGuiltRiddenInterface
 * (the same calls a PAM login uses): no prompt is ever shown. An empty
 * passcode (none set on the lock) makes or opens an unprotected keyring
 * (NOPASS below), and says so in the log.
 *
 * unlock: makes the keyring (and the "default" alias) when there is none,
 * opens it when it is locked, and leaves it alone when it is open. When
 * the passcode does not open it but NOPASS does (it was made before a
 * passcode was set), it opens it and moves it to the passcode.
 *
 * Does nothing (exit 0) when gnome-keyring is not installed. Never prints
 * the passcode; the buffers are wiped before exit.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <systemd/sd-bus.h>

#define DAEMON		"/usr/bin/gnome-keyring-daemon"
#define SVC		"org.freedesktop.secrets"
#define SVC_PATH	"/org/freedesktop/secrets"
#define SVC_IF		"org.freedesktop.Secret.Service"
#define COLL_IF		"org.freedesktop.Secret.Collection"
#define GUILT_IF	"org.gnome.keyring.InternalUnsupportedGuiltRiddenInterface"
#define SECRET_MAX	512
/* No passcode on the lock: the keyring gets this well-known password, not
 * an empty one. gnome-keyring keeps an empty-password keyring in the clear
 * and then refuses to give it a password later; this one is just as open
 * (and logged as unprotected) but moves to a passcode once one is set. */
#define NOPASS		"zrn-no-passcode"

static char buf[2 * SECRET_MAX + 2];
static const char *coll = "login";

static void logm(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logm(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "zrn-keyring: ");
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static void wipe_exit(int code)
{
	explicit_bzero(buf, sizeof(buf));
	exit(code);
}

/* the (oayays) Secret struct for a plain session */
static int append_secret(sd_bus_message *m, const char *session, const char *s)
{
	int r = sd_bus_message_open_container(m, 'r', "oayays");
	if (r >= 0) r = sd_bus_message_append(m, "o", session);
	if (r >= 0) r = sd_bus_message_append_array(m, 'y', "", 0);
	if (r >= 0) r = sd_bus_message_append_array(m, 'y', s, strlen(s));
	if (r >= 0) r = sd_bus_message_append(m, "s", "text/plain");
	if (r >= 0) r = sd_bus_message_close_container(m);
	return r;
}

/* a call with one or two secrets after a leading argument; 0, or -errno with
 * the D-Bus error name in err */
static int guilt_call(sd_bus *bus, const char *session, const char *method, const char *path,
		      const char *s1, const char *s2, sd_bus_error *err, sd_bus_message **reply)
{
	sd_bus_message *m = NULL;
	int r = sd_bus_message_new_method_call(bus, &m, SVC, SVC_PATH, GUILT_IF, method);
	if (r < 0) return r;
	sd_bus_message_sensitive(m);
	if (path) r = sd_bus_message_append(m, "o", path);
	else {
		/* CreateWithMasterPassword: a{sv} of the collection's properties */
		/* the label becomes the object path and the file name: login.keyring */
		r = sd_bus_message_append(m, "a{sv}", 1, COLL_IF ".Label", "s", coll);
	}
	if (r >= 0) r = append_secret(m, session, s1);
	if (r >= 0 && s2) r = append_secret(m, session, s2);
	if (r >= 0) r = sd_bus_call(bus, m, 25 * 1000000ULL, err, reply);
	sd_bus_message_unref(m);
	return r;
}

/* 1 locked, 0 open, -ENOENT no such keyring */
static int coll_locked(sd_bus *bus, const char *path)
{
	sd_bus_error err = SD_BUS_ERROR_NULL;
	int locked = 0;
	int r = sd_bus_get_property_trivial(bus, SVC, path, COLL_IF, "Locked", &err, 'b', &locked);
	if (r < 0) {
		r = sd_bus_error_has_name(&err, "org.freedesktop.DBus.Error.UnknownObject") ||
		    sd_bus_error_has_name(&err, "org.freedesktop.DBus.Error.UnknownMethod") ||
		    sd_bus_error_has_name(&err, "org.freedesktop.DBus.Error.UnknownInterface") ? -ENOENT : r;
		if (r != -ENOENT) logm("cannot read %s: %s", path, err.message ? err.message : strerror(-r));
		sd_bus_error_free(&err);
		return r;
	}
	return locked ? 1 : 0;
}

static const char *key(const char *pass) { return pass[0] ? pass : NOPASS; }

static int do_unlock(sd_bus *bus, const char *session, const char *path, const char *pass)
{
	sd_bus_error err = SD_BUS_ERROR_NULL;
	int st = coll_locked(bus, path);
	if (st == 0) { logm("%s: already open", coll); return 0; }
	if (st == -ENOENT) {
		sd_bus_message *reply = NULL;
		int r = guilt_call(bus, session, "CreateWithMasterPassword", NULL, key(pass), NULL, &err, &reply);
		if (r < 0) {
			logm("%s: cannot make it: %s", coll, err.message ? err.message : strerror(-r));
			sd_bus_error_free(&err);
			return 1;
		}
		const char *made = NULL;
		if (sd_bus_message_read(reply, "o", &made) >= 0 && made && !strcmp(coll, "login")) {
			r = sd_bus_call_method(bus, SVC, SVC_PATH, SVC_IF, "SetAlias", &err, NULL, "so", "default", made);
			if (r < 0) logm("cannot make it the default: %s", err.message ? err.message : strerror(-r));
			sd_bus_error_free(&err);
		}
		logm("%s: made%s", coll, pass[0] ? "" : " UNPROTECTED (no passcode on the lock)");
		sd_bus_message_unref(reply);
		return 0;
	}
	if (st < 0) return 1;
	int r = guilt_call(bus, session, "UnlockWithMasterPassword", path, key(pass), NULL, &err, NULL);
	if (r >= 0) {
		logm("%s: opened%s", coll, pass[0] ? "" : " (unprotected: no passcode on the lock)");
		sd_bus_error_free(&err);
		return 0;
	}
	logm("%s: the passcode does not open it: %s", coll, err.message ? err.message : strerror(-r));
	sd_bus_error_free(&err);
	if (!pass[0]) return 1;
	/* made before a passcode was set (and the change then missed): open it
	 * with the no-passcode password, then move it to the passcode */
	if (guilt_call(bus, session, "UnlockWithMasterPassword", path, NOPASS, NULL, &err, NULL) < 0) {
		sd_bus_error_free(&err);
		logm("%s: stays locked (its password is not the lock's passcode)", coll);
		return 1;
	}
	sd_bus_error_free(&err);
	r = guilt_call(bus, session, "ChangeWithMasterPassword", path, NOPASS, key(pass), &err, NULL);
	if (r < 0) logm("%s: opened, still unprotected: %s", coll, err.message ? err.message : strerror(-r));
	else logm("%s: opened and moved to the passcode", coll);
	sd_bus_error_free(&err);
	return 0;
}

static int do_change(sd_bus *bus, const char *session, const char *path, const char *old, const char *new)
{
	sd_bus_error err = SD_BUS_ERROR_NULL;
	if (coll_locked(bus, path) == -ENOENT) return do_unlock(bus, session, path, new);
	int r = guilt_call(bus, session, "ChangeWithMasterPassword", path, key(old), key(new), &err, NULL);
	if (r < 0) {
		logm("%s: cannot change its password: %s", coll, err.message ? err.message : strerror(-r));
		sd_bus_error_free(&err);
		return 1;
	}
	logm("%s: password changed%s", coll, new[0] ? "" : ", now UNPROTECTED (no passcode on the lock)");
	return 0;
}

int main(int argc, char **argv)
{
	if (argc < 2 || (strcmp(argv[1], "unlock") && strcmp(argv[1], "change"))) {
		fprintf(stderr, "usage: zrn-keyring unlock|change [--collection NAME] < secret\n");
		return 2;
	}
	bool change = !strcmp(argv[1], "change");
	for (int i = 2; i < argc; i++) {
		if (!strcmp(argv[i], "--collection") && i + 1 < argc) coll = argv[++i];
		else { fprintf(stderr, "zrn-keyring: unknown option %s\n", argv[i]); return 2; }
	}
	for (const char *c = coll; *c; c++)
		if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) {
			fprintf(stderr, "zrn-keyring: bad collection name\n");
			return 2;
		}
	mlock(buf, sizeof(buf));
	size_t n = 0;
	for (;;) {
		ssize_t k = read(0, buf + n, sizeof(buf) - 1 - n);
		if (k < 0 && errno == EINTR) continue;
		if (k <= 0) break;
		n += (size_t)k;
		if (n >= sizeof(buf) - 1) { logm("secret too long"); wipe_exit(1); }
	}
	buf[n] = 0;
	const char *old = buf, *new = buf;
	if (change) {
		char *z = memchr(buf, 0, n);
		if (!z) { logm("change wants old NUL new on stdin"); wipe_exit(2); }
		new = z + 1;
	}
	if (strlen(old) > SECRET_MAX || strlen(new) > SECRET_MAX) { logm("secret too long"); wipe_exit(1); }
	if (access(DAEMON, X_OK) < 0) wipe_exit(0);	/* no gnome-keyring here: nothing to open */

	sd_bus *bus = NULL;
	int r = sd_bus_open_user(&bus);
	if (r < 0) { logm("no session bus: %s", strerror(-r)); wipe_exit(1); }
	sd_bus_error err = SD_BUS_ERROR_NULL;
	sd_bus_message *reply = NULL;
	r = sd_bus_call_method(bus, SVC, SVC_PATH, SVC_IF, "OpenSession", &err, &reply, "sv", "plain", "s", "");
	if (r < 0) {
		logm("no Secret Service: %s", err.message ? err.message : strerror(-r));
		sd_bus_error_free(&err);
		wipe_exit(1);
	}
	const char *session = NULL;
	if (sd_bus_message_skip(reply, "v") < 0 || sd_bus_message_read(reply, "o", &session) < 0) {
		logm("bad OpenSession reply");
		wipe_exit(1);
	}
	char path[160];
	snprintf(path, sizeof(path), SVC_PATH "/collection/%s", coll);
	int rc = change ? do_change(bus, session, path, old, new) : do_unlock(bus, session, path, old);
	sd_bus_call_method(bus, SVC, session, "org.freedesktop.Secret.Session", "Close", NULL, NULL, "");
	sd_bus_message_unref(reply);
	sd_bus_flush_close_unref(bus);
	wipe_exit(rc);
}
