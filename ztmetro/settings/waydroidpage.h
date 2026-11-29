/* Settings > applications > waydroid: Android under Waydroid, its state, what
 * it uses, its image, and powering it down or up.
 *
 * Status and memory are files only, read every 2 s while the page is open
 * (never a command, so the drawing thread never waits):
 *   installed      /usr/bin/waydroid
 *   initialised    /var/lib/waydroid/waydroid.cfg, and ztOS's own setup done:
 *                  /var/lib/ztos/waydroid-ready (ztos-waydroid-images)
 *   container      the LXC payload's cgroup /sys/fs/cgroup/lxc.payload.waydroid
 *                  (cgroup.events: populated, frozen); else the system unit's
 *   session        the user unit ztos-waydroid-session.service's cgroup and the
 *                  readiness word /run/ztos-waydroid-boot-ready, as the shell's
 *                  wd_eval reads them
 *   image          /var/lib/ztos/waydroid-image (variant=, system=) written by
 *                  ztos-waydroid-images; else system_ota in waydroid.cfg
 *   memory         memory.current of that cgroup; MemAvailable in /proc/meminfo
 *
 * Actions, each in a thread of its own (g_spawn_sync), the result handed back
 * through a pipe (zmc_watch_fd), as wallget.h does:
 *   start          the shell is told (ctl "waydroid start": its wd_start, the
 *                  word and the boot unit), and the boot unit is started here
 *                  too for a shell that does not know the word yet
 *   power down     sudo -n ztos-waydroid-recover stop (the session, then the
 *                  container; the passwordless rule install.sh writes), the
 *                  shell told "waydroid stopped" before and after
 *   image          sudo -n ztos-waydroid-recover image vanilla|gapps, after a
 *                  confirmation: Android erased and set up again by
 *                  ztos-waydroid-images --reset in a unit of its own, which
 *                  reports in /run/ztos-waydroid-images.progress
 *   start at boot  waydroid_at_boot = on|off in ~/.config/ztmetro/config, the
 *                  shell told by SIGHUP as for every other key
 *
 * Included by ztsettings.c after passcodepage.h.
 */
#include <glib.h>

#define WDP_BIN		"/usr/bin/waydroid"
#define WDP_CFG		"/var/lib/waydroid/waydroid.cfg"
#define WDP_READY	"/var/lib/ztos/waydroid-ready"
#define WDP_IMAGE	"/var/lib/ztos/waydroid-image"
#define WDP_BOOTED	"/run/ztos-waydroid-boot-ready"
#define WDP_PROGRESS	"/run/ztos-waydroid-images.progress"
#define WDP_LXC		"/sys/fs/cgroup/lxc.payload.waydroid"
#define WDP_UNIT_CG	"/sys/fs/cgroup/system.slice/waydroid-container.service"
#define WDP_REIMAGE_CG	"/sys/fs/cgroup/system.slice/ztos-waydroid-reimage.service"
#define WDP_RECOVER	"/usr/local/libexec/ztos-waydroid-recover"

enum { WDP_JOB_NONE, WDP_JOB_START, WDP_JOB_STOP, WDP_JOB_IMAGE };

static struct {
	bool installed, configured, ready;
	int container;		/* 0 stopped, 1 running, 2 frozen */
	int session;		/* 0 stopped, 1 starting, 2 ready */
	char image[96];		/* "vanilla", "GApps" or "" */
	char android[64];	/* "Android 13 (LineageOS 20.0)" or "" */
	long long mem_bytes;	/* the container's, -1 unknown */
	long long avail_kb, total_kb;
	bool at_boot;
	int variant;		/* the image to download: 0 vanilla, 1 GApps */
	bool confirm;		/* the image's erase is being asked about */
	/* the image job: from the progress file while its unit runs */
	bool img_running;
	int img_percent;
	char img_text[200];
	char img_state[16];
	/* a job of ours */
	int job;		/* WDP_JOB_*, NONE when idle */
	char status[240];	/* its last word, an error in plain words */
	int pipe[2];
	bool loaded;
} wdp = { .pipe = { -1, -1 }, .mem_bytes = -1 };

