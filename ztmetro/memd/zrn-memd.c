/* zrn-memd: ztOS's memory manager.
 *
 * The shell must never go down, whatever an app does. So, inside the shell's
 * login session scope (session-N.scope, root-owned), every process is put in
 * a cgroup of its own kind:
 *
 *   zrn-shell          ztmetro alone: memory.min/low (its pages are never
 *                      taken from it), cpu.weight 1000, no memory.max
 *   zrn-os             the session's helpers (ztapps, ztnotifyd, the polkit
 *                      agent, the sound and keyring helpers, the Waydroid
 *                      session client...): memory.low, cpu.weight 300
 *   zrn-apps/app-SID   one per app, by session id (the shell starts each app
 *                      with setsid, so an app's children share it):
 *                      cpu.weight 100 behind, 200 in front, memory.oom.group
 *                      and a memory.high/max that follow the app
 *
 * Android (lxc.payload.waydroid, outside the session) is managed as an app
 * too: "app 0 android". Every second the app limits are adapted: raised while
 * an app is short of memory and the system has room, lowered for the apps
 * behind (the one unfocused longest first) when the system is short. "mem
 * off" (Settings) lifts the app limits; the reservations stay.
 *
 * The interface (shared with Settings' Memory management page):
 *   /run/zrn-memd.ctl (fifo 0622): "mem on|off", "app SID NAME", "focus SID"
 *   /run/zrn-memd.status (0644, rewritten every second): see write_status()
 *   to the shell, on an app's oom kill: "appoom NAME" to
 *   /run/user/UID/ztmetro.ctl
 * --dry-run computes and prints what would be done and writes nothing;
 * --once does one round and exits. */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define CG		"/sys/fs/cgroup"
#define CTL		"/run/zrn-memd.ctl"
#define STATUS		"/run/zrn-memd.status"
#define STATE_DIR	"/var/lib/zrn-memd"
#define STATE		STATE_DIR "/state"
#define ANDROID_CG	CG "/lxc.payload.waydroid"

#define MB		(1024LL * 1024)
#define UNLIMITED	(-1LL)
#define MAX_APPS	64
#define MAX_PIDS	1024

static bool dry_run, once;
static volatile sig_atomic_t stopping;
static bool enabled = true;
static long long page_size = 4096;

/* ---- logging: each failing path once, until it works again ---- */

static char failed[128][200];
static int n_failed;

static void say(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	fputs("zrn-memd: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
}

static bool failed_before(const char *path) {
	for (int i = 0; i < n_failed; i++) {
		if (!strcmp(failed[i], path)) return true;
	}
	return false;
}

static void fail_once(const char *path, const char *what) {
	if (failed_before(path)) return;
	if (n_failed < 128) snprintf(failed[n_failed++], sizeof(failed[0]), "%s", path);
	say("%s %s: %s", what, path, strerror(errno));
}

static void fail_clear(const char *path) {
	for (int i = 0; i < n_failed; i++) {
		if (!strcmp(failed[i], path)) {
			memmove(failed[i], failed[i + 1], (size_t)(n_failed - i - 1) * sizeof(failed[0]));
			n_failed--;
			return;
		}
	}
}

/* ---- small file helpers (every one survives a missing file) ---- */

static bool read_line(const char *path, char *buf, size_t size) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	ssize_t n = read(fd, buf, size - 1);
	close(fd);
	if (n < 0) return false;
	buf[n] = 0;
	buf[strcspn(buf, "\n")] = 0;
	return true;
}

/* a number, or "max" (UNLIMITED); `fallback` when it cannot be read */
static long long read_ll(const char *path, long long fallback) {
	char buf[64];
	if (!read_line(path, buf, sizeof(buf)) || !buf[0]) return fallback;
	if (!strncmp(buf, "max", 3)) return UNLIMITED;
	return strtoll(buf, NULL, 10);
}

/* the number after `key` in a "key value" file (memory.events, meminfo...) */
static long long read_key(const char *path, const char *key, long long fallback) {
	FILE *f = fopen(path, "re");
	if (!f) return fallback;
	char line[256];
	size_t len = strlen(key);
	long long v = fallback;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, key, len) && (line[len] == ' ' || line[len] == ':')) {
			v = strtoll(line + len + 1, NULL, 10);
			break;
		}
	}
	fclose(f);
	return v;
}

/* "some avg10=" of a PSI file; -1 when there is none (no CONFIG_PSI) */
static double read_psi(const char *path, const char *kind) {
	FILE *f = fopen(path, "re");
	if (!f) return -1;
	char line[256];
	double v = -1;
	size_t len = strlen(kind);
	while (fgets(line, sizeof(line), f)) {
		char *a = strstr(line, "avg10=");
		if (!strncmp(line, kind, len) && a) {
			v = strtod(a + 6, NULL);
			break;
		}
	}
	fclose(f);
	return v;
}

