/*
 * ztMETRO Desktop Mode, C: the status bar's icons, the desktop switcher, the
 * shade's data.
 *
 * In Desktop Mode each glyph group of the status bar (on the view's left)
 * leans DESK_ST_TILT_DEG toward the screen's right, as if it looked at what is
 * open; under the mouse it turns to face you. Clicked, it opens the action
 * centre, the same sheet, but where the quick actions are it shows what that
 * icon stands for: the Wi-Fi networks, the Bluetooth devices, the battery's
 * charge and time, today and its month, the mobile network. Content, not
 * chrome: lines of type, no boxes. The lines come in as a turnstile, one after
 * another, so you see that this is the panel of the icon you pressed.
 *
 * In the middle of the bar, the virtual desktops: one numeral each, the one
 * shown at full ink, an accent mark beside it that slides with the desktops
 * themselves (desk_slide), so it tells you where you are while it moves.
 *
 * Everything here draws from what the shell already knows (the modem's report,
 * ztos-bt-state, the battery), with two lists read from nmcli and bluetoothctl
 * through a pipe the event loop watches: nothing here waits.
 */
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <spawn.h>

extern char **environ;

/* (defined further on in ztmetro.c, by the status bar's drawing) */
static float smooth01(float t);
static float g_cell_fit;
static void bar_cell_quad(struct zt_server *server, struct zt_layer *layer, float x0, float y0,
	float x1, float y1, float cx, float cy, float angle, float alpha);
static float status_cell_fit(struct zt_server *server, bool lock, int k);

/* ---- the lean ------------------------------------------------------------- */

static bool g_desk_st_init;	/* desk_st_tilt[] set to their rest */

static void desk_st_rest(struct zt_server *server) {
	if (g_desk_st_init) {
		return;
	}
	g_desk_st_init = true;
	for (int k = 0; k < ST_CELLS_MAX; k++) {
		server->desk_st_tilt[k] = k == server->desk_st_hover ? 0.0f : DESK_ST_TILT_DEG;
	}
}

static void desk_status_hover(struct zt_server *server, double gx, double gy) {
	desk_st_rest(server);
	int hit = -1;
	if (desk_on(server) && !server->locked && gy >= 0 && gy < STATUS_H) {
		for (int k = 0; k < ST_CELLS; k++) {
			if (server->st_cell[k].on && gx >= server->st_cell[k].x0 && gx < server->st_cell[k].x1) {
				hit = k;
				break;
			}
		}
	}
	if (hit == server->desk_st_hover) {
		return;
	}
	/* (turning as a pressed tile comes back up: TiltUp) */
	if (server->desk_st_hover >= 0) {
		animate_wplog(server, &server->desk_st_tilt[server->desk_st_hover], DESK_ST_TILT_DEG, DESK_ST_TILT_MS, 0,
			DESK_TURN_LOG);
	}
	if (hit >= 0) {
		animate_wplog(server, &server->desk_st_tilt[hit], 0.0f, DESK_ST_TILT_MS, 0, DESK_TURN_LOG);
	}
	server->desk_st_hover = hit;
	damage(server);
}

/* One part of a layer (its points x0..x1, y0..y1) through `base`, which maps
 * the part's own points (0..w, 0..h) onto the screen. */
static void desk_layer_part(struct zt_server *server, struct zt_layer *layer, float x0, float y0,
		float x1, float y1, const float base[16], float alpha) {
	x0 = fmaxf(x0, 0.0f);
	y0 = fmaxf(y0, 0.0f);
	x1 = fminf(x1, (float)layer->w);
	y1 = fminf(y1, (float)layer->h);
	float w = x1 - x0, h = y1 - y0, m[16];
	if (w <= 0 || h <= 0 || !layer->tex || !layer->tw || !layer->th || alpha <= 0.003f) {
		return;
	}
	memcpy(m, base, sizeof(m));
	mat_scale(m, w, h);
	server->uv_off[0] = x0 * (float)layer->pw / (float)layer->w / (float)layer->tw;
	server->uv_off[1] = y0 * (float)layer->ph / (float)layer->h / (float)layer->th;
	quad(server, GL_TEXTURE_2D, layer->tex, m, alpha, true, false,
		w * (float)layer->pw / (float)layer->w / (float)layer->tw,
		h * (float)layer->ph / (float)layer->h / (float)layer->th);
	server->uv_off[0] = server->uv_off[1] = 0;
}

/* A status icon's tunnel (desk_tunnel), on the glass: its vanishing point
 * DESK_TUNNEL_VP toward the screen's middle from the icon's middle (gx, gy),
 * the status bar being the view's left wall. */
static void desk_st_tunnel_at(struct zt_server *server, float m[16], float gx, float gy) {
	double vx, vy, px, py;
	phys_to_view(server, gx, gy, &vx, &vy);
	view_to_phys(server, vx + DESK_TUNNEL_VP, vy, &px, &py);
	desk_tunnel(m, (float)px, (float)py);
}

/* A glyph group as bar_cell_quad draws it, turned upright by `angle` and then
 * leaned `lean` degrees about its own upright vertical: positive faces the
 * screen's right (as the rail's RAIL_SLANT_DEG faces Start), seen from in
 * front of its own middle. */
