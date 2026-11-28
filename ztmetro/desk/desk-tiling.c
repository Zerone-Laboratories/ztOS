/* ztMETRO Desktop Mode, B: tiling columns and virtual desktops.
 *
 * niri's scrollable columns, one strip of them per desktop: the apps open
 * left to right, each a column DESK_COL_DEFAULT of the apps' area wide,
 * and Start is the strip's last column, whatever is left beside the last
 * app (never less than CF_START_MIN), the whole area on an empty desktop.
 * The strip scrolls across so that the focused column is wholly on the
 * screen. A thin bar with three dots between columns; under the pointer it
 * grows to the split's divider's width, dragged it resizes the column on
 * its left, two clicks on it make that column the area's full width (two
 * more give it back its width).
 *
 * The desktops stand one above the other, the used ones and one empty at
 * the bottom (niri's workspaces); Meta+Up/Down slides the whole UI, Start
 * and the tiles included, one desktop up or down. Start is on every one.
 *
 * The drawing half is desk-tiling-draw.c, included where the renderer's
 * helpers (struct app_draw, the scissors) are known.
 */

static int desk_pass_ws = -1;	/* the desktop Start is being drawn for (desk_pass_begin), -1 the current */

static struct desk_ws *desk_ws_of(struct zt_server *server, int i) {
	return &server->desk_ws[i < 0 ? 0 : i >= DESK_MAX_WS ? DESK_MAX_WS - 1 : i];
}
static struct desk_ws *desk_ws_cur(struct zt_server *server) {
	return desk_ws_of(server, desk_pass_ws >= 0 ? desk_pass_ws : server->desk_cur);
}

/* A column as wide as it goes: the whole apps' area but the divider's
 * hairline at its right edge (there to be dragged or double-clicked: the
 * owner, 2026-11-28, an app opens full and is "minimised" by the dots) */
static float desk_col_full(struct zt_server *server) {
	double aw = area_w(server);
	return aw > DESK_DIV_THIN * 2 ? (float)((aw - DESK_DIV_THIN) / aw) : 1.0f;
}
/* the width a full column is "minimised" to by a double-click */
#define DESK_COL_HALF		0.5f

/* ---- a column closing up ---------------------------------------------------
 *
 * A column that goes (closed by its mark, by the switcher, or its app gone
 * by itself) is taken out of the desktop at once. Its window goes as an
 * app closing on the home key goes (the owner, 2026-11-28: "there is no
 * closing animation"): it swings back about its left edge to TURN_IN_DEG,
 * fading, over APP_OUT_MS on the reversed curve, drawn from the last
 * buffer it showed (the ghost: the client's buffer held, as its app may
 * be gone by then). Then the gap left where it was closes up over
 * DESK_SCROLL_MS on the columns' own curve while the strip scrolls to
 * what is focused after it: the two on one clock and one ease, so what is
 * right of it slides over as one motion and nothing jumps (the owner:
 * "close animation is a bit jagged": the window stayed until its app had
 * quit, then its column vanished in one frame). */
static int g_gap_ws = -1;	/* the desktop with a gap closing, -1 none */
static int g_gap_at;		/* before which column (n: before Start) */
static float g_gap_k;		/* 1 the column's whole width .. 0 closed (animated) */
static double g_gap_w0;	/* points: the column and its divider */
static double g_gap_sw0;	/* Start's width before (the gap at its left) */
static bool g_gap_final;	/* (the layout as it will be: scroll targets) */
static uint32_t g_desk_scroll_delay;	/* (desk_rescroll: after the ghost's swing) */
/* the ghost: the closed window's last buffer, swinging out */
static struct wlr_client_buffer *g_ghost_cb;
static float g_ghost_t;	/* 0 .. 1 swung out (animated) */
static double g_ghost_ox, g_ghost_oy, g_ghost_sw, g_ghost_sh, g_ghost_fit, g_ghost_dx, g_ghost_cw;

static double desk_gap_of(struct zt_server *server, struct desk_ws *ws, int c) {
	if (g_gap_ws < 0 || g_gap_final || ws != &server->desk_ws[g_gap_ws] || g_gap_at > c) {
		return 0;
	}
	return g_gap_w0 * g_gap_k;
}

static void desk_ghost_drop(void) {
	if (g_ghost_cb) {
		wlr_buffer_unlock(&g_ghost_cb->base);
		g_ghost_cb = NULL;
	}
}

static void desk_gap_end(struct zt_server *server) {
	if (g_gap_ws < 0) {
		return;
	}
	anim_stop(server, &g_gap_k);
	anim_stop(server, &g_ghost_t);
	g_gap_k = 0;
	g_gap_ws = -1;
	desk_ghost_drop();
	damage(server);
}

static double desk_fit(struct zt_server *server, struct zt_toplevel *t, double colw, double *dx);