/* a checked write; in a dry run only printed */
static bool put(const char *path, const char *value) {
	if (dry_run) {
		printf("  write %s <- %s\n", path, value);
		return true;
	}
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		fail_once(path, "open");
		return false;
	}
	ssize_t n = write(fd, value, strlen(value));
	int e = errno;
	close(fd);
	if (n < 0) {
		errno = e;
		fail_once(path, "write");
		return false;
	}
	fail_clear(path);
	return true;
}

static bool put_ll(const char *path, long long v) {
	char buf[32];
	if (v == UNLIMITED) snprintf(buf, sizeof(buf), "max");
	else snprintf(buf, sizeof(buf), "%lld", v);
	return put(path, buf);
}

/* a + sep + b into out (cut short, never past it, when too long) */
static void join(char *out, size_t size, const char *a, const char *sep, const char *b) {
	size_t n = 0;
	for (const char *parts[3] = { a, sep, b }, **p = parts; p < parts + 3; p++) {
		size_t len = strlen(*p);
		if (n + len >= size) len = size - 1 - n;
		memcpy(out + n, *p, len);
		n += len;
	}
	out[n] = 0;
}

static void cgfile(char *out, size_t size, const char *dir, const char *file) {
	join(out, size, dir, "/", file);
}

static bool is_dir(const char *path) {
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* memory.high/max/min/low to `want`, only when it is not that already (the
 * kernel keeps pages: compare in pages) */
static void set_mem(const char *dir, const char *file, long long want) {
	char path[300];
	cgfile(path, sizeof(path), dir, file);
	long long have = read_ll(path, -2);
	if (have == -2 && !dry_run) {
		fail_once(path, "read");
		return;
	}
	if (want != UNLIMITED) want -= want % page_size;
	if (have == want) return;
	put_ll(path, want);
}

static void set_weight(const char *dir, int weight) {
	char path[300];
	cgfile(path, sizeof(path), dir, "cpu.weight");
	if (access(path, F_OK) != 0 && !dry_run) return;	/* (no cpu controller here) */
	if (read_ll(path, -2) == weight) return;
	put_ll(path, weight);
}

static void ensure_dir(const char *path) {
	if (is_dir(path)) return;
	if (dry_run) {
		static char made[MAX_APPS + 4][320];
		static int n_made;
		for (int i = 0; i < n_made; i++) if (!strcmp(made[i], path)) return;
		if (n_made < MAX_APPS + 4) join(made[n_made++], sizeof(made[0]), path, "", "");
		printf("  mkdir %s\n", path);
		return;
	}
	if (mkdir(path, 0755) != 0 && errno != EEXIST) fail_once(path, "mkdir");
}

/* ---- processes ---- */

/* the cgroup v2 path of a process ("" when it is gone) */
static bool proc_cgroup(pid_t pid, char *out, size_t size) {
	char path[64], line[512];
	snprintf(path, sizeof(path), "/proc/%d/cgroup", pid);
	FILE *f = fopen(path, "re");
	if (!f) return false;
	bool ok = false;
	while (fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "0::", 3)) {
			line[strcspn(line, "\n")] = 0;
			join(out, size, line + 3, "", "");
			ok = true;
		}
	}
	fclose(f);
	return ok;
}

static pid_t proc_sid(pid_t pid) {
	char path[64], buf[512];
	snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	if (!read_line(path, buf, sizeof(buf))) return -1;
	char *p = strrchr(buf, ')');
	if (!p) return -1;
	int ppid, pgrp, sid;
	char state;
	if (sscanf(p + 2, "%c %d %d %d", &state, &ppid, &pgrp, &sid) != 4) return -1;
	return sid;
}

static bool proc_comm(pid_t pid, char *out, size_t size) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/comm", pid);
	return read_line(path, out, size);
}

static uid_t proc_uid(pid_t pid) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/status", pid);
	long long uid = read_key(path, "Uid", -1);
	return uid < 0 ? (uid_t)-1 : (uid_t)uid;
}

static long long proc_rss(pid_t pid) {
	char path[64], buf[128];
	snprintf(path, sizeof(path), "/proc/%d/statm", pid);
	if (!read_line(path, buf, sizeof(buf))) return 0;
	long long size, rss;
	if (sscanf(buf, "%lld %lld", &size, &rss) != 2) return 0;
	return rss * page_size;
}

/* the names a process is known by: its comm, its program's file name and
 * (for an interpreter) its script's, space-separated */
static void proc_names(pid_t pid, char *out, size_t size) {
	char path[64], buf[1024], comm[64] = "";
	proc_comm(pid, comm, sizeof(comm));
	int n = snprintf(out, size, " %s ", comm);
	snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	ssize_t len = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (len <= 0) return;
	buf[len] = 0;
	char *arg = buf;
	for (int i = 0; i < 2 && arg < buf + len; i++) {
		const char *base = strrchr(arg, '/');
		base = base ? base + 1 : arg;
		if (*base && *base != '-' && n < (int)size) n += snprintf(out + n, size - (size_t)n, "%s ", base);
		arg += strlen(arg) + 1;
	}
}