static void desk_cell_leaned(struct zt_server *server, struct zt_layer *layer, float x0, float y0,
		float x1, float y1, float cx, float cy, float angle, float lean, float fit, float alpha) {
	float m[16];
	mat_identity(m);
	desk_st_tunnel_at(server, m, cx, cy);	/* (a wall of the tunnel: its own eye, near) */
	mat_translate(m, cx, cy);
	mat_rotate_z(m, angle);
	mat_rotate_y(m, lean);
	mat_scale(m, fit, fit);
	mat_translate(m, -(fminf(x1, (float)layer->w) - fmaxf(x0, 0.0f)) / 2,
		-(fminf(y1, (float)layer->h) - fmaxf(y0, 0.0f)) / 2);
	server->quad_aa = true;
	desk_layer_part(server, layer, x0, y0, x1, y1, m, alpha);
	server->quad_aa = false;
}

static bool desk_status_cell_draw(struct zt_server *server, struct zt_layer *l, int k,
		float x0, float y0, float x1, float y1, float cx, float cy, float angle, float alpha) {
	desk_st_rest(server);
	float lean = k >= 0 && k < ST_CELLS_MAX ? server->desk_st_tilt[k] : 0.0f;
	if (k == ST_CLOCK) {
		float up = fminf(fabsf(angle), 180.0f - fabsf(angle));
		float two = smooth01((up - 30.0f) / 30.0f);	/* (status_cells_draw's) */
		desk_cell_leaned(server, l, x0, y0, x1, y1, cx, cy, angle, lean, 1.0f, (1.0f - two) * alpha);
		struct zt_layer *c2 = &server->status_clock2;
		if (two > 0.003f && c2->tex) {
			desk_cell_leaned(server, c2, 0, 0, (float)c2->w, (float)c2->h, cx, cy, angle, lean, 1.0f,
				two * alpha);
		}
		return true;
	}
	desk_cell_leaned(server, l, x0, y0, x1, y1, cx, cy, angle, lean, status_cell_fit(server, false, k), alpha);
	return true;
}

/* ---- the desktop switcher ------------------------------------------------- */

#define DESK_SW_DIG_W	14.0	/* a numeral's cell in desk_ws_layer */
#define DESK_SW_DIG_H	20.0
#define DESK_SW_PITCH	18.0f	/* along the bar (the glass's x) */
#define DESK_SW_MARK_W	2.0	/* the accent mark beside the current numeral */
#define DESK_SW_MARK_H	14.0

static uint64_t g_desk_ws_sig;