/* the window's last buffer held for its swing out, as it is drawn in its column */
static void desk_ghost_take(struct zt_server *server, struct zt_toplevel *t, double colw) {
	desk_ghost_drop();
	struct wlr_surface *surface = t->xdg_toplevel->base->surface;
	if (!t->mapped || !surface || !surface->buffer || !surface->buffer->texture) {
		return;
	}
	g_ghost_cb = surface->buffer;
	wlr_buffer_lock(&g_ghost_cb->base);
	app_origin(t, &g_ghost_ox, &g_ghost_oy);
	g_ghost_sw = surface->current.width;
	g_ghost_sh = surface->current.height;
	g_ghost_fit = desk_fit(server, t, colw, &g_ghost_dx);
	g_ghost_cw = colw;
}

/* The motions of `v` set off on the same clock as `ref`'s: the gap's and
 * the scroll's, made a few ms apart (show_toplevel between), started a
 * frame apart, and what should stand still lurched 69 points and back */
static void desk_anim_start_as(struct zt_server *server, float *ref, float *v) {
	uint32_t start = 0;
	bool have = false;
	for (int i = 0; i < MAX_ANIMS; i++) {
		struct zt_anim *a = &server->anims[i];
		if (a->active && a->value == ref && !a->queued) {
			start = a->start;
			have = true;
		}
	}
	for (int i = 0; have && i < MAX_ANIMS; i++) {
		struct zt_anim *a = &server->anims[i];
		if (a->active && a->value == v && !a->queued) {
			a->start = start;
		}
	}
}

static void desk_gap_begin(struct zt_server *server, int wi, int at, double w0, double sw0) {
	desk_gap_end(server);
	g_gap_ws = wi;
	g_gap_at = at;
	g_gap_w0 = w0;
	g_gap_sw0 = sw0;
	g_gap_k = 1.0f;
	g_ghost_t = 0.0f;
	animate_rev(server, &g_ghost_t, 1.0f, APP_OUT_MS, 0);	/* (as the home key's close) */
	/* then the gap, as desk_rescroll: one curve, one clock */
	animate(server, &g_gap_k, 0.0f, DESK_SCROLL_MS, APP_OUT_MS, false);
}

/* a column's width, points */
static double desk_colw(struct zt_server *server, struct desk_ws *ws, int c) {
	/* (a scroll's target: the width it is going to) */
	return (g_gap_final ? anim_target(server, &ws->col_w[c]) : ws->col_w[c]) * area_w(server);
}
/* where column c starts in the strip, unscrolled, from area_x (c == n: Start) */
static double desk_col_x0(struct zt_server *server, struct desk_ws *ws, int c) {
	double x = desk_gap_of(server, ws, c);
	for (int i = 0; i < c && i < ws->n; i++) {
		x += desk_colw(server, ws, i) + DESK_DIV_THIN;
	}
	return x;
}
static double desk_ws_start_w(struct zt_server *server, struct desk_ws *ws) {
	double w = area_w(server);
	if (ws->n > 0) {
		w = area_w(server) - desk_colw(server, ws, ws->n - 1) - DESK_DIV_THIN;
		w = w < CF_START_MIN ? CF_START_MIN : w;
	}
	if (g_gap_ws >= 0 && !g_gap_final && ws == &server->desk_ws[g_gap_ws] && g_gap_at == ws->n) {
		w += (g_gap_sw0 - w) * g_gap_k;	/* (the last column closing: Start grows with the gap) */
	}
	return w;
}
/* the scroll that puts the focused column wholly on the screen: the last
 * app or Start focused, the last app and Start together (as far as they
 * fit); one further left, at the area's left edge */
static float desk_scroll_for(struct zt_server *server, struct desk_ws *ws) {
	g_gap_final = true;	/* (where it ends: the gap closed) */
	double total = desk_col_x0(server, ws, ws->n) + desk_ws_start_w(server, ws);
	double max = total - area_w(server);
	max = max < 0 ? 0 : max;
	double to;
	if (ws->focus >= ws->n) {
		to = max;
	} else {
		to = desk_col_x0(server, ws, ws->focus);
	}
	g_gap_final = false;
	return (float)(to < 0 ? 0 : to > max ? max : to);
}
static void desk_rescroll(struct zt_server *server, struct desk_ws *ws, bool at_once) {
	float to = desk_scroll_for(server, ws);
	ws->scroll_x_to = to;
	if (at_once) {
		anim_stop(server, &ws->scroll_x);
		ws->scroll_x = to;
		damage(server);
	} else if (anim_target(server, &ws->scroll_x) != to) {
		animate(server, &ws->scroll_x, to, DESK_SCROLL_MS, g_desk_scroll_delay, false);
	}
}

static bool desk_find(struct zt_server *server, struct zt_toplevel *t, int *wi, int *ci) {
	for (int w = 0; w < server->desk_n; w++) {
		struct desk_ws *ws = &server->desk_ws[w];
		for (int c = 0; c < ws->n; c++) {
			if (ws->col[c] == t) {
				*wi = w;
				*ci = c;
				return true;
			}
		}
	}
	return false;
}

/* niri's rule: exactly one empty desktop, at the bottom; an empty one
 * above it goes, unless it is the one shown */