static const char *const HELPERS[] = {
	"ztapps", "ztnotifyd", "ztos-polkit-agent", "ztos-polkit-age", "ztos-sounds",
	"zrn-iio-orient", "monitor-sensor", "zrn-keyring", "waydroid", "greetd",
	"ztos-bt-state", "ztmetro-session", "ztos-waydroid-power", "ztos-android",
	"zrn-pushd", "ztos-splash", NULL
};

static bool is_helper(pid_t pid) {
	char names[512];
	proc_names(pid, names, sizeof(names));
	for (int i = 0; HELPERS[i]; i++) {
		char want[64];
		snprintf(want, sizeof(want), " %s ", HELPERS[i]);
		if (strstr(names, want)) return true;
	}
	return false;
}

static int read_procs(const char *dir, pid_t *pids, int max) {
	char path[300];
	cgfile(path, sizeof(path), dir, "cgroup.procs");
	FILE *f = fopen(path, "re");
	if (!f) return 0;
	int n = 0, pid;
	while (n < max && fscanf(f, "%d", &pid) == 1) pids[n++] = pid;
	fclose(f);
	return n;
}

static void set_oom_adj(pid_t pid, int want, bool at_least) {
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", pid);
	long long have = read_ll(path, LLONG_MIN);
	if (have == LLONG_MIN) return;	/* (gone) */
	if (have == want || (at_least && have > want)) return;
	if (dry_run) {
		printf("  oom_score_adj %d: %lld -> %d\n", pid, have, want);
		return;
	}
	char v[16];
	snprintf(v, sizeof(v), "%d", want);
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return;	/* (a process that just ended) */
	if (write(fd, v, strlen(v)) < 0 && errno != ESRCH) fail_once("oom_score_adj", "write");
	close(fd);
}

/* ---- the system ---- */

struct sys {
	long long total, avail, min_free, headroom;
	long long zram_used, zram_size;
	double psi_some, psi_full;
};

static void read_sys(struct sys *s) {
	s->total = read_key("/proc/meminfo", "MemTotal", 0) * 1024;
	s->avail = read_key("/proc/meminfo", "MemAvailable", 0) * 1024;
	s->min_free = read_ll("/proc/sys/vm/min_free_kbytes", 65536) * 1024;
	long long five = s->total / 20;
	s->headroom = s->min_free * 4 > five ? s->min_free * 4 : five;
	s->zram_size = read_ll("/sys/block/zram0/disksize", 0);
	s->zram_used = 0;
	char buf[256];
	if (s->zram_size > 0 && read_line("/sys/block/zram0/mm_stat", buf, sizeof(buf))) {
		long long orig, compr, used;
		if (sscanf(buf, "%lld %lld %lld", &orig, &compr, &used) == 3) s->zram_used = used;
	}
	s->psi_some = read_psi("/proc/pressure/memory", "some");
	s->psi_full = read_psi("/proc/pressure/memory", "full");
}

/* the reservations, from the RAM: the S9 (3.5 GB, a 1440x2960 panel shown at
 * a quarter) gets some 200 MB for the shell, the tablet (3.8 GB, 1920x1200
 * full size, larger buffers) some 260 MB */
static long long shell_min, shell_low, os_low;

static void reserves(const struct sys *s) {
#if defined(__x86_64__)
	shell_min = s->total / 15;
#else
	shell_min = s->total * 2 / 35;
#endif
	/* (a larger machine needs no more for the shell: kept to 160-320 MB) */
	if (shell_min < 160 * MB) shell_min = 160 * MB;
	if (shell_min > 320 * MB) shell_min = 320 * MB;
	shell_min -= shell_min % MB;
	shell_low = shell_min + shell_min / 3;
	shell_low -= shell_low % MB;
	os_low = s->total / 32;
	if (os_low < 64 * MB) os_low = 64 * MB;
	if (os_low > 192 * MB) os_low = 192 * MB;
	os_low -= os_low % MB;
}

/* ---- the session scope ---- */

static pid_t shell_pid, shell_sid;
static uid_t shell_uid = (uid_t)-1;
static char scope[256];		/* /sys/fs/cgroup/.../session-N.scope */
static char d_shell[300], d_os[300], d_apps[300];

static bool find_shell(void) {
	DIR *d = opendir("/proc");
	if (!d) return false;
	struct dirent *e;
	pid_t found = 0;
	while ((e = readdir(d))) {
		pid_t pid = atoi(e->d_name);
		char comm[32];
		if (pid <= 0 || !proc_comm(pid, comm, sizeof(comm)) || strcmp(comm, "ztmetro")) continue;
		char cg[256];
		if (!proc_cgroup(pid, cg, sizeof(cg)) || !strstr(cg, ".scope")) continue;
		found = pid;
		break;
	}
	closedir(d);
	if (!found) {
		if (shell_pid) say("the shell is gone");
		shell_pid = 0;
		scope[0] = 0;
		return false;
	}
	char cg[256];
	proc_cgroup(found, cg, sizeof(cg));
	/* the scope: the path down to ".scope", below which it is ours */
	char *end = strstr(cg, ".scope");
	end += 6;
	*end = 0;
	char want[256];
	join(want, sizeof(want), CG, "", cg);
	if (found != shell_pid || strcmp(want, scope)) {
		say("the shell is %d in %s", found, want);
	}
	shell_pid = found;
	shell_sid = proc_sid(found);
	shell_uid = proc_uid(found);
	join(scope, sizeof(scope), want, "", "");
	join(d_shell, sizeof(d_shell), scope, "/", "zrn-shell");
	join(d_os, sizeof(d_os), scope, "/", "zrn-os");
	join(d_apps, sizeof(d_apps), scope, "/", "zrn-apps");
	return true;
}

