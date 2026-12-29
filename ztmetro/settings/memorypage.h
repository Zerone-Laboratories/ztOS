/* Settings > applications > memory: zrn-memd's adaptive app limits, what the
 * system has, what the shell, the OS and the daemons keep for themselves, and
 * what each app uses.
 *
 * Status: /run/zrn-memd.status (ZRN_MEMD_STATUS overrides it, for renders
 * only), rewritten by the daemon every tick. Read every 2 s while the page is
 * open: one small read of a tmpfs file opened O_NONBLOCK, never a command.
 * Older than 5 s, or missing, it counts as the daemon not running.
 *
 * Switch: "mem on" / "mem off" written to /run/zrn-memd.ctl, opened
 * O_WRONLY|O_NONBLOCK; ENXIO or ENOENT means nobody reads it.
 *
 * Included by ztsettings.c after passcodepage.h.
 */

#define MEMP_STATUS	"/run/zrn-memd.status"
#define MEMP_CTL	"/run/zrn-memd.ctl"
#define MEMP_APPS	24

struct memp_reserve { bool seen; long min_mb, cur_mb, weight; };
struct memp_app { char name[48]; long cur_mb, high_mb, max_mb, oom; double psi; bool fg; };

static struct {
	bool running;		/* the status file is there and fresh */
	bool enabled;
	long total_mb, avail_mb, zram_mb, zram_size_mb;
	double psi_some, psi_full;
	struct memp_reserve shell, os, system;
	struct memp_app apps[MEMP_APPS];
	int n_apps;
	char error[160];	/* the switch's last failure */
	bool loaded;
} memp;

static const char *memp_status_path(void) {
	const char *p = getenv("ZRN_MEMD_STATUS");
	return p && p[0] ? p : MEMP_STATUS;
}

static int memp_by_use(const void *a, const void *b) {
	const struct memp_app *x = a, *y = b;
	return (y->cur_mb > x->cur_mb) - (y->cur_mb < x->cur_mb);
}

static void memp_load(void) {
	memp.loaded = true;
	memp.running = false;
	memp.n_apps = 0;
	memp.shell.seen = memp.os.seen = memp.system.seen = false;
	const char *path = memp_status_path();
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return;
	struct stat st;
	char buf[8192];
	ssize_t n = fstat(fd, &st) == 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
	close(fd);
	if (n <= 0) return;
	buf[n] = 0;
	if (time(NULL) - st.st_mtime > 5) return;
	memp.running = true;

	for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
		char name[48];
		long a, b, c, d;
		double e, f;
		int fg;
		if (sscanf(line, "enabled %ld", &a) == 1) {
			memp.enabled = a != 0;
		} else if (sscanf(line, "system %ld %ld %ld %ld %lf %lf", &a, &b, &c, &d, &e, &f) == 6) {
			memp.total_mb = a, memp.avail_mb = b, memp.zram_mb = c, memp.zram_size_mb = d;
			memp.psi_some = e, memp.psi_full = f;
		} else if (sscanf(line, "reserve %47s %ld %ld %ld", name, &a, &b, &c) == 4) {
			struct memp_reserve *r = !strcmp(name, "shell") ? &memp.shell : !strcmp(name, "os") ? &memp.os :
				!strcmp(name, "system") ? &memp.system : NULL;
			if (r) *r = (struct memp_reserve){ true, a, b, c };
		} else if (memp.n_apps < MEMP_APPS &&
				sscanf(line, "app %*d %47s %ld %ld %ld %lf %d %ld", name, &a, &b, &c, &e, &fg, &d) == 7) {
			struct memp_app *p = &memp.apps[memp.n_apps++];
			for (char *s = name; *s; s++) if (*s == '_') *s = ' ';
			snprintf(p->name, sizeof(p->name), "%s", name);
			p->cur_mb = a, p->high_mb = b, p->max_mb = c, p->psi = e, p->fg = fg != 0, p->oom = d;
		}
	}
	qsort(memp.apps, memp.n_apps, sizeof(memp.apps[0]), memp_by_use);
}

static void memp_tick(void) {
	memp_load();
	zmc_redraw();
}

static void memp_set(bool on) {
	int fd = open(MEMP_CTL, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		snprintf(memp.error, sizeof(memp.error), errno == ENXIO || errno == ENOENT ?
			"The memory manager is not running, so nothing changed." :
			"Could not reach the memory manager (%s).", strerror(errno));
		return;
	}
	const char *word = on ? "mem on\n" : "mem off\n";
	if (write(fd, word, strlen(word)) != (ssize_t)strlen(word))
		snprintf(memp.error, sizeof(memp.error), "Could not reach the memory manager (%s).", strerror(errno));
	else
		memp.error[0] = 0, memp.enabled = on;	/* shown at once; the next status confirms it */
	close(fd);
}

/* ---- the page ---- */