static void desk_fix(struct zt_server *server) {
	if (server->desk_n < 1) {
		server->desk_n = 1;
	}
	bool moved = false;
	for (int w = server->desk_n - 2; w >= 0; w--) {
		if (server->desk_ws[w].n == 0 && w != server->desk_cur) {
			desk_gap_end(server);	/* (the desktops move under it) */
			for (int k = 0; k < server->desk_n; k++) {
				anim_stop(server, &server->desk_ws[k].scroll_x);
			}
			memmove(&server->desk_ws[w], &server->desk_ws[w + 1],
				(size_t)(server->desk_n - 1 - w) * sizeof(server->desk_ws[0]));
			server->desk_n--;
			memset(&server->desk_ws[server->desk_n], 0, sizeof(server->desk_ws[0]));
			if (server->desk_cur > w) {
				server->desk_cur--;
				/* (the slide carries on from where it is, one desktop up) */
				float y = server->desk_y - 1.0f;
				anim_stop(server, &server->desk_y);
				server->desk_y = y;
			}
			moved = true;
			wlr_log(WLR_INFO, "desk: desktop %d gone (empty), %d left", w, server->desk_n);
		}
	}
	/* (and two empty ones at the bottom: the lower goes, if not shown) */
	while (server->desk_n >= 2 && server->desk_ws[server->desk_n - 1].n == 0 &&
			server->desk_ws[server->desk_n - 2].n == 0 && server->desk_cur != server->desk_n - 1) {
		if (g_gap_ws == server->desk_n - 1) {
			desk_gap_end(server);
		}
		server->desk_n--;
		memset(&server->desk_ws[server->desk_n], 0, sizeof(server->desk_ws[0]));
		moved = true;
	}
	if (server->desk_ws[server->desk_n - 1].n > 0 && server->desk_n < DESK_MAX_WS) {
		memset(&server->desk_ws[server->desk_n], 0, sizeof(server->desk_ws[0]));
		server->desk_n++;
	}
	if (moved) {
		for (int k = 0; k < server->desk_n; k++) {
			desk_rescroll(server, &server->desk_ws[k], true);
		}
		if (anim_target(server, &server->desk_y) != (float)server->desk_cur) {
			server->desk_y_to = (float)server->desk_cur;
			animate(server, &server->desk_y, (float)server->desk_cur, DESK_SLIDE_MS, 0, false);
		}
	}
}

/* Start in front on this desktop: no app has the keyboard */
/* columns whose width is moving: told their new size when it stops */
static struct zt_toplevel *g_cw_conf[DESK_MAX_COLS];

static void desk_focus_start(struct zt_server *server) {
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	ws->focus = ws->n;
	/* Start in front beside a full column takes half the screen: the
	 * column goes to half as the strip scrolls (the owner, 2026-11-28),
	 * on the columns' motion; the app told its new size when it is there */
	int c = ws->n - 1;
	if (c >= 0 && anim_target(server, &ws->col_w[c]) >= desk_col_full(server) - 0.01f) {
		ws->col_w_saved[c] = anim_target(server, &ws->col_w[c]);
		animate(server, &ws->col_w[c], DESK_COL_HALF, DESK_SCROLL_MS, g_desk_scroll_delay, false);
		for (int k = 0; k < DESK_MAX_COLS; k++) {
			if (!g_cw_conf[k] || g_cw_conf[k] == ws->col[c]) {
				g_cw_conf[k] = ws->col[c];
				break;
			}
		}
		wlr_log(WLR_INFO, "desk: Start beside a full column: '%s' to half", app_name(ws->col[c]));
	}
	wlr_seat_keyboard_notify_clear_focus(server->seat);
	text_inputs_focus(server, NULL);
	osk_show(server, false);
	desk_rescroll(server, ws, false);
	if (c >= 0) {
		desk_anim_start_as(server, &ws->scroll_x, &ws->col_w[c]);	/* (one clock) */
	}
	wlr_log(WLR_INFO, "desk: focus Start on desktop %d", server->desk_cur);
	damage(server);
}

static void desk_slide_to(struct zt_server *server, int i) {
	if (server->desk_cur != i) {
		wlr_log(WLR_INFO, "desk: desktop %d -> %d (of %d)", server->desk_cur, i, server->desk_n);
	}
	server->desk_cur = i;
	desk_fix(server);
	server->desk_y_to = (float)server->desk_cur;
	if (anim_target(server, &server->desk_y) != server->desk_y_to) {
		animate(server, &server->desk_y, server->desk_y_to, DESK_SLIDE_MS, 0, false);
	}
}