/* ---- apps ---- */

struct app {
	bool used, seen, fresh;
	pid_t sid;		/* 0: Android */
	char name[64];
	char dir[320];
	long long cur, high, max;	/* (UNLIMITED: none) */
	long long events_high, oom_kills, oom_seen;
	double psi;
	bool fg;
	time_t unfocused;	/* when it last left the front (0: never in front) */
	pid_t pids[64];		/* (a dry run: the processes it would have) */
	int n_pids;
};

static struct app apps[MAX_APPS];
static pid_t focus_sid;
static char names[MAX_APPS][2][64];	/* sid -> name, from the shell's "app" */
static pid_t name_sid[MAX_APPS];
static int n_names;

static void remember_name(pid_t sid, const char *name) {
	int slot = -1;
	for (int i = 0; i < n_names; i++) if (name_sid[i] == sid) slot = i;
	if (slot < 0) {
		slot = n_names < MAX_APPS ? n_names++ : (int)(sid % MAX_APPS);
	}
	name_sid[slot] = sid;
	snprintf(names[slot][0], sizeof(names[0][0]), "%s", name);
	for (char *c = names[slot][0]; *c; c++) if (isspace((unsigned char)*c)) *c = '_';
}

static void app_name(pid_t sid, char *out, size_t size) {
	for (int i = 0; i < n_names; i++) {
		if (name_sid[i] == sid) {
			snprintf(out, size, "%s", names[i][0]);
			return;
		}
	}
	if (!proc_comm(sid, out, size) || !out[0]) snprintf(out, size, "app-%d", sid);
	for (char *c = out; *c; c++) if (isspace((unsigned char)*c)) *c = '_';
}

static struct app *app_get(pid_t sid, bool make) {
	for (int i = 0; i < MAX_APPS; i++) {
		if (apps[i].used && apps[i].sid == sid) return &apps[i];
	}
	if (!make) return NULL;
	for (int i = 0; i < MAX_APPS; i++) {
		if (!apps[i].used) {
			memset(&apps[i], 0, sizeof(apps[i]));
			apps[i].used = apps[i].fresh = true;
			apps[i].sid = sid;
			apps[i].high = apps[i].max = UNLIMITED;
			apps[i].oom_seen = -1;
			if (sid == 0) {
				snprintf(apps[i].name, sizeof(apps[i].name), "android");
				snprintf(apps[i].dir, sizeof(apps[i].dir), "%s", ANDROID_CG);
			} else {
				app_name(sid, apps[i].name, sizeof(apps[i].name));
				char leaf[24];
				snprintf(leaf, sizeof(leaf), "app-%d", sid);
				join(apps[i].dir, sizeof(apps[i].dir), d_apps, "/", leaf);
			}
			return &apps[i];
		}
	}
	return NULL;
}

/* ---- placing the processes ---- */

static bool tree_ready;	/* the scope's controllers are on */

static void enable_controllers(const char *dir) {
	char path[300], have[256], avail[256];
	cgfile(path, sizeof(path), dir, "cgroup.controllers");
	if (!read_line(path, avail, sizeof(avail))) avail[0] = 0;
	cgfile(path, sizeof(path), dir, "cgroup.subtree_control");
	if (!read_line(path, have, sizeof(have))) have[0] = 0;
	const char *want[] = { "memory", "cpu" };
	for (int i = 0; i < 2; i++) {
		if (!strstr(avail, want[i]) && !dry_run) continue;
		if (strstr(have, want[i])) continue;
		char v[16];
		snprintf(v, sizeof(v), "+%s", want[i]);
		put(path, v);
	}
}

static void move_pid(pid_t pid, const char *dir) {
	char path[320];
	cgfile(path, sizeof(path), dir, "cgroup.procs");
	if (dry_run) {
		char comm[32] = "?";
		proc_comm(pid, comm, sizeof(comm));
		printf("  move %d (%s) -> %s\n", pid, comm, dir + strlen(scope) + 1);
		return;
	}
	char v[16];
	snprintf(v, sizeof(v), "%d", pid);
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		fail_once(path, "open");
		return;
	}
	if (write(fd, v, strlen(v)) < 0 && errno != ESRCH) fail_once(path, "move into");
	close(fd);
}