static void desk_ws_bake(struct zt_server *server) {
	uint64_t sig = ((uint64_t)shell_fg_color(server) << 32) ^ server->accent ^
		((uint64_t)(server->scale * 1000) << 8) ^ 0x5157;
	if (server->desk_ws_layer.tex && g_desk_ws_sig == sig) {
		return;
	}
	g_desk_ws_sig = sig;
	double w = DESK_SW_DIG_W * DESK_MAX_WS + DESK_SW_MARK_W + 2;
	cairo_t *cr;
	struct zt_buffer *buf = zt_buffer_create(server, w, DESK_SW_DIG_H, &cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	set_rgb(cr, shell_fg_color(server));
	for (int i = 0; i < DESK_MAX_WS; i++) {
		char d[12];
		snprintf(d, sizeof(d), "%d", i + 1);
		draw_text(cr, d, FONT_LIGHT, 15, i * DESK_SW_DIG_W, 0, DESK_SW_DIG_W, DESK_SW_DIG_H, true);
	}
	set_rgb(cr, server->accent);
	cairo_rectangle(cr, DESK_SW_DIG_W * DESK_MAX_WS + 1, (DESK_SW_DIG_H - DESK_SW_MARK_H) / 2,
		DESK_SW_MARK_W, DESK_SW_MARK_H);
	cairo_fill(cr);
	zt_buffer_show(server, &server->desk_ws_layer, buf, cr, w, DESK_SW_DIG_H);
}

/* The switcher's pitch along the glass's x, shrunk if it would reach a glyph
 * group; its first numeral's middle. */
static float desk_sw_layout(struct zt_server *server, float *first) {
	int n = desk_count(server);
	n = n < 1 ? 1 : n > DESK_MAX_WS ? DESK_MAX_WS : n;
	float mid = server->width / 2.0f, pitch = DESK_SW_PITCH;
	for (int tries = 0; tries < 4; tries++) {
		float a = mid - pitch * n / 2.0f, b = mid + pitch * n / 2.0f;
		bool clear = true;
		for (int k = 0; k < ST_CELLS; k++) {
			if (server->st_cell[k].on && server->st_cell[k].x1 > a && server->st_cell[k].x0 < b) {
				clear = false;
			}
		}
		if (clear) {
			break;
		}
		pitch *= 0.8f;
	}
	*first = mid - pitch * (n - 1) / 2.0f;
	return pitch;
}

/* Where desktop slot k (0 the top one, fractional while sliding) sits along
 * the bar (the glass's x): the desktops read top to bottom in the VIEW, the
 * one above above, whichever way the glass's x runs in it (turned 90, the
 * glass's x runs up the view). */
static float desk_sw_at(struct zt_server *server, float first, float pitch, int n, float k) {
	double ax, ay, bx, by;
	phys_to_view(server, 0, 0, &ax, &ay);
	phys_to_view(server, 1, 0, &bx, &by);
	bool down = by - ay >= 0.0;	/* the glass's x runs down the view */
	return first + pitch * (down ? k : (float)(n - 1) - k);
}

static void desk_switcher_draw(struct zt_server *server, float angle) {
	if (!desk_on(server) || server->locked) {
		return;
	}
	desk_ws_bake(server);
	struct zt_layer *l = &server->desk_ws_layer;
	if (!l->tex) {
		return;
	}
	int n = desk_count(server), cur = desk_current(server);
	n = n < 1 ? 1 : n > DESK_MAX_WS ? DESK_MAX_WS : n;
	float first, pitch = desk_sw_layout(server, &first);
	float fit = pitch / DESK_SW_PITCH, cy = STATUS_H / 2.0f;
	for (int i = 0; i < n; i++) {
		g_cell_fit = fit;
		bar_cell_quad(server, l, (float)(i * DESK_SW_DIG_W), 0, (float)((i + 1) * DESK_SW_DIG_W),
			(float)DESK_SW_DIG_H, desk_sw_at(server, first, pitch, n, (float)i), cy, angle, i == cur ? 1.0f : 0.4f);
	}
	/* the mark: beside the numeral shown (toward the content: the glass's
	 * bottom of the bar), riding the slide between two */
	float at = desk_sw_at(server, first, pitch, n, fminf(fmaxf(desk_slide(server), 0.0f), (float)(n - 1)));
	float mx = (float)(DESK_SW_DIG_W * DESK_MAX_WS + 1);
	/* the numeral's upright "below" is, turned, along the glass: put the mark
	 * at the bar's inner edge, a mark across the bar there */
	float m[16];
	mat_identity(m);
	mat_translate(m, at, (float)STATUS_H - 3.0f);
	mat_rotate_z(m, 90.0f);
	mat_scale(m, fit, fit);
	mat_translate(m, -(float)DESK_SW_MARK_W / 2, -(float)DESK_SW_MARK_H / 2);
	desk_layer_part(server, l, mx, (float)(DESK_SW_DIG_H - DESK_SW_MARK_H) / 2,
		mx + (float)DESK_SW_MARK_W, (float)(DESK_SW_DIG_H + DESK_SW_MARK_H) / 2, m, 1.0f);
	g_cell_fit = 1.0f;
}

/* the numeral under (gx, gy) on the glass, -1 none */
static int desk_switcher_index(struct zt_server *server, double gx, double gy) {
	if (!desk_on(server) || gy < 0 || gy >= STATUS_H) {
		return -1;
	}
	int n = desk_count(server);
	n = n < 1 ? 1 : n > DESK_MAX_WS ? DESK_MAX_WS : n;
	float first, pitch = desk_sw_layout(server, &first);
	int i = (int)floorf((float)(gx - (first - pitch / 2)) / pitch);
	if (i < 0 || i >= n) {
		return -1;
	}
	return (int)lroundf(desk_sw_at(server, 0.0f, 1.0f, n, (float)i));	/* (the slot there is that desktop's) */
}
static bool desk_switcher_hit(struct zt_server *server, double gx, double gy) {
	return desk_switcher_index(server, gx, gy) >= 0;
}

/* ---- the lists read in the background ----------------------------------- */

enum { DESK_JOB_WIFI, DESK_JOB_BT, DESK_JOBS };
struct desk_job {
	int fd;
	struct wl_event_source *src;
	char buf[4096];
	size_t len;
	char done[4096];	/* the last whole answer */
	bool have;
	uint32_t ms;		/* when it was started */
};
static struct desk_job g_desk_job[DESK_JOBS] = { { .fd = -1 }, { .fd = -1 } };
static const char *const desk_job_cmd[DESK_JOBS] = {
	"nmcli -t -f ACTIVE,SSID,SIGNAL,SECURITY dev wifi list --rescan auto",
	"bluetoothctl devices Connected",
};

static int desk_job_read(int fd, uint32_t mask, void *data) {
	struct zt_server *server = data;
	struct desk_job *j = NULL;
	int which = 0;
	for (int i = 0; i < DESK_JOBS; i++) {
		if (g_desk_job[i].fd == fd) {
			j = &g_desk_job[i];
			which = i;
		}
	}
	if (!j) {
		return 0;
	}
	ssize_t got = 0;
	if (mask & WL_EVENT_READABLE) {
		got = read(fd, j->buf + j->len, sizeof(j->buf) - 1 - j->len);
		if (got > 0) {
			j->len += (size_t)got;
			if (j->len < sizeof(j->buf) - 1) {
				return 0;
			}
		} else if (got < 0 && (errno == EAGAIN || errno == EINTR)) {
			return 0;
		}
	}
	/* the end (or full): that is the answer */
	j->buf[j->len] = 0;
	memcpy(j->done, j->buf, j->len + 1);
	j->have = true;
	wl_event_source_remove(j->src);
	j->src = NULL;
	close(j->fd);
	j->fd = -1;
	wlr_log(WLR_INFO, "desk-status: %s read, %zu bytes", which == DESK_JOB_WIFI ? "wifi" : "bt", j->len);
	if (server->desk_shade_entry >= 0) {
		desk_shade_info_bake(server);
		damage(server);
	}
	return 0;
}

/* (SIGCHLD is ignored: the child is reaped for us) */
static void desk_job_start(struct zt_server *server, int which) {
	struct desk_job *j = &g_desk_job[which];
	uint32_t now = now_ms();
	if (j->fd >= 0 || (j->have && now - j->ms < 8000)) {
		return;
	}
	int p[2];
	if (pipe2(p, O_CLOEXEC) < 0) {
		return;
	}
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, p[1], 1);
	posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	char cmd[256];
	snprintf(cmd, sizeof(cmd), "exec timeout 10 %s", desk_job_cmd[which]);
	char *argv[] = { "/bin/sh", "-c", cmd, NULL };
	pid_t pid;
	int rc = posix_spawn(&pid, "/bin/sh", &fa, NULL, argv, environ);
	posix_spawn_file_actions_destroy(&fa);
	close(p[1]);
	if (rc != 0) {
		close(p[0]);
		return;
	}
	fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);
	j->fd = p[0];
	j->len = 0;
	j->ms = now;
	j->src = wl_event_loop_add_fd(server->loop, p[0], WL_EVENT_READABLE, desk_job_read, server);
	if (!j->src) {
		close(p[0]);
		j->fd = -1;
	}
}