static bool wdp_exists(const char *path) { return access(path, F_OK) == 0; }

static bool wdp_read(const char *path, char *out, size_t size) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (!f) return false;
	size_t n = fread(out, 1, size - 1, f);
	out[n] = 0;
	fclose(f);
	return true;
}

static void wdp_user_cg(char *out, size_t size, const char *unit, bool app_slice) {
	unsigned uid = (unsigned)getuid();
	snprintf(out, size, "/sys/fs/cgroup/user.slice/user-%u.slice/user@%u.service/%s%s",
		uid, uid, app_slice ? "app.slice/" : "", unit);
}

static bool wdp_user_unit(const char *unit) {
	char path[256];
	wdp_user_cg(path, sizeof(path), unit, true);
	if (wdp_exists(path)) return true;
	wdp_user_cg(path, sizeof(path), unit, false);
	return wdp_exists(path);
}

/* the shell's config: waydroid_at_boot, else off in tablet or desktop mode */
static void wdp_load_at_boot(void) {
	char path[512], line[256];
	config_path(path, sizeof(path));
	int at = 0;
	bool tablet = false;
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char *eq = strchr(line, '=');
		if (line[0] == '#' || !eq) continue;
		*eq = 0;
		char *key = trim(line), *val = trim(eq + 1);
		if (!strcmp(key, "waydroid_at_boot")) {
			at = !strcmp(val, "on") || !strcmp(val, "true") || !strcmp(val, "1") ? 1 : 2;
		} else if (!strcmp(key, "mode")) {
			tablet = !strcmp(val, "tablet") || !strcmp(val, "desktop");
		}
	}
	if (f) fclose(f);
	wdp.at_boot = at ? at == 1 : !tablet;
}

/* one key set in the config, every other line kept as it is */
static void wdp_save_at_boot(bool on) {
	char path[512], tmp[520], line[256];
	config_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *in = fopen(path, "r"), *out = fopen(tmp, "w");
	if (!out) {
		if (in) fclose(in);
		return;
	}
	bool written = false;
	while (in && fgets(line, sizeof(line), in)) {
		char copy[256];
		snprintf(copy, sizeof(copy), "%s", line);
		char *eq = strchr(copy, '=');
		if (copy[0] != '#' && eq) {
			*eq = 0;
			if (!strcmp(trim(copy), "waydroid_at_boot")) {
				if (!written) fprintf(out, "waydroid_at_boot = %s\n", on ? "on" : "off");
				written = true;
				continue;
			}
		}
		fputs(line, out);
	}
	if (in) fclose(in);
	if (!written) fprintf(out, "waydroid_at_boot = %s\n", on ? "on" : "off");
	fclose(out);
	rename(tmp, path);
	if (system("pkill -HUP -x ztmetro 2>/dev/null") != 0) {}
}