/* where a process of the scope belongs; its app's sid in *sid (else 0) */
static const char *place_of(pid_t pid, pid_t *sid) {
	*sid = 0;
	if (pid == shell_pid) return d_shell;
	pid_t s = proc_sid(pid);
	if (s <= 0) return NULL;	/* (gone) */
	if (s == shell_sid) return d_os;	/* (greetd's worker, the shell's plain children) */
	if (is_helper(pid) || (s != pid && is_helper(s))) return d_os;
	*sid = s;
	return NULL;
}

/* every process of `from` that is not where it belongs, moved there; the
 * processes of an app all together */
static void sweep_dir(const char *from, bool shell_leaf) {
	pid_t pids[MAX_PIDS];
	int n = read_procs(from, pids, MAX_PIDS);
	for (int i = 0; i < n; i++) {
		if (shell_leaf && pids[i] == shell_pid) continue;
		pid_t sid;
		const char *to = place_of(pids[i], &sid);
		if (!to && sid <= 0) continue;
		if (!to) {
			struct app *a = app_get(sid, true);
			if (!a) continue;
			if (dry_run && a->n_pids < 64) a->pids[a->n_pids++] = pids[i];
			ensure_dir(d_apps);
			ensure_dir(a->dir);
			to = a->dir;
			if (!dry_run) {
				char path[340];
				cgfile(path, sizeof(path), a->dir, "memory.oom.group");
				if (read_ll(path, 1) != 1) put(path, "1");
			}
		}
		if (strcmp(to, from)) move_pid(pids[i], to);
		if (dry_run && to == d_shell) set_oom_adj(pids[i], -900, false);
		if (dry_run && to == d_os) set_oom_adj(pids[i], -500, false);
	}
}

static void sweep(void) {
	if (!scope[0]) return;
	ensure_dir(d_shell);
	ensure_dir(d_os);
	ensure_dir(d_apps);
	sweep_dir(scope, false);
	sweep_dir(d_shell, true);
	char rest[300];
	join(rest, sizeof(rest), scope, "/", "zrn-rest");	/* (zrnperfd's, before) */
	if (is_dir(rest)) {
		sweep_dir(rest, false);
		if (!dry_run && read_procs(rest, (pid_t[1]){0}, 1) == 0) rmdir(rest);
	}
	pid_t one[1];
	if (dry_run || read_procs(scope, one, 1) == 0) {
		enable_controllers(scope);
		enable_controllers(d_apps);
		tree_ready = true;
	} else {
		tree_ready = false;	/* (something forked in between: the next round) */
	}
}

/* ---- reservations ---- */

static void raise_mem(const char *dir, const char *file, long long want) {
	char path[300];
	cgfile(path, sizeof(path), dir, file);
	long long have = read_ll(path, -2);
	if (have == -2 && !dry_run) return;
	if (have != UNLIMITED && have >= want - want % page_size) return;
	if (have == UNLIMITED) return;
	set_mem(dir, file, want);
}

static void reserve(void) {
	if (!scope[0]) return;
	set_mem(d_shell, "memory.min", shell_min);
	set_mem(d_shell, "memory.low", shell_low);
	set_mem(d_shell, "memory.max", UNLIMITED);
	set_mem(d_shell, "memory.high", UNLIMITED);
	set_weight(d_shell, 1000);
	set_mem(d_os, "memory.low", os_low);
	set_weight(d_os, 300);
	/* protection only reaches a cgroup through its parents: the scope and the
	 * slices above it get at least as much (never less than they have) */
	char cg[256];
	snprintf(cg, sizeof(cg), "%s", scope);
	while (strlen(cg) > strlen(CG)) {
		raise_mem(cg, "memory.min", shell_min);
		raise_mem(cg, "memory.low", shell_low + os_low);
		char *slash = strrchr(cg, '/');
		if (!slash) break;
		*slash = 0;
	}
	pid_t pids[MAX_PIDS];
	int n = read_procs(d_shell, pids, MAX_PIDS);
	for (int i = 0; i < n; i++) set_oom_adj(pids[i], -900, false);
	n = read_procs(d_os, pids, MAX_PIDS);
	for (int i = 0; i < n; i++) set_oom_adj(pids[i], -500, false);
}

/* ---- the adaptive limits ---- */

static long long app_usage(struct app *a) {
	char path[340];
	cgfile(path, sizeof(path), a->dir, "memory.current");
	long long cur = read_ll(path, -1);
	if (cur >= 0) return cur;
	long long sum = 0;	/* (a dry run: no cgroup yet) */
	for (int i = 0; i < a->n_pids; i++) sum += proc_rss(a->pids[i]);
	return sum;
}

static long long max_for(long long high) {
	long long m = high + high / 2;
	return m < high + 128 * MB ? high + 128 * MB : m;
}

static void notify_oom(struct app *a) {
	say("%s ran out of memory (oom_kill %lld)", a->name, a->oom_kills);
	if (shell_uid == (uid_t)-1 || dry_run) return;
	char path[64], line[96];
	snprintf(path, sizeof(path), "/run/user/%u/ztmetro.ctl", (unsigned)shell_uid);
	snprintf(line, sizeof(line), "appoom %s\n", a->name);
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	if (write(fd, line, strlen(line)) < 0) fail_once(path, "write");
	close(fd);
}