static void desk_tiling_show(struct zt_server *server, struct zt_toplevel *t) {
	if (!desk_on(server)) {
		return;
	}
	/* (Start never swings away in Desktop Mode, nor the app in) */
	snap(server, &server->start_t, 0.0f);
	snap(server, &server->app_angle, 0.0f);
	if (!t || !t->awaiting) {
		snap(server, &server->app_alpha, 1.0f);
	}
	server->leaving = NULL;
	if (!t) {
		desk_focus_start(server);
		return;
	}
	int wi, ci;
	if (desk_find(server, t, &wi, &ci)) {
		struct desk_ws *ws = &server->desk_ws[wi];
		ws->focus = ci;
		if (wi != server->desk_cur) {
			desk_slide_to(server, wi);
		}
		desk_rescroll(server, ws, false);
		damage(server);
		return;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	if (ws->n >= DESK_MAX_COLS) {
		wlr_log(WLR_ERROR, "desk: desktop %d is full (%d columns): '%s' not placed",
			server->desk_cur, ws->n, app_name(t));
		return;
	}
	int at = ws->focus >= ws->n ? ws->n : ws->focus + 1;
	memmove(&ws->col[at + 1], &ws->col[at], (size_t)(ws->n - at) * sizeof(ws->col[0]));
	memmove(&ws->col_w[at + 1], &ws->col_w[at], (size_t)(ws->n - at) * sizeof(ws->col_w[0]));
	memmove(&ws->col_w_saved[at + 1], &ws->col_w_saved[at], (size_t)(ws->n - at) * sizeof(ws->col_w_saved[0]));
	ws->col[at] = t;
	ws->col_w[at] = desk_col_full(server);	/* (opens full: the owner, 2026-11-28) */
	ws->col_w_saved[at] = 0;
	ws->n++;
	ws->focus = at;
	for (int c = 0; c < DESK_MAX_COLS; c++) {
		if (server->desk_div_w[c] < DESK_DIV_THIN) {
			server->desk_div_w[c] = DESK_DIV_THIN;
		}
	}
	wlr_log(WLR_INFO, "desk: column add %s at %d on desktop %d", app_name(t), at, server->desk_cur);
	desk_fix(server);
	desk_rescroll(server, ws, false);
	desk_configure(server, t);
	damage(server);
}

/* Column ci of desktop wi out of it: the focus to the column on its left,
 * or Start if it was the first; a gap left closing up where it was */
static void desk_col_remove(struct zt_server *server, int wi, int ci) {
	struct desk_ws *ws = &server->desk_ws[wi];
	double colw = desk_colw(server, ws, ci), sw0 = desk_ws_start_w(server, ws);
	double w0 = colw + DESK_DIV_THIN + desk_gap_of(server, ws, ci) - desk_gap_of(server, ws, ci - 1);
	desk_ghost_take(server, ws->col[ci], colw);
	for (int c = 0; c < ws->n; c++) {
		if (animating(server, &ws->col_w[c])) {
			snap(server, &ws->col_w[c], anim_target(server, &ws->col_w[c]));	/* (the slots move under it) */
		}
	}
	memmove(&ws->col[ci], &ws->col[ci + 1], (size_t)(ws->n - 1 - ci) * sizeof(ws->col[0]));
	memmove(&ws->col_w[ci], &ws->col_w[ci + 1], (size_t)(ws->n - 1 - ci) * sizeof(ws->col_w[0]));
	memmove(&ws->col_w_saved[ci], &ws->col_w_saved[ci + 1], (size_t)(ws->n - 1 - ci) * sizeof(ws->col_w_saved[0]));
	ws->n--;
	if (ws->focus > ci || (ws->focus == ci && ci > 0)) {
		ws->focus--;
	} else if (ws->focus == ci) {
		ws->focus = ws->n > 0 ? 0 : ws->n;
	}
	if (ws->focus > ws->n) {
		ws->focus = ws->n;
	}
	if (server->desk_div_hover >= ws->n) {
		server->desk_div_hover = -1;
	}
	desk_gap_begin(server, wi, ci, w0, sw0);
}

static void desk_snap_drop(struct zt_toplevel *t);

static void desk_tiling_forget(struct zt_server *server, struct zt_toplevel *t) {
	int wi, ci;
	if (!desk_find(server, t, &wi, &ci)) {
		desk_snap_drop(t);	/* (its held picture let go: the window is going) */
		return;	/* (closed by its mark: out of its desktop already) */
	}
	desk_col_remove(server, wi, ci);
	desk_snap_drop(t);
	wlr_log(WLR_INFO, "desk: column gone %s from %d on desktop %d", app_name(t), ci, wi);
	g_desk_scroll_delay = APP_OUT_MS;
	desk_fix(server);
	struct desk_ws *sw = &server->desk_ws[wi < server->desk_n ? wi : server->desk_cur];
	desk_rescroll(server, sw, false);
	g_desk_scroll_delay = 0;
	desk_anim_start_as(server, &g_gap_k, &sw->scroll_x);
	damage(server);
}

/* every frame Start is drawn: the app in front is a column, Start is in place */
static void desk_sync(struct zt_server *server) {
	if (!desk_on(server)) {
		return;
	}
	int wi, ci;
	if (server->shown && server->shown->mapped && !desk_find(server, server->shown, &wi, &ci)) {
		desk_tiling_show(server, server->shown);
	}
	if (server->start_t > 0.0f && !animating(server, &server->start_t)) {
		server->start_t = 0.0f;
	}
}

/* focus to the column dx along (Meta+Left/Right); Start is the last */
static void desk_focus_set(struct zt_server *server, int f) {
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	f = f < 0 ? 0 : f > ws->n ? ws->n : f;
	if (f < ws->n) {
		wlr_log(WLR_INFO, "desk: focus column %d (%s) on desktop %d", f, app_name(ws->col[f]), server->desk_cur);
		ws->focus = f;
		show_toplevel(server, ws->col[f]);
	} else {
		show_toplevel(server, NULL);	/* (in Desktop Mode it is desk_focus_start) */
	}
}
static void desk_focus_move(struct zt_server *server, int dx) {
	if (!desk_on(server)) {
		return;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	int f = ws->focus + dx;
	if (f < 0 || f > ws->n || f == ws->focus) {
		return;
	}
	desk_focus_set(server, f);
}

static __attribute__((unused)) int desk_count(struct zt_server *server) {
	return server->desk_n;
}
static __attribute__((unused)) int desk_current(struct zt_server *server) {
	return server->desk_cur;
}
static __attribute__((unused)) float desk_slide(struct zt_server *server) {
	return server->desk_y;
}
static void desk_switch(struct zt_server *server, int index) {
	if (!desk_on(server)) {
		return;
	}
	index = index < 0 ? 0 : index >= server->desk_n ? server->desk_n - 1 : index;
	if (index == server->desk_cur) {
		return;
	}
	desk_slide_to(server, index);
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	desk_focus_set(server, ws->focus);
}
static __attribute__((unused)) void desk_ws_move(struct zt_server *server, int dy) {
	desk_switch(server, server->desk_cur + dy);
}

/* Start is one, not one per desktop: while the desktops slide it travels
 * with the switch, from its slot on the desktop left to its slot on the one
 * arrived at (the whole width on an empty one), the apps sliding past it */
static int desk_slide_from(struct zt_server *server, float *t) {
	int cur = server->desk_cur;
	float d = server->desk_y - (float)cur;
	*t = 1.0f;
	if (fabsf(d) < 0.001f) {
		return cur;
	}
	int from = d < 0 ? (int)floorf(server->desk_y) : (int)ceilf(server->desk_y);
	from = from < 0 ? 0 : from >= server->desk_n ? server->desk_n - 1 : from;
	if (from == cur) {
		return cur;
	}
	float a = fabsf(d) / (float)abs(from - cur);
	*t = 1.0f - (a > 1.0f ? 1.0f : a);
	return from;
}
static double desk_start_x_of(struct zt_server *server, struct desk_ws *ws) {
	return area_x(server) + desk_col_x0(server, ws, ws->n) - ws->scroll_x;
}
static double desk_start_x(struct zt_server *server) {
	if (desk_pass_ws >= 0 && desk_pass_ws != server->desk_cur) {
		return desk_start_x_of(server, desk_ws_cur(server));
	}
	float t;
	struct desk_ws *to = &server->desk_ws[server->desk_cur];
	struct desk_ws *from = &server->desk_ws[desk_slide_from(server, &t)];
	double a = desk_start_x_of(server, from), b = desk_start_x_of(server, to);
	return a + (b - a) * t;
}
static double desk_start_w(struct zt_server *server) {
	if (desk_pass_ws >= 0 && desk_pass_ws != server->desk_cur) {
		return desk_ws_start_w(server, desk_ws_cur(server));
	}
	float t;
	struct desk_ws *to = &server->desk_ws[server->desk_cur];
	struct desk_ws *from = &server->desk_ws[desk_slide_from(server, &t)];
	double a = desk_ws_start_w(server, from), b = desk_ws_start_w(server, to);
	return a + (b - a) * t;
}

/* how much smaller a column's app is drawn, and how far right, as app_draw_fit for its column */
static double desk_fit(struct zt_server *server, struct zt_toplevel *t, double colw, double *dx) {
	struct wlr_box *g = &t->xdg_toplevel->base->geometry;
	/* (wider than its column, as when its column narrows before it has
	 * redrawn: shown at its size and cut at the column, never shrunk) */
	double fit = 1.0;
	*dx = 0;
	if ((t->rot_pending || t->conf_orient != server->orient || g->width > colw + 1) &&
			g->width > 0 && g->height > 0) {
		double f = fmin(colw / g->width, (double)area_h(server) / g->height);
		fit = f < fit ? f : fit;
		*dx = (colw - g->width * fit) / 2;
	}
	return fit;
}

/* the column under (x, y) of the current desktop, -1 none */
static int desk_col_at(struct zt_server *server, double x, double y) {
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	if (y < area_y(server) || y >= area_y(server) + area_h(server)) {
		return -1;
	}
	for (int c = 0; c < ws->n; c++) {
		double x0 = area_x(server) + desk_col_x0(server, ws, c) - ws->scroll_x;
		if (x >= x0 && x < x0 + desk_colw(server, ws, c)) {
			return c;
		}
	}
	return -1;
}
/* the divider within reach of x: the column on its left, -1 none */
static int desk_div_at(struct zt_server *server, double x, double y) {
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	if (y < area_y(server) || y >= area_y(server) + area_h(server)) {
		return -1;
	}
	for (int c = 0; c < ws->n; c++) {
		double mid = area_x(server) + desk_col_x0(server, ws, c) + desk_colw(server, ws, c) +
			DESK_DIV_THIN / 2 - ws->scroll_x;
		if (fabs(x - mid) <= DESK_DIV_THIN / 2 + DESK_DIV_HIT) {
			return c;
		}
	}
	return -1;
}

static struct wlr_surface *desk_surface_at(struct zt_server *server, double x, double y,
		double *sx, double *sy, struct zt_toplevel **out) {
	if (out) {
		*out = NULL;
	}
	int c = desk_col_at(server, x, y);
	if (c < 0) {
		return NULL;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	struct zt_toplevel *t = ws->col[c];
	if (!t->mapped || t->awaiting) {
		return NULL;
	}
	double colw = desk_colw(server, ws, c), dx, ox, oy;
	double fit = desk_fit(server, t, colw, &dx);
	app_origin(t, &ox, &oy);
	double x0 = area_x(server) + desk_col_x0(server, ws, c) - ws->scroll_x + dx;
	if (out) {
		*out = t;
	}
	return wlr_xdg_surface_surface_at(t->xdg_toplevel->base,
		(x - x0) / fit - ox, (y - area_y(server)) / fit + STATUS_H - oy, sx, sy);
}

static bool desk_configure(struct zt_server *server, struct zt_toplevel *t) {
	if (!desk_on(server) || !t->xdg_toplevel->base->initialized) {
		return desk_on(server);
	}
	int wi, ci;
	double colw = desk_find(server, t, &wi, &ci) ?
		desk_colw(server, &server->desk_ws[wi], ci) : desk_col_full(server) * area_w(server);	/* (not placed yet: a new column, full) */
	double zoom = app_zoom(server, t);
	app_zoom_tell(server, t, zoom);	/* (Desktop Mode: drawn smaller, with more room) */
	int w = (int)lround(colw / zoom);
	double room = (t == server->shown ? app_height(server) : area_h(server)) / zoom;
	int h = (int)room;	/* (never taller than the area: a narrower column is not a taller app) */
	if (h != t->sent_h || w != t->sent_w) {
		t->sent_h = h;
		t->sent_w = w;
		uint32_t serial = wlr_xdg_toplevel_set_size(t->xdg_toplevel, w, h);
		if (server->orient != t->conf_orient) {
			t->size_serial = serial;
			t->rot_pending = true;
			t->rot_sent_ms = now_ms();
		}
		t->conf_orient = server->orient;
	}
	return true;
}

/* The close mark (owner's item 8): at the top-right of the app's column under
 * the pointer, faded in on hover; under the pointer itself white on a red
 * square (the classic close highlight); a
 * click on it closes the app as the switcher's throw does (card_close).
 * The pointer's alone: a finger keeps its own ways. */
#define DESK_CLOSE_SZ		28.0f	/* its square, points */
#define DESK_CLOSE_DIM		0.55f	/* over the column */
#define DESK_CLOSE_MS		DESK_DIV_MS
static float g_desk_close_a[DESK_MAX_COLS];	/* each column's mark (animated 0..1) */
static int g_desk_close_col = -1;	/* the column the pointer is over, -1 */
static bool g_desk_close_on;		/* on the mark itself */

static bool desk_close_hit(struct zt_server *server, int c, double x, double y) {
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	if (c < 0 || c >= ws->n) {
		return false;
	}
	double x1 = area_x(server) + desk_col_x0(server, ws, c) + desk_colw(server, ws, c) - ws->scroll_x;
	return x >= x1 - DESK_CLOSE_SZ && x < x1 && y >= area_y(server) && y < area_y(server) + DESK_CLOSE_SZ;
}

static void desk_close_hover(struct zt_server *server, double vx, double vy) {
	int c = desk_on(server) && fabsf(server->desk_y - (float)server->desk_cur) < 0.02f ?
		desk_col_at(server, vx, vy) : -1;
	bool on = desk_close_hit(server, c, vx, vy);
	if (c == g_desk_close_col && on == g_desk_close_on) {
		return;
	}
	if (g_desk_close_col >= 0 && g_desk_close_col != c && g_desk_close_col < DESK_MAX_COLS) {
		animate(server, &g_desk_close_a[g_desk_close_col], 0.0f, DESK_CLOSE_MS, 0, false);
	}
	if (c >= 0 && c < DESK_MAX_COLS) {
		animate(server, &g_desk_close_a[c], on ? 1.0f : DESK_CLOSE_DIM, DESK_CLOSE_MS, 0, false);
	}
	g_desk_close_col = c;
	g_desk_close_on = on;
	damage(server);
}

/* A pointer press (view x, y) on a close mark: its app closed. */
/* Column cc closed: out of the desktop at once, its window fading in the
 * gap closing up where it was, its app ended when the gap has closed
 * (desk_gap_end); what is focused after it in front now */
static void desk_close_col(struct zt_server *server, int wi, int cc) {
	struct desk_ws *ws = &server->desk_ws[wi];
	struct zt_toplevel *t = ws->col[cc];
	if (!t) {
		return;
	}
	g_desk_scroll_delay = APP_OUT_MS;	/* (the columns move after its swing) */
	desk_col_remove(server, wi, cc);
	if (server->shown == t) {
		/* (the column on its left in front, or Start) */
		show_toplevel(server, ws->focus < ws->n ? ws->col[ws->focus] : NULL);
	}
	desk_fix(server);
	struct desk_ws *sw = &server->desk_ws[wi < server->desk_n ? wi : server->desk_cur];
	desk_rescroll(server, sw, false);
	g_desk_scroll_delay = 0;
	desk_anim_start_as(server, &g_gap_k, &sw->scroll_x);
	for (int c = 0; c < sw->n; c++) {
		desk_anim_start_as(server, &g_gap_k, &sw->col_w[c]);
	}
	card_close(server, t);	/* (ended now: its swing is drawn from its last buffer) */
	damage(server);
}

static bool desk_close_click(struct zt_server *server, double x, double y) {
	if (!desk_on(server) || fabsf(server->desk_y - (float)server->desk_cur) > 0.02f) {
		return false;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	int cc = desk_col_at(server, x, y);
	if (cc < 0 || !desk_close_hit(server, cc, x, y) || !ws->col[cc]) {
		return false;
	}
	wlr_log(WLR_INFO, "desk: close mark '%s'", app_name(ws->col[cc]));
	hap(server, HAP_TAP, HG_NAV);
	desk_close_col(server, server->desk_cur, cc);
	g_desk_close_col = -1;	/* (the next motion finds what is under it now) */
	g_desk_close_on = false;
	for (int i = 0; i < DESK_MAX_COLS; i++) {
		g_desk_close_a[i] = 0.0f;
	}
	damage(server);
	return true;
}

static __attribute__((unused)) void desk_tiling_hover(struct zt_server *server, double vx, double vy) {
	if (!desk_on(server)) {
		return;
	}
	desk_close_hover(server, vx, vy);
	int c = desk_div_at(server, vx, vy);
	/* (one being dragged stays wide) */
	for (int i = 0; i < MAX_TOUCH; i++) {
		if (server->touches[i].used && server->touches[i].role == ROLE_DESK_DIV) {
			c = server->touches[i].index;
		}
	}
	if (c == server->desk_div_hover) {
		return;
	}
	if (server->desk_div_hover >= 0 && server->desk_div_hover < DESK_MAX_COLS) {
		animate(server, &server->desk_div_w[server->desk_div_hover], DESK_DIV_THIN, DESK_DIV_MS, 0, false);
	}
	if (c >= 0) {
		animate(server, &server->desk_div_w[c], DESK_DIV_W, DESK_DIV_MS, 0, false);
	}
	server->desk_div_hover = c;
	damage(server);
}

static bool desk_touch_begin(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) {
	if (!desk_on(server)) {
		return false;
	}
	if (fabsf(server->desk_y - (float)server->desk_cur) > 0.02f) {
		p->role = ROLE_NONE;	/* (sliding between desktops) */
		return true;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	int c = desk_div_at(server, x, y);
	if (c >= 0) {
		p->role = ROLE_DESK_DIV;
		p->index = c;
		anim_stop(server, &ws->col_w[c]);	/* (the finger has it now) */
		p->scroll0 = ws->col_w[c];
		animate(server, &server->desk_div_w[c], DESK_DIV_W, DESK_DIV_MS, 0, false);
		return true;
	}
	c = desk_col_at(server, x, y);
	if (c < 0) {
		/* Start: in front, and the touch is Start's */
		if (server->shown || ws->focus != ws->n) {
			desk_focus_set(server, ws->n);
		}
		return false;
	}
	if (ws->col[c] != server->shown) {
		desk_focus_set(server, c);
	}
	double sx, sy;
	struct zt_toplevel *t;
	struct wlr_surface *surface = desk_surface_at(server, x, y, &sx, &sy, &t);
	if (!surface) {
		p->role = ROLE_NONE;
		return true;
	}
	double dx;
	p->role = ROLE_CLIENT;
	p->ox = sx;
	p->oy = sy;
	p->fit = desk_fit(server, t, desk_colw(server, ws, c), &dx);
	wlr_seat_touch_notify_down(server->seat, surface, time, p->id, sx, sy);
	wlr_seat_touch_notify_frame(server->seat);
	server->client_tap_ms = now_ms();
	server->client_tap_y = y - area_y(server);
	return true;
}

static uint32_t desk_conf_ms;	/* the last configure while a divider is dragged */

static bool desk_touch_update(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) {
	if (p->role != ROLE_DESK_DIV) {
		return false;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	int c = p->index;
	if (!desk_on(server) || c < 0 || c >= ws->n) {
		p->role = ROLE_NONE;
		return true;
	}
	if (!p->moved) {
		return true;
	}
	float w = (float)(p->scroll0 + (x - p->x0) / area_w(server));
	float full = desk_col_full(server);
	w = w < DESK_COL_MIN ? DESK_COL_MIN : w > full ? full : w;
	ws->col_w[c] = w;
	ws->col_w_saved[c] = 0;
	/* (the strip holds still under the finger; only kept inside its ends) */
	float max = (float)(desk_col_x0(server, ws, ws->n) + desk_ws_start_w(server, ws) - area_w(server));
	max = max < 0 ? 0 : max;
	if (ws->scroll_x > max) {
		anim_stop(server, &ws->scroll_x);
		ws->scroll_x = max;
	}
	uint32_t now = now_ms();
	if (now - desk_conf_ms >= 50) {
		desk_conf_ms = now;
		desk_configure(server, ws->col[c]);
	}
	damage(server);
	return true;
}

static bool desk_touch_end(struct zt_server *server, struct touch_point *p, uint32_t time) {
	if (p->role != ROLE_DESK_DIV) {
		return false;
	}
	struct desk_ws *ws = &server->desk_ws[server->desk_cur];
	int c = p->index;
	if (!desk_on(server) || c < 0 || c >= ws->n) {
		return true;
	}
	uint32_t now = now_ms();
	if (p->moved) {
		wlr_log(WLR_INFO, "desk: divider %d at %.2f", c, ws->col_w[c]);
		server->desk_div_click_col = -1;
	} else if (server->desk_div_click_col == c && now - server->desk_div_click_ms <= DESK_DCLICK_MS) {
		/* full and "minimised" (to the width it had before it was made
		 * full, or half): the owner, 2026-11-28 */
		float full = desk_col_full(server);
		if (ws->col_w[c] >= full - 0.01f) {
			float to = ws->col_w_saved[c] > 0 && ws->col_w_saved[c] < full - 0.01f ? ws->col_w_saved[c] : DESK_COL_HALF;
			ws->col_w_saved[c] = 0;
			ws->col_w[c] = to;
			wlr_log(WLR_INFO, "desk: divider %d double-click minimise (%.2f)", c, ws->col_w[c]);
		} else {
			ws->col_w_saved[c] = ws->col_w[c];
			ws->col_w[c] = full;
			wlr_log(WLR_INFO, "desk: divider %d double-click full", c);
		}
		server->desk_div_click_col = -1;
		if (ws->focus != c) {
			desk_focus_set(server, c);
		}
	} else {
		server->desk_div_click_col = c;
		server->desk_div_click_ms = now;
	}
	desk_rescroll(server, ws, false);
	desk_configure(server, ws->col[c]);
	p->role = ROLE_NONE;
	/* thin again unless the pointer is still over it */
	if (server->desk_div_hover != c) {
		animate(server, &server->desk_div_w[c], DESK_DIV_THIN, DESK_DIV_MS, 0, false);
	}
	damage(server);
	return true;
}

/* the control pipe: "desk switch N", "desk move DY", "desk focus DX", "desk hover VX VY", "desk state" */
static bool desk_ctl_tiling(struct zt_server *server, const char *line) {
	int n;
	if (!strcmp(line, "desk close")) {
		/* the focused column, as its close mark does */
		struct desk_ws *ws = &server->desk_ws[server->desk_cur];
		if (desk_on(server) && ws->focus < ws->n) {
			wlr_log(WLR_INFO, "desk: close '%s' (ctl)", app_name(ws->col[ws->focus]));
			desk_close_col(server, server->desk_cur, ws->focus);
		}
		return true;
	}
	if (sscanf(line, "desk switch %d", &n) == 1) {
		desk_switch(server, n);
		return true;
	}
	if (sscanf(line, "desk move %d", &n) == 1) {
		desk_ws_move(server, n);
		return true;
	}
	double hx, hy;
	if (sscanf(line, "desk hover %lf %lf", &hx, &hy) == 2) {
		desk_tiling_hover(server, hx, hy);	/* view points */
		return true;
	}
	if (sscanf(line, "desk focus %d", &n) == 1) {
		desk_focus_move(server, n);
		return true;
	}
	if (!strcmp(line, "desk state")) {
		struct desk_ws *ws = &server->desk_ws[server->desk_cur];
		char cols[512] = "";
		size_t len = 0;
		for (int c = 0; c < ws->n && len < sizeof(cols) - 80; c++) {
			len += (size_t)snprintf(cols + len, sizeof(cols) - len, "%s%s:%.2f", c ? "," : "",
				app_name(ws->col[c]), ws->col_w[c]);
		}
		wlr_log(WLR_INFO, "desk: on=%d cur=%d n=%d focus=%d cols=%s start_x=%.0f start_w=%.0f "
			"div_hover=%d entry=%d scroll_x=%.0f desk_y=%.2f",
			desk_on(server), server->desk_cur, server->desk_n, ws->focus, cols,
			desk_start_x(server), desk_start_w(server), server->desk_div_hover,
			server->desk_shade_entry, ws->scroll_x, server->desk_y);
		return true;
	}
	return false;
}