static void wdp_load(void) {
	char buf[4096];
	wdp.installed = access(WDP_BIN, X_OK) == 0;
	wdp.configured = wdp_exists(WDP_CFG);
	wdp.ready = wdp_exists(WDP_READY);

	/* the container: the LXC payload's cgroup, else the unit's */
	const char *cg = wdp_exists(WDP_LXC) ? WDP_LXC : wdp_exists(WDP_UNIT_CG) ? WDP_UNIT_CG : NULL;
	wdp.container = 0;
	wdp.mem_bytes = -1;
	if (cg) {
		char path[256];
		snprintf(path, sizeof(path), "%s/cgroup.events", cg);
		if (wdp_read(path, buf, sizeof(buf))) {
			bool populated = strstr(buf, "populated 1") != NULL, frozen = strstr(buf, "frozen 1") != NULL;
			wdp.container = !populated ? 0 : frozen ? 2 : 1;
		}
		snprintf(path, sizeof(path), "%s/memory.current", cg);
		if (wdp.container && wdp_read(path, buf, sizeof(buf))) wdp.mem_bytes = atoll(buf);
	}
	bool session = wdp_user_unit("ztos-waydroid-session.service");
	bool booting = wdp_user_unit("ztos-waydroid-boot.service");
	wdp.session = session && wdp_exists(WDP_BOOTED) && !booting ? 2 : session || booting ? 1 : 0;

	/* the image: what ztos-waydroid-images set up, else Waydroid's own word */
	wdp.image[0] = wdp.android[0] = 0;
	char system_file[160] = "";
	if (wdp_read(WDP_IMAGE, buf, sizeof(buf))) {
		char *v = strstr(buf, "variant="), *s = strstr(buf, "system=");
		if (v) snprintf(wdp.image, sizeof(wdp.image), "%s", !strncmp(v + 8, "gapps", 5) ? "GApps" : "vanilla");
		if (s) {
			snprintf(system_file, sizeof(system_file), "%s", s + 7);
			system_file[strcspn(system_file, "\n")] = 0;
		}
	}
	if (!wdp.image[0] && wdp_read(WDP_CFG, buf, sizeof(buf))) {
		char *ota = strstr(buf, "system_ota = ");
		if (ota && strstr(ota, "GAPPS") && strstr(ota, "GAPPS") < strchr(ota, '\n')) snprintf(wdp.image, sizeof(wdp.image), "GApps");
		else if (ota && strstr(ota, "VANILLA") && strstr(ota, "VANILLA") < strchr(ota, '\n')) snprintf(wdp.image, sizeof(wdp.image), "vanilla");
	}
	if (!system_file[0]) snprintf(system_file, sizeof(system_file), "lineage-20.0");	/* the pinned images */
	static const struct { const char *lineage, *android; } versions[] = {
		{ "lineage-17.1", "10" }, { "lineage-18.1", "11" }, { "lineage-20.0", "13" },
		{ "lineage-21", "14" }, { "lineage-22", "15" },
	};
	if (wdp.configured) {
		for (size_t i = 0; i < sizeof(versions) / sizeof(versions[0]); i++) {
			if (!strncmp(system_file, versions[i].lineage, strlen(versions[i].lineage))) {
				snprintf(wdp.android, sizeof(wdp.android), "Android %s (LineageOS %s)", versions[i].android,
					versions[i].lineage + 8);
			}
		}
	}

	/* the image job, while its unit runs; its last word after */
	wdp.img_running = wdp_exists(WDP_REIMAGE_CG);
	wdp.img_state[0] = 0;
	if (wdp_read(WDP_PROGRESS, buf, sizeof(buf))) {
		char *t1 = strchr(buf, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
		if (t1 && t2) {
			*t1 = *t2 = 0;
			snprintf(wdp.img_state, sizeof(wdp.img_state), "%s", buf);
			wdp.img_percent = atoi(t1 + 1);
			snprintf(wdp.img_text, sizeof(wdp.img_text), "%s", t2 + 1);
			wdp.img_text[strcspn(wdp.img_text, "\n")] = 0;
		}
	}
	if (!wdp.img_running && !strcmp(wdp.img_state, "running")) {
		snprintf(wdp.img_state, sizeof(wdp.img_state), "failed");
		char last[sizeof(wdp.img_text)];
		snprintf(last, sizeof(last), "%s", wdp.img_text);
		snprintf(wdp.img_text, sizeof(wdp.img_text), "The setup stopped before it finished (%.150s).", last);
	}

	wdp.avail_kb = wdp.total_kb = 0;
	if (wdp_read("/proc/meminfo", buf, sizeof(buf))) {
		char *a = strstr(buf, "MemAvailable:"), *t = strstr(buf, "MemTotal:");
		if (a) wdp.avail_kb = atoll(a + 13);
		if (t) wdp.total_kb = atoll(t + 9);
	}
	if (!wdp.loaded) {
		wdp_load_at_boot();
		wdp.variant = !strcmp(wdp.image, "GApps");
		wdp.loaded = true;
	}
}

static void wdp_tick(void) {
	wdp_load();
	zmc_redraw();
}

/* ---- jobs: one at a time, in a thread ---- */

struct wdp_result { int job, code; char err[200]; };

static gpointer wdp_worker(gpointer data) {
	char **argv = data;
	struct wdp_result *r = g_new0(struct wdp_result, 1);
	r->job = atoi(argv[0]);
	gchar *err = NULL;
	gint status = 0;
	GError *error = NULL;
	if (!g_spawn_sync(NULL, argv + 1, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL, NULL, NULL,
			NULL, &err, &status, &error)) {
		r->code = 127;
		snprintf(r->err, sizeof(r->err), "%s", error ? error->message : "could not run it");
		g_clear_error(&error);
	} else {
		r->code = WIFEXITED(status) ? WEXITSTATUS(status) : 126;
		snprintf(r->err, sizeof(r->err), "%s", err ? err : "");
	}
	g_free(err);
	g_strfreev(argv);
	if (write(wdp.pipe[1], &r, sizeof(r)) != sizeof(r)) g_free(r);
	return NULL;
}

static void wdp_shell(const char *word) {
	char ctl[256];
	pipe_tell(runtime_file(ctl, sizeof(ctl), "ztmetro.ctl"), word);
}

static void wdp_done(int fd, void *data) {
	(void)data;
	struct wdp_result *r;
	while (read(fd, &r, sizeof(r)) == sizeof(r)) {
		bool sudo_refused = strstr(r->err, "password") != NULL || strstr(r->err, "not allowed") != NULL;
		if (r->job == WDP_JOB_STOP) wdp_shell("waydroid stopped\n");
		if (r->code == 0) {
			snprintf(wdp.status, sizeof(wdp.status), "%s", r->job == WDP_JOB_STOP ? "Android is powered down." :
				r->job == WDP_JOB_IMAGE ? "" : "Android is starting.");
		} else if (sudo_refused) {
			snprintf(wdp.status, sizeof(wdp.status), "Settings is not allowed to do this here yet. Run "
				"android/waydroid/install.sh once as root to add the rule for it.");
		} else if (r->job == WDP_JOB_IMAGE && r->code == 3) {
			snprintf(wdp.status, sizeof(wdp.status), "This system has no ztOS Waydroid setup "
				"(/usr/lib/ztos/ztos-waydroid-images).");
		} else if (r->job == WDP_JOB_IMAGE && r->code == 4) {
			snprintf(wdp.status, sizeof(wdp.status), "A setup is already running.");
		} else {
			r->err[strcspn(r->err, "\n")] = 0;
			snprintf(wdp.status, sizeof(wdp.status), "%s failed (%d)%s%s",
				r->job == WDP_JOB_STOP ? "Powering down" : r->job == WDP_JOB_IMAGE ? "The setup" : "Starting",
				r->code, r->err[0] ? ": " : ".", r->err);
		}
		g_free(r);
		wdp.job = WDP_JOB_NONE;
	}
	zmc_busy(false);
	wdp_load();
	zmc_redraw();
}

static void wdp_run(int job, const char *const *args) {
	if (wdp.job != WDP_JOB_NONE) return;
	if (wdp.pipe[0] < 0) {
		if (pipe2(wdp.pipe, O_CLOEXEC | O_NONBLOCK) < 0) return;
		zmc_watch_fd(wdp.pipe[0], wdp_done, NULL);
	}
	int n = 0;
	while (args[n]) n++;
	char **argv = g_new0(char *, n + 2);
	argv[0] = g_strdup_printf("%d", job);
	for (int i = 0; i < n; i++) argv[i + 1] = g_strdup(args[i]);
	wdp.job = job;
	wdp.status[0] = 0;
	zmc_busy(true);
	g_thread_unref(g_thread_new("waydroid-job", wdp_worker, argv));
}

static void wdp_start(void) {
	wdp_shell("waydroid start\n");
	/* for a shell without the word: the shell's own start (wd_start) */
	char go[256];
	int fd = open(runtime_file(go, sizeof(go), "ztmetro-android-go"), O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (fd >= 0) close(fd);
	static const char *const args[] = { "systemctl", "--user", "--no-block", "start", "ztos-waydroid-boot.service", NULL };
	wdp_run(WDP_JOB_START, args);
}

static void wdp_stop(void) {
	wdp_shell("waydroid stopped\n");	/* a stop asked for: not "has stopped" */
	static const char *const args[] = { "sudo", "-n", WDP_RECOVER, "stop", NULL };
	wdp_run(WDP_JOB_STOP, args);
}

static void wdp_image(void) {
	static const char *const vanilla[] = { "sudo", "-n", WDP_RECOVER, "image", "vanilla", NULL };
	static const char *const gapps[] = { "sudo", "-n", WDP_RECOVER, "image", "gapps", NULL };
	wdp_run(WDP_JOB_IMAGE, wdp.variant ? gapps : vanilla);
}

/* ---- the page ---- */

static const char *wdp_summary(char *out, size_t size) {
	if (!wdp.loaded) wdp_load();
	if (!wdp.installed) snprintf(out, size, "not installed");
	else if (!wdp.configured) snprintf(out, size, "installed, no image yet");
	else snprintf(out, size, "%s, %s", wdp.session == 2 ? "running" : wdp.session == 1 ? "starting" :
		wdp.container ? "container up" : "powered down", wdp.at_boot ? "starts at boot" : "starts on demand");
	return out;
}

static double wdp_heading(cairo_t *cr, double y, const char *title) {
	zmc_fg(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 26, MARGIN, y + 12, 0);
	return y + 56;
}

static double wdp_note(cairo_t *cr, double y, const char *text) {
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	return y + zmc_text(cr, text, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 16;
}

static double draw_waydroid(cairo_t *cr) {
	if (!wdp.loaded) wdp_load();
	char value[200];
	double y = zmc_header(cr, "waydroid");

	/* status */
	snprintf(value, sizeof(value), "%s", !wdp.installed ? "not installed" : !wdp.configured ?
		"installed, not initialised" : wdp.ready ? "installed and set up by ztOS" : "installed and initialised");
	y = zmc_field(cr, y, "Waydroid", value);
	if (wdp.configured) {
		static const char *const containers[] = { "stopped", "running", "frozen (apps paused in the background)" };
		static const char *const sessions[] = { "stopped", "starting", "ready" };
		y = zmc_field(cr, y, "Container", containers[wdp.container]);
		y = zmc_field(cr, y, "Session", sessions[wdp.session]);
		snprintf(value, sizeof(value), "%s%s%s", wdp.android[0] ? wdp.android : "unknown version",
			wdp.image[0] ? ", " : "", wdp.image);
		y = zmc_field(cr, y, "Android", value);
	}

	/* memory */
	y = wdp_heading(cr, y, "Memory");
	if (wdp.mem_bytes >= 0) snprintf(value, sizeof(value), "%lld MB", wdp.mem_bytes >> 20);
	else snprintf(value, sizeof(value), "%s", wdp.container ? "unknown" : "nothing (stopped)");
	y = zmc_field(cr, y, "Android uses", value);
	snprintf(value, sizeof(value), "%lld MB of %.1f GB", wdp.avail_kb >> 10, wdp.total_kb / 1048576.0);
	y = zmc_field(cr, y, "Available to the system", value);

	/* power */
	y = wdp_heading(cr, y, "Power");
	y = zmc_switch(cr, y, "Start at boot", wdp.at_boot, ACT_WD_AT_BOOT);
	y = wdp_note(cr, y, wdp.at_boot ? "Android starts a few seconds after the lock screen." :
		"Android starts when an Android app is opened.");
	if (wdp.configured) {
		bool up = wdp.container || wdp.session;
		if (wdp.job == WDP_JOB_STOP) y = zmc_entry(cr, y, "powering down", "stopping the session and the container", ACT_NONE, 0);
		else if (wdp.job == WDP_JOB_START) y = zmc_entry(cr, y, "starting", "asking the shell to start Android", ACT_NONE, 0);
		else if (up) y = zmc_entry(cr, y, "power down", "stop the session and the container; apps and data are kept", ACT_WD_STOP, 0);
		if (wdp.job != WDP_JOB_START && wdp.session != 2)
			y = zmc_entry(cr, y, "start", "start Android in the background now", ACT_WD_START, 0);
	}
	if (wdp.status[0]) y = wdp_note(cr, y, wdp.status);

	/* image */
	y = wdp_heading(cr, y, "Image");
	static const char *const kinds[] = { "Vanilla (no Google apps)", "GApps (Google apps)" };
	if (wdp.img_running) {
		zmc_fg(cr);
		zmc_text_line(cr, wdp.img_text[0] ? wdp.img_text : "setting up", FONT_REGULAR, 15, MARGIN, y,
			zmc.width - 2 * MARGIN);
		double frac = wdp.img_percent >= 0 ? wdp.img_percent / 100.0 : 0;
		cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
		cairo_rectangle(cr, MARGIN, y + 26, zmc.width - 2 * MARGIN, 3);
		cairo_fill(cr);
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		cairo_rectangle(cr, MARGIN, y + 26, (zmc.width - 2 * MARGIN) * frac, 3);
		cairo_fill(cr);
		y += 44;
		y = wdp_note(cr, y, "This goes on if Settings is closed. Android starts again when it is done.");
	} else if (wdp.confirm) {
		zmc_fg(cr);
		snprintf(value, sizeof(value), "Download %s and set Android up again?", wdp.variant ? "GApps" : "vanilla");
		y += zmc_text(cr, value, FONT_SEMIBOLD, 17, MARGIN, y, zmc.width - 2 * MARGIN) + 8;
		y = wdp_note(cr, y, "This erases Android and everything in it: its apps, their data and their sign-ins. "
			"About 1 GB is downloaded.");
		double w = (zmc.width - 2 * MARGIN - 12) / 2;
		zmc_button(cr, MARGIN, y, w, "erase", ACT_WD_IMAGE_YES, 0);
		y = zmc_button(cr, MARGIN + w + 12, y, w, "cancel", ACT_WD_IMAGE_NO, 0);
	} else {
		y = picker(cr, y, "Kind", kinds, 2, wdp.variant, ACT_WD_VARIANT);
		if (wdp.job == WDP_JOB_IMAGE) y = zmc_entry(cr, y, "starting the setup", "", ACT_NONE, 0);
		else if (wdp.configured) y = zmc_entry(cr, y, "download again", "erase Android and set it up from a fresh image", ACT_WD_IMAGE, 0);
		else y = zmc_entry(cr, y, "download and set up", "about 1 GB, then Android is set up for ztOS", ACT_WD_IMAGE, 0);
		if (!strcmp(wdp.img_state, "failed")) y = wdp_note(cr, y, wdp.img_text);
	}
	return y + 20;
}

static bool wdp_activate(int action, int arg) {
	switch (action) {
	case ACT_WD_AT_BOOT:
		wdp.at_boot = !wdp.at_boot;
		wdp_save_at_boot(wdp.at_boot);
		break;
	case ACT_WD_START: wdp_start(); break;
	case ACT_WD_STOP: wdp_stop(); break;
	case ACT_WD_VARIANT:
		if (arg == 0 || arg == 1) wdp.variant = arg;
		break;
	case ACT_WD_IMAGE:
		if (wdp.configured || wdp_exists("/usr/share/waydroid-extra/images/system.img")) wdp.confirm = true;
		else wdp_image();	/* nothing there to erase */
		break;
	case ACT_WD_IMAGE_YES: wdp.confirm = false; wdp_image(); break;
	case ACT_WD_IMAGE_NO: wdp.confirm = false; break;
	default: return false;
	}
	zmc_redraw();
	return true;
}

static void wdp_arrived(void) {
	wdp.confirm = false;
	wdp_load();
	zmc_every(2000, wdp_tick);
}