static bool android_front(void) {
	if (focus_sid <= 0) return false;
	char names_[512];
	proc_names(focus_sid, names_, sizeof(names_));
	return strstr(names_, "waydroid") != NULL;
}

static void apply_limits(struct app *a) {
	if (!enabled) {
		set_mem(a->dir, "memory.high", UNLIMITED);
		set_mem(a->dir, "memory.max", UNLIMITED);
		return;
	}
	if (a->max != UNLIMITED) {
		/* raise max before high, lower high before max */
		char path[340];
		cgfile(path, sizeof(path), a->dir, "memory.max");
		long long have = read_ll(path, UNLIMITED);
		if (have == UNLIMITED || have > a->max) {
			set_mem(a->dir, "memory.high", a->high);
			set_mem(a->dir, "memory.max", a->max);
		} else {
			set_mem(a->dir, "memory.max", a->max);
			set_mem(a->dir, "memory.high", a->high);
		}
	}
}

static void adapt(const struct sys *s) {
	time_t now = time(NULL);
	bool android_fg = android_front();
	long long total_use = 0;
	int n = 0;
	for (int i = 0; i < MAX_APPS; i++) {
		struct app *a = &apps[i];
		if (!a->used) continue;
		char path[340];
		a->cur = app_usage(a);
		cgfile(path, sizeof(path), a->dir, "memory.pressure");
		a->psi = read_psi(path, "some");
		cgfile(path, sizeof(path), a->dir, "memory.events");
		long long eh = read_key(path, "high", 0);
		a->oom_kills = read_key(path, "oom_kill", 0);
		bool grew = !a->fresh && eh > a->events_high;
		a->events_high = eh;
		if (a->oom_seen >= 0 && a->oom_kills > a->oom_seen) notify_oom(a);
		a->oom_seen = a->oom_kills;
		bool fg = a->sid == 0 ? android_fg : (a->sid == focus_sid);
		if (a->fg && !fg) a->unfocused = now;
		a->fg = fg;
		a->seen = grew;	/* (reused: asked for more this round) */
		total_use += a->cur;
		n++;
	}
	if (!n) return;
	long long res = shell_low + os_low;
	long long sys_cur = read_ll(CG "/system.slice/memory.current", 0);
	long long budget = s->total - res - sys_cur - s->headroom;
	bool short_ = (s->psi_some > 10) || s->avail < s->headroom;
	bool room = !short_ && s->avail > s->headroom * 2 && (s->psi_some < 0 || s->psi_some <= 10);

	for (int i = 0; i < MAX_APPS; i++) {
		struct app *a = &apps[i];
		if (!a->used) continue;
		if (a->fresh) {
			long long h = a->cur + a->cur / 2, floor = a->cur + a->cur / 10;
			if (h < 256 * MB) h = 256 * MB;
			/* (within what the others leave of the budget, but never below
			 * what it uses now) */
			if (floor < 256 * MB) floor = 256 * MB;
			if (h > budget - (total_use - a->cur)) h = budget - (total_use - a->cur);
			if (h < floor) h = floor;
			a->high = h;
			a->max = max_for(h);
			a->fresh = false;
		}
		bool wants = a->psi > 5 || a->seen;
		long long others = total_use - a->cur;
		if (wants && room) {
			long long step = a->high / 4 < 32 * MB ? 32 * MB : a->high / 4;
			long long h = a->high + step, cap = budget - others;
			if (h > cap) h = cap;
			if (h > a->high) {
				a->high = h;
				a->max = max_for(h);
			}
		}
		if (a->fg && a->high < a->cur + a->cur / 4) {
			/* in front: never held below what it uses */
			a->high = a->cur + a->cur / 4;
			a->max = max_for(a->high);
		}
	}
	if (short_) {
		/* the app behind that left the front longest ago (never in front: first) */
		struct app *pick = NULL;
		for (int i = 0; i < MAX_APPS; i++) {
			struct app *a = &apps[i];
			if (!a->used || a->fg) continue;
			long long target = a->cur - a->cur / 10;
			if (target < 32 * MB || a->high <= target) continue;
			if (!pick || a->unfocused < pick->unfocused) pick = a;
		}
		if (pick) {
			long long target = pick->cur - pick->cur / 10;
			if (dry_run) printf("  short of memory: %s high %lld -> %lld MB\n", pick->name, pick->high / MB, target / MB);
			pick->high = target;
			pick->max = max_for(target);
		}
	}
	for (int i = 0; i < MAX_APPS; i++) {
		struct app *a = &apps[i];
		if (!a->used) continue;
		if (a->sid) {
			set_weight(a->dir, a->fg ? 200 : 100);
			pid_t pids[MAX_PIDS];
			int k = dry_run ? a->n_pids : read_procs(a->dir, pids, MAX_PIDS);
			for (int j = 0; j < k; j++) set_oom_adj(dry_run ? a->pids[j] : pids[j], a->fg ? 300 : 600, true);
		}
		apply_limits(a);
	}
}