static const char *memp_summary(char *out, size_t size) {
	if (!memp.loaded) memp_load();
	if (!memp.running) snprintf(out, size, "memory manager not running");
	else snprintf(out, size, "%ld MB free of %.1f GB, app limits %s", memp.avail_mb, memp.total_mb / 1024.0,
		memp.enabled ? "on" : "off");
	return out;
}

static const char *memp_pressure(double psi) {
	return psi < 1 ? "none" : psi < 10 ? "some" : "high";
}

/* cgroup cpu.weight, 100 the default */
static const char *memp_share(long w) {
	return w <= 0 ? "unknown" : w < 50 ? "low" : w <= 150 ? "normal" : w <= 400 ? "high" : "highest";
}

/* a field whose value has a small grey number after it */
static double memp_field_small(cairo_t *cr, double y, const char *caption, const char *value, const char *small) {
	double ny = zmc_field(cr, y, caption, value);
	double x = MARGIN + zmc_text_width(value, FONT_REGULAR, 16) + 8;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text_line(cr, small, FONT_REGULAR, 12, x, y + 21, zmc.width - MARGIN - x);
	return ny;
}

static double memp_reserve_row(cairo_t *cr, double y, const char *title, const struct memp_reserve *r) {
	char v[160];
	if (!r->seen) snprintf(v, sizeof(v), "not reported");
	else snprintf(v, sizeof(v), "%ld MB kept, %ld MB in use, %s CPU share", r->min_mb, r->cur_mb, memp_share(r->weight));
	return zmc_field(cr, y, title, v);
}

static double memp_heading(cairo_t *cr, double y, const char *title) {
	zmc_fg(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 26, MARGIN, y + 12, 0);
	return y + 56;
}

static double memp_note(cairo_t *cr, double y, const char *text) {
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	return y + zmc_text(cr, text, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 16;
}

static double draw_memory(cairo_t *cr) {
	if (!memp.loaded) memp_load();
	char v[200], small[64];
	double y = zmc_header(cr, "memory");

	if (!memp.running) {
		y = memp_note(cr, y, "memory manager not running");
		y = zmc_switch(cr, y, "Adaptive app limits", false, ACT_NONE);
		return memp_note(cr, y, "zrn-memd is not running, so the app limits cannot be changed here.") + 20;
	}

	y = zmc_switch(cr, y, "Adaptive app limits", memp.enabled, ACT_MEM_TOGGLE);
	y = memp_note(cr, y, memp.enabled ?
		"Each app gets a limit that grows and shrinks with what it needs, so one app can't take the phone down." :
		"Apps have no limits now. The shell's and the system's reserved memory stay.");
	if (memp.error[0]) y = memp_note(cr, y, memp.error);

	y = memp_heading(cr, y, "System");
	snprintf(v, sizeof(v), "%ld MB of %ld MB", memp.total_mb - memp.avail_mb, memp.total_mb);
	y = zmc_field(cr, y, "In use", v);
	snprintf(v, sizeof(v), "%ld MB", memp.avail_mb);
	y = zmc_field(cr, y, "Available", v);
	snprintf(v, sizeof(v), "%ld MB of %ld MB", memp.zram_mb, memp.zram_size_mb);
	y = zmc_field(cr, y, "Compressed (zram)", v);
	snprintf(small, sizeof(small), "%.1f", memp.psi_some);
	y = memp_field_small(cr, y, "Memory pressure", memp_pressure(memp.psi_some), small);

	y = memp_heading(cr, y, "Reserved");
	y = memp_reserve_row(cr, y, "Shell", &memp.shell);
	y = memp_reserve_row(cr, y, "OS components", &memp.os);
	y = memp_reserve_row(cr, y, "System daemons", &memp.system);

	y = memp_heading(cr, y, "Apps");
	if (!memp.n_apps) y = memp_note(cr, y, "No apps are running.");
	for (int i = 0; i < memp.n_apps; i++) {
		const struct memp_app *p = &memp.apps[i];
		char caption[96], limit[32], oom[48] = "";
		long lim = p->high_mb >= 0 ? p->high_mb : p->max_mb;
		if (lim < 0 || !memp.enabled) snprintf(limit, sizeof(limit), "no limit");
		else snprintf(limit, sizeof(limit), "limit %ld MB", lim);
		if (p->oom > 0) snprintf(oom, sizeof(oom), ", closed %ld time%s for memory", p->oom, p->oom == 1 ? "" : "s");
		snprintf(caption, sizeof(caption), "%s%s", p->name, p->fg ? " \xc2\xb7 in front" : "");
		snprintf(v, sizeof(v), "%ld MB, %s%s", p->cur_mb, limit, oom);
		y = zmc_field(cr, y, caption, v);
	}
	return y + 20;
}

static bool memp_activate(int action, int arg) {
	(void)arg;
	if (action != ACT_MEM_TOGGLE) return false;
	if (memp.running) memp_set(!memp.enabled);
	zmc_redraw();
	return true;
}

static void memp_arrived(void) {
	memp.error[0] = 0;
	memp_load();
	zmc_every(2000, memp_tick);
}