/* ---- the panel's data ---------------------------------------------------- */

#define DESK_INFO_LINES	24
struct desk_info_line {
	char text[96];
	double x, y, w;		/* in the panel's points */
	double size;
	int ink;		/* 0 the theme's ink, 1 its secondary, 2 the accent */
	bool light;		/* Segoe UI Light, else Semilight */
	bool centre;
};
struct desk_info {
	struct desk_info_line line[DESK_INFO_LINES];
	int n;
	bool cal;		/* a month's grid (info_clock) */
	double cal_gx, cal_gy, cal_cw, cal_rh;
	int cal_lead, cal_days, cal_today;
};

static void info_put(struct desk_info *in, double x, double y, double w, double size, int ink,
		bool light, bool centre, const char *fmt, ...) __attribute__((format(printf, 9, 10)));
static void info_put(struct desk_info *in, double x, double y, double w, double size, int ink,
		bool light, bool centre, const char *fmt, ...) {
	if (in->n >= DESK_INFO_LINES) {
		return;
	}
	struct desk_info_line *l = &in->line[in->n++];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(l->text, sizeof(l->text), fmt, ap);
	va_end(ap);
	l->x = x;
	l->y = y;
	l->w = w;
	l->size = size;
	l->ink = ink;
	l->light = light;
	l->centre = centre;
}

/* the panel: where the quick actions are, from the first to the eighth */
static void desk_info_rect(struct zt_server *server, double *x, double *y, double *w, double *h) {
	double ax, ay, aw, ah, bx, by, bw, bh;
	shade_tile_rect(server, 0, &ax, &ay, &aw, &ah);
	shade_tile_rect(server, 7, &bx, &by, &bw, &bh);
	*x = ax;
	*y = ay;
	*w = bx + bw - ax;
	*h = by + bh - ay;
}

#define INFO_HEAD	20.0	/* Segoe UI Light: the entry's name */
#define INFO_ROW	15.0
#define INFO_PITCH	19.0
#define INFO_TOP	30.0	/* the first row under the name */

static void desk_wlan_ip(char *out, size_t n) {
	out[0] = 0;
	struct ifaddrs *ifs;
	if (getifaddrs(&ifs) != 0) {
		return;
	}
	for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && i->ifa_name &&
				strncmp(i->ifa_name, "wl", 2) == 0 && (i->ifa_flags & IFF_UP)) {
			inet_ntop(AF_INET, &((struct sockaddr_in *)i->ifa_addr)->sin_addr, out, (socklen_t)n);
			break;
		}
	}
	freeifaddrs(ifs);
}

/* nmcli -t: fields split at ':' not after '\', which escapes */
static int nm_fields(char *line, char **f, int max) {
	int n = 0;
	char *w = line, *start = line;
	for (char *r = line; ; r++) {
		if (*r == '\\' && r[1]) {
			*w++ = *++r;
			continue;
		}
		if (*r == ':' || *r == 0) {
			bool end = *r == 0;
			*w++ = 0;
			if (n < max) f[n++] = start;
			start = w;
			if (end) break;
			continue;
		}
		*w++ = *r;
	}
	return n;
}