/* apps whose cgroup emptied: forgotten (an oom kill already told) */
static void reap(void) {
	for (int i = 0; i < MAX_APPS; i++) {
		struct app *a = &apps[i];
		if (!a->used) continue;
		if (a->sid == 0) {
			if (!is_dir(a->dir)) a->used = false;
			continue;
		}
		if (dry_run) {
			a->n_pids = 0;	/* (counted again by the next sweep) */
			continue;
		}
		char path[340];
		cgfile(path, sizeof(path), a->dir, "cgroup.events");
		if (!is_dir(a->dir)) {
			a->used = false;
			continue;
		}
		FILE *f = fopen(path, "re");
		bool empty = false;
		if (f) {
			char line[64];
			while (fgets(line, sizeof(line), f)) if (!strncmp(line, "populated 0", 11)) empty = true;
			fclose(f);
		}
		if (!empty) continue;
		cgfile(path, sizeof(path), a->dir, "memory.events");
		long long kills = read_key(path, "oom_kill", 0);
		if (a->oom_seen >= 0 && kills > a->oom_seen) {
			a->oom_kills = kills;
			notify_oom(a);
		}
		if (rmdir(a->dir) != 0 && errno != ENOENT) fail_once(a->dir, "rmdir");
		a->used = false;
	}
	/* app cgroups we did not make this run (a restart): picked up again */
	if (!d_apps[0] || !is_dir(d_apps)) return;
	DIR *d = opendir(d_apps);
	struct dirent *e;
	while (d && (e = readdir(d))) {
		int sid;
		if (sscanf(e->d_name, "app-%d", &sid) == 1 && sid > 0 && !app_get(sid, false)) {
			struct app *a = app_get(sid, true);
			if (a) {
				char path[340];
				cgfile(path, sizeof(path), a->dir, "memory.high");
				long long h = read_ll(path, UNLIMITED);
				if (h != UNLIMITED) {
					a->high = h;
					cgfile(path, sizeof(path), a->dir, "memory.max");
					a->max = read_ll(path, max_for(h));
					a->fresh = false;
				}
			}
		}
	}
	if (d) closedir(d);
}

/* ---- state, status, control ---- */

static void load_state(void) {
	char buf[64];
	if (read_line(STATE, buf, sizeof(buf)) && !strcmp(buf, "enabled 0")) enabled = false;
}

static void save_state(void) {
	if (dry_run) return;
	mkdir(STATE_DIR, 0755);
	FILE *f = fopen(STATE ".new", "we");
	if (!f) {
		fail_once(STATE, "save");
		return;
	}
	fprintf(f, "enabled %d\n", enabled ? 1 : 0);
	if (fclose(f) == 0) rename(STATE ".new", STATE);
}

static long long mb(long long v) {
	return v == UNLIMITED ? -1 : v / MB;
}

static void write_status(const struct sys *s) {
	FILE *f = dry_run ? stdout : fopen(STATUS ".new", "we");
	if (!f) {
		fail_once(STATUS, "write");
		return;
	}
	if (dry_run) printf("--- status (" STATUS ") ---\n");
	fprintf(f, "enabled %d\n", enabled ? 1 : 0);
	fprintf(f, "system %lld %lld %lld %lld %.2f %.2f\n", s->total / MB, s->avail / MB,
		s->zram_used / MB, s->zram_size / MB, s->psi_some, s->psi_full);
	char path[340];
	long long cur = 0;
	if (scope[0]) {
		cgfile(path, sizeof(path), d_shell, "memory.current");
		cur = read_ll(path, -1);
		if (cur < 0 && shell_pid) cur = proc_rss(shell_pid);
	}
	fprintf(f, "reserve shell %lld %lld 1000\n", shell_min / MB, cur / MB);
	cur = 0;
	if (scope[0]) {
		cgfile(path, sizeof(path), d_os, "memory.current");
		cur = read_ll(path, 0);
	}
	fprintf(f, "reserve os %lld %lld 300\n", os_low / MB, cur / MB);
	long long smin = read_ll(CG "/system.slice/memory.min", 0);
	fprintf(f, "reserve system %lld %lld %lld\n", mb(smin), read_ll(CG "/system.slice/memory.current", 0) / MB,
		read_ll(CG "/system.slice/cpu.weight", 100));
	for (int i = 0; i < MAX_APPS; i++) {
		struct app *a = &apps[i];
		if (!a->used) continue;
		bool lim = enabled;
		fprintf(f, "app %d %s %lld %lld %lld %.2f %d %lld\n", a->sid, a->name, a->cur / MB,
			lim ? mb(a->high) : -1, lim ? mb(a->max) : -1, a->psi < 0 ? 0 : a->psi, a->fg ? 1 : 0, a->oom_kills);
	}
	if (dry_run) {
		fflush(stdout);
		return;
	}
	fchmod(fileno(f), 0644);
	if (fclose(f) == 0) rename(STATUS ".new", STATUS);
}