static void info_wifi(struct zt_server *server, struct desk_info *in, double w) {
	double half = floor(w / 2);
	info_put(in, 0, 0, half, INFO_HEAD, 0, true, false, "wi-fi");
	char ssid[64] = "", sec[32] = "";
	int signal = -1;
	char nets[5][64];
	int nsig[5], nn = 0;
	struct desk_job *j = &g_desk_job[DESK_JOB_WIFI];
	if (j->have) {
		char copy[sizeof(j->done)];
		memcpy(copy, j->done, sizeof(copy));
		for (char *save = NULL, *ln = strtok_r(copy, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
			char *f[4];
			if (nm_fields(ln, f, 4) < 4 || !f[1][0]) {
				continue;
			}
			if (strcmp(f[0], "yes") == 0) {
				snprintf(ssid, sizeof(ssid), "%s", f[1]);
				snprintf(sec, sizeof(sec), "%s", f[3]);
				signal = atoi(f[2]);
				continue;
			}
			bool dup = false;
			for (int i = 0; i < nn; i++) {
				dup |= strcmp(nets[i], f[1]) == 0;
			}
			if (!dup && nn < 5) {
				snprintf(nets[nn], sizeof(nets[nn]), "%s", f[1]);
				nsig[nn++] = atoi(f[2]);
			}
		}
	}
	bool up = server->shade_wifi;
	char ip[64];
	desk_wlan_ip(ip, sizeof(ip));
	double y = INFO_TOP;
	if (!up && !ip[0]) {
		info_put(in, 0, y, half, INFO_ROW, 1, false, false, "off or not connected");
	} else {
		info_put(in, 0, y, half, INFO_ROW, 0, false, false, "%s", ssid[0] ? ssid : "connected");
		y += INFO_PITCH;
		if (signal >= 0) {
			info_put(in, 0, y, half, INFO_ROW, 1, false, false, "signal %d%%", signal);
		} else {
			info_put(in, 0, y, half, INFO_ROW, 1, false, false, "%d of 3 bars",
				server->wifi_bars < 0 ? 0 : server->wifi_bars);
		}
		y += INFO_PITCH;
		if (sec[0]) {
			info_put(in, 0, y, half, INFO_ROW, 1, false, false, "%s", sec);
			y += INFO_PITCH;
		}
		if (ip[0]) {
			info_put(in, 0, y, half, INFO_ROW, 1, false, false, "%s", ip);
		}
	}
	/* the others in range */
	double rx = half + 8, rw = w - rx;
	info_put(in, rx, 4, rw, INFO_ROW, 2, false, false, "networks");
	if (!j->have) {
		info_put(in, rx, INFO_TOP, rw, INFO_ROW, 1, false, false, "looking\xe2\x80\xa6");
	} else if (nn == 0) {
		info_put(in, rx, INFO_TOP, rw, INFO_ROW, 1, false, false, "none other");
	}
	for (int i = 0; i < nn && i < 5; i++) {
		info_put(in, rx, INFO_TOP + i * INFO_PITCH, rw - 34, INFO_ROW, 0, false, false, "%s", nets[i]);
		info_put(in, w - 32, INFO_TOP + i * INFO_PITCH, 32, INFO_ROW, 1, false, false, "%d", nsig[i]);
	}
}

static void info_bt(struct zt_server *server, struct desk_info *in, double w) {
	double half = floor(w / 2);
	info_put(in, 0, 0, half, INFO_HEAD, 0, true, false, "bluetooth");
	double y = INFO_TOP;
	info_put(in, 0, y, half, INFO_ROW, 0, false, false, "%s", server->bt_on ? "on" : "off");
	y += INFO_PITCH;
	if (server->bt_name[0]) {
		info_put(in, 0, y, half, INFO_ROW, 0, false, false, "%s", server->bt_name);
		y += INFO_PITCH;
		if (server->bt_battery >= 0) {
			info_put(in, 0, y, half, INFO_ROW, 1, false, false, "battery %d%%", server->bt_battery);
			y += INFO_PITCH;
		}
		if (server->bt_streaming) {
			info_put(in, 0, y, half, INFO_ROW, 1, false, false, "playing audio");
		}
	}
	double rx = half + 8, rw = w - rx;
	info_put(in, rx, 4, rw, INFO_ROW, 2, false, false, "connected");
	struct desk_job *j = &g_desk_job[DESK_JOB_BT];
	if (!j->have) {
		info_put(in, rx, INFO_TOP, rw, INFO_ROW, 1, false, false, server->bt_on ? "looking\xe2\x80\xa6" : "nothing");
		return;
	}
	int n = 0;
	char copy[sizeof(j->done)];
	memcpy(copy, j->done, sizeof(copy));
	for (char *save = NULL, *ln = strtok_r(copy, "\n", &save); ln && n < 5; ln = strtok_r(NULL, "\n", &save)) {
		/* "Device AA:BB:CC:DD:EE:FF Name" */
		if (strncmp(ln, "Device ", 7) != 0 || strlen(ln) < 25) {
			continue;
		}
		info_put(in, rx, INFO_TOP + n * INFO_PITCH, rw, INFO_ROW, 0, false, false, "%s", ln + 25);
		n++;
	}
	if (n == 0) {
		info_put(in, rx, INFO_TOP, rw, INFO_ROW, 1, false, false, "nothing");
	}
}

static long sysfs_long(const char *dir, const char *name) {
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "r");
	if (!f) {
		return -1;
	}
	long v = -1;
	if (fscanf(f, "%ld", &v) != 1) {
		v = -1;
	}
	fclose(f);
	return v;
}

static void info_battery(struct zt_server *server, struct desk_info *in, double w) {
	info_put(in, 0, 0, w, INFO_HEAD, 0, true, false, "battery");
	/* the first battery: its charge, and how fast it moves */
	char dir[128] = "";
	glob_t g;
	if (glob("/sys/class/power_supply/*/type", 0, NULL, &g) == 0) {
		for (size_t i = 0; i < g.gl_pathc && !dir[0]; i++) {
			FILE *f = fopen(g.gl_pathv[i], "r");
			char t[32] = "";
			if (f) {
				if (!fgets(t, sizeof(t), f)) t[0] = 0;
				fclose(f);
			}
			if (strncmp(t, "Battery", 7) == 0) {
				snprintf(dir, sizeof(dir), "%.*s", (int)(strlen(g.gl_pathv[i]) - 5), g.gl_pathv[i]);
			}
		}
		globfree(&g);
	}
	long now = -1, full = -1, rate = -1;
	if (dir[0]) {
		now = sysfs_long(dir, "energy_now");
		full = sysfs_long(dir, "energy_full");
		rate = sysfs_long(dir, "power_now");
		if (now < 0) {
			now = sysfs_long(dir, "charge_now");
			full = sysfs_long(dir, "charge_full");
			rate = sysfs_long(dir, "current_now");
		}
	}
	rate = rate < 0 ? -rate : rate;
	double y = INFO_TOP;
	info_put(in, 0, y, w, INFO_ROW, 0, false, false, "%d%%", server->battery_level);
	y += INFO_PITCH;
	const char *state = server->battery_full ? "full" : server->charging ? "charging" : "on battery";
	info_put(in, 0, y, w, INFO_ROW, 1, false, false, "%s", state);
	y += INFO_PITCH;
	if (rate > 0 && now >= 0 && !server->battery_full) {
		double hours = server->charging ? (full > now ? (double)(full - now) / rate : 0) : (double)now / rate;
		int mins = (int)lround(hours * 60);
		if (mins > 0 && mins < 100 * 60) {
			info_put(in, 0, y, w, INFO_ROW, 1, false, false, "%d h %02d min %s", mins / 60, mins % 60,
				server->charging ? "until full" : "left");
			y += INFO_PITCH;
		}
	}
	if (server->power_have && server->power_text[0]) {
		info_put(in, 0, y, w, INFO_ROW, 1, false, false, "%s", server->power_text);
	}
}

static void info_clock(struct zt_server *server, struct desk_info *in, double w) {
	time_t t = time(NULL);
	struct tm tm;
	localtime_r(&t, &tm);
	double half = floor(w * 0.45);
	char s[64];
	info_put(in, 0, 0, half, INFO_HEAD, 0, true, false, "today");
	strftime(s, sizeof(s), "%A", &tm);
	for (char *c = s; *c; c++) *c = (char)tolower((unsigned char)*c);
	info_put(in, 0, INFO_TOP, half, INFO_ROW, 0, false, false, "%s", s);
	strftime(s, sizeof(s), "%-d %B %Y", &tm);
	info_put(in, 0, INFO_TOP + INFO_PITCH, half, INFO_ROW, 1, false, false, "%s", s);
	strftime(s, sizeof(s), "%H:%M", &tm);
	info_put(in, 0, INFO_TOP + 2 * INFO_PITCH, half, INFO_ROW, 1, false, false, "%s", s);
	/* the month: Monday first, today in the accent */
	double gx = half + 6, cw = (w - gx) / 7.0, rh = 14.0, gy = 2;
	strftime(s, sizeof(s), "%B", &tm);
	for (char *c = s; *c; c++) *c = (char)tolower((unsigned char)*c);
	info_put(in, gx, gy, w - gx, 13, 2, false, false, "%s", s);
	gy += 17;
	static const char *const wd[7] = { "m", "t", "w", "t", "f", "s", "s" };
	for (int c = 0; c < 7; c++) {
		info_put(in, gx + c * cw, gy, cw, 11, 1, false, true, "%s", wd[c]);
	}
	gy += rh;
	struct tm first = tm;
	first.tm_mday = 1;
	mktime(&first);
	int lead = (first.tm_wday + 6) % 7;
	struct tm next = tm;
	next.tm_mon++;
	next.tm_mday = 0;	/* the last day of this month */
	mktime(&next);
	int days = next.tm_mday;
	/* (a numeral each would be more lines than DESK_INFO_LINES: the days
	 * are painted by desk_info_paint from this) */
	in->cal = true;
	in->cal_gx = gx;
	in->cal_gy = gy;
	in->cal_cw = cw;
	in->cal_rh = rh;
	in->cal_lead = lead;
	in->cal_days = days;
	in->cal_today = tm.tm_mday;
}