static int ctl_fd = -1;
static bool want_sweep;

static void ctl_open(void) {
	if (dry_run) return;
	struct stat st;
	if (lstat(CTL, &st) == 0 && !S_ISFIFO(st.st_mode)) unlink(CTL);
	if (mkfifo(CTL, 0622) != 0 && errno != EEXIST) {
		fail_once(CTL, "mkfifo");
		return;
	}
	chmod(CTL, 0622);
	ctl_fd = open(CTL, O_RDWR | O_NONBLOCK | O_CLOEXEC);	/* (RDWR: never an EOF) */
	if (ctl_fd < 0) fail_once(CTL, "open");
}

static void ctl_line(char *line) {
	int sid;
	char name[64];
	if (!strcmp(line, "mem on") || !strcmp(line, "mem off")) {
		bool on = line[5] == 'n';
		if (on != enabled) {
			enabled = on;
			say("adaptive app limits %s", on ? "on" : "off");
			if (on) {
				for (int i = 0; i < MAX_APPS; i++) if (apps[i].used) apps[i].fresh = true;
			}
			save_state();
		}
	} else if (sscanf(line, "app %d %63s", &sid, name) == 2 && sid > 0) {
		remember_name(sid, name);
		struct app *a = app_get(sid, false);
		if (a) app_name(sid, a->name, sizeof(a->name));
		want_sweep = true;
	} else if (sscanf(line, "focus %d", &sid) == 1) {
		focus_sid = sid;
		want_sweep = true;
	} else if (line[0]) {
		say("unknown command '%s'", line);
	}
}

static void ctl_read(void) {
	static char buf[4096];
	static size_t have;
	for (;;) {
		ssize_t n = read(ctl_fd, buf + have, sizeof(buf) - 1 - have);
		if (n <= 0) break;
		have += (size_t)n;
		buf[have] = 0;
		char *start = buf, *nl;
		while ((nl = strchr(start, '\n'))) {
			*nl = 0;
			ctl_line(start);
			start = nl + 1;
		}
		have = strlen(start);
		memmove(buf, start, have + 1);
		if (have >= sizeof(buf) - 1) have = 0;	/* (a line too long: dropped) */
	}
}

/* ---- the round ---- */

static void round_(void) {
	struct sys s;
	read_sys(&s);
	reserves(&s);
	if (dry_run) {
		printf("=== round: RAM %lld MB, available %lld MB, headroom %lld MB, PSI some %.2f full %.2f, zram %lld/%lld MB\n",
			s.total / MB, s.avail / MB, s.headroom / MB, s.psi_some, s.psi_full, s.zram_used / MB, s.zram_size / MB);
		printf("    shell min %lld low %lld MB, os low %lld MB\n", shell_min / MB, shell_low / MB, os_low / MB);
	}
	reap();
	if (find_shell()) {
		if (dry_run) printf("    shell %d (sid %d, uid %u) in %s\n", shell_pid, shell_sid, (unsigned)shell_uid, scope);
		sweep();
		reserve();
	}
	if (is_dir(ANDROID_CG)) app_get(0, true);
	adapt(&s);
	write_status(&s);
	want_sweep = false;
}

static void lift_all(void) {
	for (int i = 0; i < MAX_APPS; i++) {
		if (!apps[i].used) continue;
		set_mem(apps[i].dir, "memory.high", UNLIMITED);
		set_mem(apps[i].dir, "memory.max", UNLIMITED);
	}
}

static void on_term(int sig) {
	(void)sig;
	stopping = 1;
}

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--dry-run")) dry_run = true;
		else if (!strcmp(argv[i], "--once")) once = true;
		else {
			fprintf(stderr, "usage: zrn-memd [--dry-run] [--once]\n");
			return 2;
		}
	}
	long ps = sysconf(_SC_PAGESIZE);
	if (ps > 0) page_size = ps;
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	struct sigaction sa = { 0 };
	sa.sa_handler = on_term;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	load_state();
	if (dry_run) {
		printf("zrn-memd dry run: nothing is written (adaptive limits %s)\n", enabled ? "on" : "off");
	} else if (geteuid() != 0) {
		say("needs root (or --dry-run)");
		return 1;
	}
	ctl_open();
	say("started (adaptive app limits %s)", enabled ? "on" : "off");
	struct timespec last = { 0 };
	while (!stopping) {
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		long long ms = (now.tv_sec - last.tv_sec) * 1000LL + (now.tv_nsec - last.tv_nsec) / 1000000;
		if (ms >= 1000 || want_sweep) {
			round_();
			last = now;
			if (once) break;
		}
		struct pollfd p = { ctl_fd, POLLIN, 0 };
		int r = poll(&p, ctl_fd >= 0 ? 1 : 0, 1000);
		if (r > 0 && (p.revents & POLLIN)) ctl_read();
	}
	if (!once) {
		say("stopping: app limits lifted");
		lift_all();
		if (!dry_run) unlink(STATUS);
	}
	return 0;
}