static void info_signal(struct zt_server *server, struct desk_info *in, double w) {
	info_put(in, 0, 0, w, INFO_HEAD, 0, true, false, "mobile network");
	double y = INFO_TOP;
	if (server->cell_airplane) {
		info_put(in, 0, y, w, INFO_ROW, 0, false, false, "airplane mode");
		return;
	}
	if (!server->cell_known) {
		info_put(in, 0, y, w, INFO_ROW, 1, false, false, "no modem");
		return;
	}
	info_put(in, 0, y, w, INFO_ROW, 0, false, false, "%s",
		server->cell_operator[0] ? server->cell_operator : "no network");
	y += INFO_PITCH;
	info_put(in, 0, y, w, INFO_ROW, 1, false, false, "%s%s%d of 5 bars",
		server->cell_tech, server->cell_tech[0] ? "  \xc2\xb7  " : "", server->cell_bars);
	y += INFO_PITCH;
	if (server->cell_reg[0]) {
		info_put(in, 0, y, w, INFO_ROW, 1, false, false, "%s", server->cell_reg);
		y += INFO_PITCH;
	}
	info_put(in, 0, y, w, INFO_ROW, 1, false, false, "mobile data %s%s",
		server->cell_data_on ? "on" : "off", server->cell_data ? ", connected" : "");
	y += INFO_PITCH;
	if (server->cell_sim[0]) {
		info_put(in, 0, y, w, INFO_ROW, 1, false, false, "sim %s", server->cell_sim);
	}
}

static uint64_t info_hash(const void *p, size_t n, uint64_t s) {
	const unsigned char *b = p;
	for (size_t i = 0; i < n; i++) {
		s = (s ^ b[i]) * 1099511628211ull;
	}
	return s;
}

/* the lines' bands for the turnstile: the name, then a band per row */
#define DESK_INFO_BANDS	8
static float g_info_t = 1.0f;		/* the lines coming in: 0..1 over g_info_ms */
static uint32_t g_info_ms = 1;
static int g_info_drawn = DESK_ENTRY_NONE;	/* what the sheet shows (kept while it closes) */
static int g_info_baked = DESK_ENTRY_NONE;

static void desk_shade_info_bake(struct zt_server *server) {
	int e = server->desk_shade_entry;
	if (e < 0) {
		return;
	}
	if (e == DESK_ENTRY_WIFI) {
		desk_job_start(server, DESK_JOB_WIFI);
	} else if (e == DESK_ENTRY_BT && server->bt_on) {
		desk_job_start(server, DESK_JOB_BT);
	}
	double rx, ry, w, h;
	desk_info_rect(server, &rx, &ry, &w, &h);
	struct desk_info in;
	memset(&in, 0, sizeof(in));
	switch (e) {
	case DESK_ENTRY_WIFI: info_wifi(server, &in, w); break;
	case DESK_ENTRY_BT: info_bt(server, &in, w); break;
	case DESK_ENTRY_BATTERY: info_battery(server, &in, w); break;
	case DESK_ENTRY_CLOCK: info_clock(server, &in, w); break;
	default: info_signal(server, &in, w); break;
	}
	uint64_t sig = info_hash(&in, sizeof(in), 1469598103934665603ull);
	sig = sig * 31 + shell_fg_color(server);
	sig = sig * 31 + server->accent;
	sig = sig * 31 + (uint64_t)(server->scale * 1000);
	sig = sig * 31 + (uint64_t)(w * 64) + (uint64_t)(h * 64) * 7;
	if (e != g_info_baked) {
		/* a new entry: its lines come in again */
		g_info_baked = e;
		g_info_t = 0.0f;
		g_info_ms = (uint32_t)(TILE_ROW_MS * (DESK_INFO_BANDS - 1) + TILE_OUT_LIFE_MS);
		animate(server, &g_info_t, 1.0f, g_info_ms, 0, true);
		wlr_log(WLR_INFO, "desk-status: entry %d shown", e);
	}
	if (server->desk_info_layer.tex && server->desk_info_sig == sig) {
		return;
	}
	server->desk_info_sig = sig;
	cairo_t *cr;
	struct zt_buffer *buf = zt_buffer_create(server, w, h, &cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	uint32_t fg = shell_fg_color(server);
	for (int i = 0; i < in.n; i++) {
		struct desk_info_line *l = &in.line[i];
		if (!l->text[0]) {
			continue;
		}
		cairo_push_group(cr);
		set_rgb(cr, l->ink == 2 ? server->accent : fg);
		draw_text(cr, l->text, l->light ? FONT_LIGHT : FONT_SEMILIGHT, l->size, l->x, l->y,
			l->w, l->size * 1.4, l->centre);
		cairo_pop_group_to_source(cr);
		cairo_paint_with_alpha(cr, l->ink == 1 ? 0.6 : 1.0);
	}
	if (in.cal) {
		char d[12];
		for (int day = 1; day <= in.cal_days; day++) {
			int cell = day - 1 + in.cal_lead;
			double x = in.cal_gx + (cell % 7) * in.cal_cw, y = in.cal_gy + (cell / 7) * in.cal_rh;
			snprintf(d, sizeof(d), "%d", day);
			set_rgb(cr, day == in.cal_today ? server->accent : fg);
			draw_text(cr, d, day == in.cal_today ? FONT_SEMIBOLD : FONT_SEMILIGHT, 11, x, y,
				in.cal_cw, in.cal_rh, true);
		}
	}
	zt_buffer_show(server, &server->desk_info_layer, buf, cr, w, h);
}

/* Where the quick actions are drawn (the sheet's origin ox): the entry's
 * lines, each band swung in about the panel's left edge in turn. */
static bool desk_shade_info_draw(struct zt_server *server) {
	if (server->shade_open) {
		g_info_drawn = server->desk_shade_entry;
	}
	if (g_info_drawn < 0) {
		return false;
	}
	struct zt_layer *l = &server->desk_info_layer;
	if (!l->tex) {
		return false;
	}
	double rx, ry, w, h;
	desk_info_rect(server, &rx, &ry, &w, &h);
	float ox = server->orient != 0 ? (float)shade_sheet_x0(server) : 0.0f;
	float T = g_info_t * (float)g_info_ms;
	float b0 = 0, edges[DESK_INFO_BANDS + 1];
	edges[0] = 0;
	edges[1] = (float)(INFO_TOP - 4);	/* the name and the right column's head */
	for (int i = 2; i <= DESK_INFO_BANDS; i++) {
		edges[i] = i == DESK_INFO_BANDS ? (float)h : (float)fmin(h, INFO_TOP - 4 + (i - 1) * INFO_PITCH);
	}
	for (int i = 0; i < DESK_INFO_BANDS; i++) {
		b0 = edges[i];
		float b1 = edges[i + 1];
		if (b1 <= b0) {
			continue;
		}
		/* the turnstile's schedule: a row after the one before, each on the launch's curve */
		float k = fminf(1.0f, fmaxf(0.0f, (T - TILE_ROW_MS * i) / TILE_OUT_LIFE_MS));
		float e = cubic_bezier(LAUNCH_BEZIER_X1, LAUNCH_BEZIER_Y1, LAUNCH_BEZIER_X2, LAUNCH_BEZIER_Y2, k);
		float m[16];
		mat_identity(m);
		mat_translate(m, ox + (float)rx, (float)ry + b0);
		mat_rotate_y(m, -70.0f * (1.0f - e));	/* the turnstile's hinge: the left edge */
		desk_layer_part(server, l, 0, b0, (float)w, b1, m, e);
	}
	return true;
}

/* ---- clicks --------------------------------------------------------------- */

static void desk_shade_show_entry(struct zt_server *server, int k) {
	server->desk_shade_entry = k;
	server->shade_wifi = wifi_up();
	modem_read(server);
	server->shade_airplane = server->cell_airplane;
	g_info_drawn = k;
	desk_shade_info_bake(server);
	if (!server->shade_layer.tex || server->shade_sig != shade_panel_sig(server)) {
		draw_shade(server);
	}
	shade_set_open(server, true);
	g_info_drawn = k;	/* (shade_set_open's) */
	server->desk_shade_entry = k;
	wlr_log(WLR_INFO, "desk-status: open entry %d", k);
	damage(server);
}

static bool desk_status_touch(struct zt_server *server, double gx, double gy) {
	if (!desk_on(server) || server->locked || gy < 0 || gy >= STATUS_H) {
		return false;
	}
	int sw = desk_switcher_index(server, gx, gy);
	if (sw >= 0) {
		hap(server, HAP_TAP, HG_NAV);
		wlr_log(WLR_INFO, "desk-status: switcher to %d", sw);
		desk_switch(server, sw);
		damage(server);
		return true;
	}
	for (int k = 0; k < ST_CELLS; k++) {
		if (!server->st_cell[k].on || gx < server->st_cell[k].x0 || gx >= server->st_cell[k].x1) {
			continue;
		}
		hap(server, HAP_TAP, HG_NAV);
		if (server->shade_open && server->desk_shade_entry == k) {
			shade_set_open(server, false);	/* the same icon again: away */
			damage(server);
		} else {
			desk_shade_show_entry(server, k);
		}
		return true;
	}
	return false;
}

/* status open wifi|battery|bt|clock|signal|tech|none, status close */
static bool desk_ctl_status(struct zt_server *server, const char *line) {
	char what[16];
	if (strcmp(line, "status close") == 0) {
		shade_set_open(server, false);
		wlr_log(WLR_INFO, "desk-status: panel up");
		damage(server);
		return true;
	}
	if (sscanf(line, "status open %15s", what) != 1) {
		return false;
	}
	static const char *const names[] = { "signal", "tech", "wifi", "bt", "battery", "clock" };
	for (int k = 0; k < ST_CELLS_MAX; k++) {
		if (strcmp(what, names[k]) == 0) {
			desk_shade_show_entry(server, k);
			return true;
		}
	}
	if (strcmp(what, "none") == 0) {
		server->desk_shade_entry = DESK_ENTRY_NONE;
		g_info_drawn = DESK_ENTRY_NONE;
		g_info_baked = DESK_ENTRY_NONE;
		draw_shade_tiles(server);
		shade_set_open(server, true);
		wlr_log(WLR_INFO, "desk-status: open the quick actions");
		damage(server);
		return true;
	}
	wlr_log(WLR_INFO, "desk-status: no entry '%s'", what);
	return true;
}
