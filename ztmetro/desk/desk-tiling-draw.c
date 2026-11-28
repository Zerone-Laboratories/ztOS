/* ztMETRO Desktop Mode, B: drawing the columns, the dividers and Start per
 * desktop. Included just before render_frame, where struct app_draw and the
 * scissors are known (desk-tiling.c is included earlier, with the other
 * desk files). */

static struct zt_layer desk_dot_layer;	/* the divider's three dots, apart from its bar (they stay round) */

static struct zt_layer desk_close_layer[2];	/* the close mark (ChromeClose): the theme's ink, white */
static int desk_close_theme = -1;

static void desk_close_draw(struct zt_server *server, float x, float y, float alpha, bool on) {
	if (alpha <= 0.01f) {
		return;
	}
	int theme = shell_light(server) ? 1 : 0;
	if (!desk_close_layer[0].tex || desk_close_theme != theme) {
		for (int k = 0; k < 2; k++) {
			cairo_t *cr;
			struct zt_buffer *buffer = zt_buffer_create(server, DESK_CLOSE_SZ, DESK_CLOSE_SZ, &cr);
			cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
			cairo_paint(cr);
			cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
			set_rgb(cr, k ? 0xffffff : shell_fg_color(server));
			draw_text(cr, u8"\ue8bb", DESK_GLYPH_FONT, 12, 0, 0, DESK_CLOSE_SZ, DESK_CLOSE_SZ, true);	/* ChromeClose */
			zt_buffer_show(server, &desk_close_layer[k], buffer, cr, DESK_CLOSE_SZ, DESK_CLOSE_SZ);
		}
		desk_close_theme = theme;
	}
	float m[16];
	if (on) {
		/* the red square behind it, flat (#e81123) */
		float tint[3] = { server->tint[0], server->tint[1], server->tint[2] };
		server->tint[0] = tint[0] * 0xe8 / 255.0f;
		server->tint[1] = tint[1] * 0x11 / 255.0f;
		server->tint[2] = tint[2] * 0x23 / 255.0f;
		mat_identity(m);
		mat_translate(m, x, y);
		mat_scale(m, DESK_CLOSE_SZ, DESK_CLOSE_SZ);
		quad(server, GL_TEXTURE_2D, server->white_tex, m, alpha, false, false, 1.0f, 1.0f);
		memcpy(server->tint, tint, sizeof(tint));
	}
	struct zt_layer *l = &desk_close_layer[on ? 1 : 0];
	mat_identity(m);
	mat_translate(m, x, y);
	mat_scale(m, (float)l->w, (float)l->h);
	quad(server, GL_TEXTURE_2D, l->tex, m, alpha, true, false, (float)l->pw / l->tw, (float)l->ph / l->th);
}

static void desk_frame_shift(struct zt_server *server, float view_dy) {
	if (view_dy == 0.0f) {
		return;
	}
	float *m = server->frame;
	m[12] += m[4] * view_dy;
	m[13] += m[5] * view_dy;
	server->frame_ident = false;
}

/* The bar (DESK_DIV_W wide, the view's height) and its dots, as the split's
 * divider (cf_divider_bake), in the theme's colours */
static void desk_div_bake(struct zt_server *server) {
	int theme = shell_light(server) ? 1 : 0;
	if (server->desk_div_layer.tex && desk_dot_layer.tex && server->desk_div_theme == theme) {
		return;
	}
	double w = DESK_DIV_W, h = server->width;
	cairo_t *cr;
	struct zt_buffer *buffer = zt_buffer_create(server, w, h, &cr);
	if (theme) {
		cairo_set_source_rgb(cr, 0.36, 0.36, 0.36);
		cairo_paint(cr);
	} else {
		cairo_set_source_rgb(cr, 0, 0, 0);
		cairo_paint(cr);
		cairo_set_source_rgb(cr, 0.24, 0.24, 0.24);
		cairo_rectangle(cr, 0, 0, 1, h);
		cairo_rectangle(cr, w - 1, 0, 1, h);
		cairo_fill(cr);
	}
	zt_buffer_show(server, &server->desk_div_layer, buffer, cr, w, h);
	double dw = DESK_DIV_W, dh = 20;
	buffer = zt_buffer_create(server, dw, dh, &cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_set_source_rgb(cr, theme ? 1.0 : 0.85, theme ? 1.0 : 0.85, theme ? 1.0 : 0.85);
	for (int k = -1; k <= 1; k++) {
		cairo_arc(cr, dw / 2, dh / 2 + k * 7.0, 1.6, 0, 2 * M_PI);
		cairo_fill(cr);
	}
	zt_buffer_show(server, &desk_dot_layer, buffer, cr, dw, dh);
	server->desk_div_theme = theme;
}

static void desk_div_draw(struct zt_server *server, float mid, float y, float w) {
	struct zt_layer *bar = &server->desk_div_layer, *dots = &desk_dot_layer;
	if (!bar->tex || !dots->tex) {
		return;
	}
	float h = (float)area_h(server), m[16];
	mat_identity(m);
	mat_translate(m, mid - w / 2, y);
	mat_scale(m, w, h);
	quad(server, GL_TEXTURE_2D, bar->tex, m, 1.0f, true, false,
		(float)bar->pw / bar->tw, (float)bar->ph / bar->th);
	/* the dots: none on the thin bar (a hairline, no chrome), coming in
	 * as it grows under the pointer, their full size on the wide one */
	float k = w / DESK_DIV_W;
	k = k < 0.6f ? 0.6f : k > 1.0f ? 1.0f : k;
	float show = (w - DESK_DIV_THIN) / (DESK_DIV_W - DESK_DIV_THIN);
	show = show < 0.0f ? 0.0f : show > 1.0f ? 1.0f : show;
	if (show < 0.02f) {
		return;
	}
	mat_identity(m);
	mat_translate(m, mid - dots->w * k / 2, y + h / 2 - dots->h * k / 2);
	mat_scale(m, dots->w * k, dots->h * k);
	quad(server, GL_TEXTURE_2D, dots->tex, m, show, true, false,
		(float)dots->pw / dots->tw, (float)dots->ph / dots->th);
}

/* the desktops Start is drawn for this frame: the one shown, and mid-slide
 * the one it comes from or goes to as well */
static int desk_pass_first(struct zt_server *server) {
	if (!desk_on(server)) {
		return 0;
	}
	desk_sync(server);
	return server->desk_cur;	/* (Start once: it travels with the switch, see desk_start_x) */
}
static int desk_pass_last(struct zt_server *server) {
	if (!desk_on(server)) {
		return 0;
	}
	return server->desk_cur;	/* (Start once: it travels with the switch, see desk_start_x) */
}
static struct scissor_state desk_pass_ss;
static float desk_pass_dy;
static void desk_pass_begin(struct zt_server *server, int dk) {
	if (!desk_on(server)) {
		return;
	}
	desk_pass_ws = dk;
	desk_pass_dy = 0.0f;	/* (Start stays with the view while the desktops slide) */
	desk_frame_shift(server, desk_pass_dy);
	/* Start's column only: the apps' columns are drawn over the rest */
	scissor_save(&desk_pass_ss);
	float x0 = (float)desk_start_x(server);
	float y0 = (float)area_y(server) + desk_pass_dy, y1 = y0 + (float)area_h(server);
	/* (on to the view's right edge: under the strip of apps, which frosts
	 * what passes under it, as the bars do over Start; the frame's own
	 * scissor keeps it out of an opaque strip) */
	scissor_view_box(server, x0 < area_x(server) ? (float)area_x(server) : x0,
		(float)view_w(server), y0 < area_y(server) ? (float)area_y(server) : y0,
		y1 > area_y(server) + area_h(server) ? (float)(area_y(server) + area_h(server)) : y1, &desk_pass_ss);
}
static void desk_pass_end(struct zt_server *server, int dk) {
	if (desk_pass_ws < 0) {
		return;
	}
	scissor_restore(&desk_pass_ss);
	desk_frame_shift(server, -desk_pass_dy);
	desk_pass_ws = -1;
}

/* ---- a column's last picture --------------------------------------------
 *
 * Each column's window as it was last shown: the client buffers of its
 * surfaces (the window and its subsurfaces), held. An app out of sight
 * (scrolled off, on another desktop, under Alt+Tab) gets no frame
 * callbacks, and Firefox, given them again, showed black until it had
 * painted (the owner, 2026-11-28: "when switching to firefox from recents,
 * it opens firefox in a black screen before it loads the ui"). Back in
 * sight after DESK_SNAP_AWAY_MS, it is shown from this picture until its
 * surfaces have changed twice (it has painted again) or LAUNCH_HOLD_MS
 * has gone by, as the launch flip holds its picture (lf_ready). */
#define DESK_SNAP_N		8
#define DESK_SNAP_SLOTS		16
#define DESK_SNAP_AWAY_MS	250
struct desk_snap_e {
	struct wlr_client_buffer *cb;
	int sx, sy, w, h;
	float u0, v0, u, v;
};
struct desk_snap {
	struct zt_toplevel *t;
	int n;
	struct desk_snap_e e[DESK_SNAP_N];
	uint32_t seen_frame, away_ms, hold_ms;
	bool hold;
	int changes;
	struct wlr_client_buffer *last[DESK_SNAP_N];	/* (while held: what it shows now) */
	int last_n;
};
static struct desk_snap g_snap[DESK_SNAP_SLOTS];
static uint32_t g_snap_frame;

static struct desk_snap *desk_snap_of(struct zt_toplevel *t, bool make) {
	struct desk_snap *free_s = NULL;
	for (int i = 0; i < DESK_SNAP_SLOTS; i++) {
		if (g_snap[i].t == t) {
			return &g_snap[i];
		}
		if (!g_snap[i].t && !free_s) {
			free_s = &g_snap[i];
		}
	}
	if (make && free_s) {
		memset(free_s, 0, sizeof(*free_s));
		free_s->t = t;
		free_s->seen_frame = g_snap_frame;
	}
	return make ? free_s : NULL;
}

static void desk_snap_release(struct desk_snap *sn) {
	for (int i = 0; i < sn->n; i++) {
		if (sn->e[i].cb) {
			wlr_buffer_unlock(&sn->e[i].cb->base);
		}
	}
	sn->n = 0;
}

/* (the window gone: its picture let go) */
static void desk_snap_drop(struct zt_toplevel *t) {
	struct desk_snap *sn = desk_snap_of(t, false);
	if (sn) {
		desk_snap_release(sn);
		sn->t = NULL;
	}
}

struct desk_snap_walk {
	struct desk_snap_e e[DESK_SNAP_N];
	int n;
};

static void desk_snap_walk(struct wlr_surface *surface, int sx, int sy, void *data) {
	struct desk_snap_walk *w = data;
	if (w->n >= DESK_SNAP_N || !surface->buffer || !surface->buffer->texture) {
		return;
	}
	struct desk_snap_e *e = &w->e[w->n++];
	struct wlr_fbox src;
	wlr_surface_get_buffer_source_box(surface, &src);
	e->cb = surface->buffer;
	e->sx = sx;
	e->sy = sy;
	e->w = surface->current.width;
	e->h = surface->current.height;
	e->u0 = e->v0 = 0.0f;
	e->u = e->v = 1.0f;
	if (surface->current.buffer_width > 0 && surface->current.buffer_height > 0) {
		e->u0 = (float)(src.x / surface->current.buffer_width);
		e->v0 = (float)(src.y / surface->current.buffer_height);
		e->u = (float)(src.width / surface->current.buffer_width);
		e->v = (float)(src.height / surface->current.buffer_height);
	}
}

/* what it shows now, held (the new locked before the old let go) */
static void desk_snap_take(struct desk_snap *sn, struct zt_toplevel *t) {
	struct desk_snap_walk w = { .n = 0 };
	wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, desk_snap_walk, &w);
	bool same = w.n == sn->n;
	for (int i = 0; same && i < w.n; i++) {
		same = w.e[i].cb == sn->e[i].cb && w.e[i].sx == sn->e[i].sx && w.e[i].sy == sn->e[i].sy &&
			w.e[i].w == sn->e[i].w && w.e[i].h == sn->e[i].h;
	}
	if (same) {
		return;
	}
	for (int i = 0; i < w.n; i++) {
		wlr_buffer_lock(&w.e[i].cb->base);
	}
	desk_snap_release(sn);
	memcpy(sn->e, w.e, sizeof(w.e));
	sn->n = w.n;
}

/* its picture, drawn as draw_app_surface draws the live surfaces */
static void desk_snap_draw(struct zt_server *server, const struct desk_snap *sn, const struct app_draw *d,
		const float *pre) {
	for (int i = 0; i < sn->n; i++) {
		const struct desk_snap_e *e = &sn->e[i];
		if (!e->cb || !e->cb->texture || !wlr_texture_is_gles2(e->cb->texture)) {
			continue;
		}
		struct wlr_gles2_texture_attribs attribs;
		wlr_gles2_texture_get_attribs(e->cb->texture, &attribs);
		float m[16];
		if (pre) {
			memcpy(m, pre, sizeof(m));
		} else {
			mat_identity(m);
		}
		mat_translate(m, d->x, d->y);
		mat_scale(m, (float)d->fit * d->scale, (float)d->fit * d->scale);
		mat_translate(m, (float)(d->ox + e->sx), (float)(d->oy - STATUS_H + e->sy));
		mat_scale(m, (float)e->w, (float)e->h);
		server->uv_off[0] = e->u0;
		server->uv_off[1] = e->v0;
		bool aa = server->quad_aa;
		server->quad_aa = aa && e->sx == 0 && e->sy == 0;
		quad(server, attribs.target, attribs.tex, m, d->alpha, false, !attribs.has_alpha, e->u, e->v);
		server->quad_aa = aa;
		server->uv_off[0] = server->uv_off[1] = 0;
	}
}

/* Drawn (in sight) this frame: from its picture while it is held, else
 * live, its picture taken again */
static void desk_snap_show(struct zt_server *server, struct zt_toplevel *t, struct app_draw *d) {
	struct desk_snap *sn = desk_snap_of(t, true);
	uint32_t now = now_ms();
	if (sn && sn->away_ms && now - sn->away_ms >= DESK_SNAP_AWAY_MS && sn->n > 0) {
		sn->hold = true;
		sn->hold_ms = now;
		sn->changes = 0;
		sn->last_n = -1;
		wlr_log(WLR_INFO, "desk: '%s' back in sight after %u ms: its last picture until it paints",
			app_name(t), now - sn->away_ms);
	}
	if (sn) {
		sn->away_ms = 0;
		sn->seen_frame = g_snap_frame;
	}
	if (sn && sn->hold) {
		/* has it painted? its surfaces' buffers changed, twice */
		struct desk_snap_walk w = { .n = 0 };
		wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, desk_snap_walk, &w);
		bool changed = sn->last_n >= 0 && w.n != sn->last_n;
		for (int i = 0; !changed && sn->last_n >= 0 && i < w.n; i++) {
			changed = w.e[i].cb != sn->last[i];
		}
		if (changed) {
			sn->changes++;
		}
		sn->last_n = w.n;
		for (int i = 0; i < w.n; i++) {
			sn->last[i] = w.e[i].cb;
		}
		if (sn->changes >= 2 || now - sn->hold_ms >= LAUNCH_HOLD_MS) {
			sn->hold = false;
			wlr_log(WLR_INFO, "desk: '%s' painted again (%d changes, %u ms): live", app_name(t),
				sn->changes, now - sn->hold_ms);
		}
	}
	if (sn && sn->hold) {
		desk_snap_draw(server, sn, d, NULL);
		wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, frame_done_surface, d);	/* (so that it paints) */
		damage(server);
		return;
	}
	wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, draw_app_surface, d);
	if (sn) {
		desk_snap_take(sn, t);
	}
}

/* the frame's end: what was not in sight is away from now */
static void desk_snap_frame_end(void) {
	uint32_t now = now_ms();
	for (int i = 0; i < DESK_SNAP_SLOTS; i++) {
		struct desk_snap *sn = &g_snap[i];
		if (sn->t && sn->seen_frame != g_snap_frame && !sn->away_ms) {
			sn->away_ms = now ? now : 1;
		}
	}
	g_snap_frame++;
}

static bool desk_columns_draw(struct zt_server *server) {
	if (!desk_on(server)) {
		return false;
	}
	desk_div_bake(server);
	if (g_gap_ws >= 0 && !animating(server, &g_gap_k) && !animating(server, &g_ghost_t)) {
		desk_gap_end(server);	/* (closed up: the ghost's buffer let go) */
	}
	for (int k = 0; k < DESK_MAX_COLS; k++) {
		int cwi, cci;
		struct zt_toplevel *ct = g_cw_conf[k];
		if (!ct) {
			continue;
		}
		if (!desk_find(server, ct, &cwi, &cci)) {
			g_cw_conf[k] = NULL;
		} else if (!animating(server, &server->desk_ws[cwi].col_w[cci])) {
			g_cw_conf[k] = NULL;
			desk_configure(server, ct);	/* (its column at its new width) */
		}
	}
	if (server->ftrace) {
		struct desk_ws *cw = &server->desk_ws[server->desk_cur];
		fprintf(server->ftrace, "desk %.2f %.2f %.4f\n", desk_start_x(server), cw->scroll_x,
			g_gap_ws >= 0 ? g_gap_k : -1.0f);
	}
	/* the apps of both desktops while they slide */
	int lo = (int)floorf(server->desk_y + 0.001f), hi = (int)ceilf(server->desk_y - 0.001f);
	lo = lo < 0 ? 0 : lo >= server->desk_n ? server->desk_n - 1 : lo;
	hi = hi < 0 ? 0 : hi >= server->desk_n ? server->desk_n - 1 : hi;
	struct scissor_state base;
	scissor_save(&base);
	float ay = (float)area_y(server), ah = (float)area_h(server);
	for (int wi = lo; wi <= hi; wi++) {
		struct desk_ws *ws = &server->desk_ws[wi];
		float dy = (float)((wi - server->desk_y) * ah);
		for (int c = 0; c < ws->n; c++) {
			struct zt_toplevel *t = ws->col[c];
			float w = (float)desk_colw(server, ws, c);
			float x = (float)(area_x(server) + desk_col_x0(server, ws, c) - ws->scroll_x);
			if (x >= view_w(server) || x + w + DESK_DIV_W <= 0) {
				continue;
			}
			if (server->lf_on && t == server->shown) {
				/* (opening: the launch flip draws it, landing on this
				 * column: lf_draw, desk_lf_box) */
				struct app_draw d = { .server = server, .scale = 1.0f, .alpha = 1.0f, .angle = 0.0f };
				clock_gettime(CLOCK_MONOTONIC, &d.when);
				if (t->mapped) {
					wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, frame_done_surface, &d);
				}
			} else if (t->mapped && !t->awaiting && desk_alttab_hides(server, t)) {
				/* (its card is on Alt+Tab's cover-flow, or flying) */
				struct app_draw d = { .server = server, .scale = 1.0f, .alpha = 1.0f, .angle = 0.0f };
				clock_gettime(CLOCK_MONOTONIC, &d.when);
				wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, frame_done_surface, &d);
			} else if (t->mapped && !t->awaiting) {
				double dx;
				struct app_draw d = { .server = server, .scale = 1.0f, .alpha = 1.0f, .angle = 0.0f };
				clock_gettime(CLOCK_MONOTONIC, &d.when);
				app_origin(t, &d.ox, &d.oy);
				d.fit = desk_fit(server, t, w, &dx);
				d.x = x + (float)dx;
				d.y = ay + dy - (t == server->shown ? server->app_lift : 0.0f);
				scissor_view_box(server, x < area_x(server) ? (float)area_x(server) : x, x + w,
					fmaxf(ay, ay + dy), fminf(ay + ah, ay + ah + dy), &base);
				desk_snap_show(server, t, &d);	/* (its last picture while it paints again) */
				if (wi == server->desk_cur && c < DESK_MAX_COLS) {
					desk_close_draw(server, x + w - DESK_CLOSE_SZ, ay + dy, g_desk_close_a[c],
						g_desk_close_on && g_desk_close_col == c);
				}
				scissor_restore(&base);
				if (t != server->shown) {
					/* (the one in front had its callback as the frame began) */
					wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, frame_done_surface, &d);
				}
			}
			float dw = wi == server->desk_cur && c < DESK_MAX_COLS ? server->desk_div_w[c] : DESK_DIV_THIN;
			dw = dw < DESK_DIV_THIN ? DESK_DIV_THIN : dw;
			desk_div_draw(server, x + w + DESK_DIV_THIN / 2, ay + dy, dw);
		}
	}
	/* a closed app's window swinging out from its last buffer (the
	 * home key's close: back about its left edge, fading), in the gap
	 * where its column was */
	if (g_gap_ws >= lo && g_gap_ws <= hi && g_ghost_cb && g_ghost_cb->texture && g_ghost_t < 0.997f &&
			wlr_texture_is_gles2(g_ghost_cb->texture)) {
		struct desk_ws *ws = &server->desk_ws[g_gap_ws];
		float dy = (float)((g_gap_ws - server->desk_y) * ah);
		float x = (float)(area_x(server) + desk_col_x0(server, ws, g_gap_at) - ws->scroll_x - g_gap_w0 * g_gap_k);
		struct wlr_gles2_texture_attribs attribs;
		wlr_gles2_texture_get_attribs(g_ghost_cb->texture, &attribs);
		float m[16];
		mat_identity(m);
		mat_translate(m, x, 0);
		mat_rotate_y(m, TURN_IN_DEG * g_ghost_t);	/* (about its left edge) */
		mat_translate(m, -x, 0);
		mat_translate(m, x + (float)g_ghost_dx, ay + dy);
		mat_scale(m, (float)g_ghost_fit, (float)g_ghost_fit);
		mat_translate(m, (float)g_ghost_ox, (float)(g_ghost_oy - STATUS_H));
		mat_scale(m, (float)g_ghost_sw, (float)g_ghost_sh);
		scissor_view_box(server, (float)area_x(server), (float)view_w(server),
			fmaxf(ay, ay + dy), fminf(ay + ah, ay + ah + dy), &base);
		server->quad_aa = true;
		quad(server, attribs.target, attribs.tex, m, 1.0f - g_ghost_t, false, !attribs.has_alpha, 1.0f, 1.0f);
		server->quad_aa = false;
		scissor_restore(&base);
	}
	desk_snap_frame_end();
	scissor_restore(&base);
	return true;
}

/* Where the launch flip lands in Desktop Mode, view points (x, y, w, h):
 * the app's column as it will be when the columns have scrolled to it, or,
 * not placed yet (its window not come), where a new column goes: full, at
 * the area's left. The flip and the column meet exactly: nothing jumps. */
static bool desk_lf_box(struct zt_server *server, struct zt_toplevel *t, float r[4]) {
	if (!desk_on(server)) {
		return false;
	}
	int wi, ci;
	if (t && desk_find(server, t, &wi, &ci)) {
		struct desk_ws *ws = &server->desk_ws[wi];
		r[0] = (float)(area_x(server) + desk_col_x0(server, ws, ci) - ws->scroll_x_to);
		r[1] = (float)(area_y(server) + (wi - server->desk_cur) * area_h(server));
		r[2] = (float)desk_colw(server, ws, ci);
		r[3] = (float)area_h(server);
		return true;
	}
	r[0] = (float)area_x(server);
	r[1] = (float)area_y(server);
	r[2] = (float)(desk_col_full(server) * area_w(server));
	r[3] = (float)area_h(server);
	return true;
}

/* ---- Alt+Tab ----------------------------------------------------------------
 *
 * Alt+Tab in Desktop Mode: the cover-flow over the whole screen. The open
 * apps fly in from where they are tiled (their columns, on whichever
 * desktop, scrolled as they are) to their places on it, on the launch
 * flip's curve and time (continuum: the same picture travels); Tab and
 * Shift+Tab move along it as the cover-flow moves; letting Alt go flies
 * them all back to their columns, the chosen one brought forward (its
 * column scrolled to, its desktop slid to) as they land. Esc: back to
 * the one it started on. The cards are the cover-flow's (cf_cards, most
 * recent first), drawn as cf_draw draws them. */

#define DESK_AT_SIDE_H	0.5f	/* a card's side, of the view's height (the whole screen's cover-flow) */

static bool g_at_back;		/* flying back out to the columns */
static struct zt_toplevel *g_at_from;	/* in front when it opened (Esc) */

static float desk_at_e(void) {
	float t = g_at_t < 0.0f ? 0.0f : g_at_t > 1.0f ? 1.0f : g_at_t;
	if (g_at_back) {
		/* (the way back is the way in played backwards: the owner, 2026-11-21) */
		return 1.0f - cubic_bezier(LAUNCH_BEZIER_X1, LAUNCH_BEZIER_Y1, LAUNCH_BEZIER_X2, LAUNCH_BEZIER_Y2, 1.0f - t);
	}
	return cubic_bezier(LAUNCH_BEZIER_X1, LAUNCH_BEZIER_Y1, LAUNCH_BEZIER_X2, LAUNCH_BEZIER_Y2, t);
}

static bool desk_alttab_up(void) {
	return g_at_open || g_at_t > 0.0005f;
}

static bool desk_alttab_hides(struct zt_server *server, struct zt_toplevel *t) {
	if (!desk_alttab_up()) {
		return false;
	}
	for (int i = 0; i < server->cf_n; i++) {
		if (server->cf_cards[i] == t) {
			return true;
		}
	}
	return false;
}

/* where a window is tiled now, view points: its column (x, y, w, h) */
static void desk_at_tiled(struct zt_server *server, struct zt_toplevel *t, float r[4]) {
	int wi, ci;
	if (desk_on(server) && desk_find(server, t, &wi, &ci)) {
		struct desk_ws *ws = &server->desk_ws[wi];
		r[0] = (float)(area_x(server) + desk_col_x0(server, ws, ci) - ws->scroll_x);
		r[1] = (float)(area_y(server) + (wi - server->desk_y) * area_h(server));
		r[2] = (float)desk_colw(server, ws, ci);
		r[3] = (float)area_h(server);
		return;
	}
	float s = area_h(server) * 0.2f;	/* (nowhere: from the middle, small) */
	r[0] = view_w(server) / 2.0f - s / 2;
	r[1] = view_h(server) / 2.0f - s / 2;
	r[2] = r[3] = s;
}

static void desk_at_step(struct zt_server *server, int dir) {
	int n = server->cf_n;
	if (n <= 0) {
		return;
	}
	int at = (int)lroundf(anim_target(server, &server->cf_x)) + dir;
	at = at < 0 ? n - 1 : at >= n ? 0 : at;
	server->cf_moving = false;
	animate(server, &server->cf_x, (float)at, CF_SPLIT_MS, 0, false);
	wlr_log(WLR_INFO, "desk: alt+tab: card %d of %d '%s'", at, n, app_name(server->cf_cards[at]));
}

static void desk_at_open(struct zt_server *server, int dir) {
	cf_rebuild(server, true);	/* (the cards, their bands) */
	int n = server->cf_n;
	if (n <= 0) {
		wlr_log(WLR_INFO, "desk: alt+tab: no apps open");
		return;
	}
	int cur = -1;
	for (int i = 0; i < n; i++) {
		if (server->cf_cards[i] == server->shown) {
			cur = i;
		}
	}
	anim_stop(server, &server->cf_x);
	server->cf_moving = false;
	server->cf_x = cur >= 0 ? (float)cur : 0.0f;
	g_at_open = true;
	g_at_back = false;
	g_at_from = server->shown;
	animate(server, &g_at_t, 1.0f, LAUNCH_MS, 0, true);
	wlr_log(WLR_INFO, "desk: alt+tab: open, %d cards", n);
	if (cur >= 0 && n > 1) {
		desk_at_step(server, dir);	/* (the next one; from Start the most recent) */
	}
}

static void desk_at_close(struct zt_server *server, bool choose) {
	if (!g_at_open) {
		return;
	}
	g_at_open = false;
	g_at_back = true;
	int n = server->cf_n;
	struct zt_toplevel *t = g_at_from;
	if (choose && n > 0) {
		int at = (int)lroundf(anim_target(server, &server->cf_x));
		at = at < 0 ? 0 : at >= n ? n - 1 : at;
		t = server->cf_cards[at];
	}
	wlr_log(WLR_INFO, "desk: alt+tab: %s '%s'", choose ? "chose" : "back to", t ? app_name(t) : "Start");
	/* (in front now: its column is scrolled to while the cards fly back) */
	if (t && t->mapped) {
		show_toplevel(server, t);
	}
	animate(server, &g_at_t, 0.0f, LAUNCH_MS, 0, true);
}

/* Alt, Tab, Shift, Esc and the arrows while it is up; true: taken */
static bool desk_alttab_key(struct zt_server *server, uint32_t keycode, bool pressed) {
	if (keycode == KEY_LEFTALT || keycode == KEY_RIGHTALT) {
		g_at_alt = pressed;
		if (!pressed && g_at_open) {
			desk_at_close(server, true);
		}
		return false;	/* (the app keeps its Alt) */
	}
	if (keycode == KEY_LEFTSHIFT || keycode == KEY_RIGHTSHIFT) {
		g_at_shift = pressed;
		return false;
	}
	if (!desk_on(server)) {
		return false;
	}
	if (keycode == KEY_TAB && (g_at_alt || g_at_open)) {
		if (pressed) {
			if (!g_at_open) {
				desk_at_open(server, g_at_shift ? -1 : 1);
			} else {
				desk_at_step(server, g_at_shift ? -1 : 1);
			}
		}
		return true;
	}
	if (!g_at_open) {
		return false;
	}
	if (keycode == KEY_ESC) {
		if (pressed) {
			desk_at_close(server, false);
		}
		return true;
	}
	if (keycode == KEY_LEFT || keycode == KEY_RIGHT) {
		if (pressed) {
			desk_at_step(server, keycode == KEY_RIGHT ? 1 : -1);
		}
		return true;
	}
	return false;
}

/* each card: where it is between its column and the cover-flow, drawn as
 * cf_draw draws a card (its picture, its reflection, its band, its edge) */
static void desk_alttab_draw(struct zt_server *server) {
	if (!desk_alttab_up() || server->cf_n <= 0) {
		return;
	}
	if (!desk_on(server)) {
		g_at_open = false;
		snap(server, &g_at_t, 0.0f);
		return;
	}
	float e = desk_at_e(), vw = (float)view_w(server), vh = (float)view_h(server);
	bool frame_on = server->frame_on;
	view_begin(server);
	/* the stage: the screen goes black under the cards */
	float m[16];
	mat_identity(m);
	mat_scale(m, vw, vh);
	quad(server, GL_TEXTURE_2D, server->black_tex, m, e, false, false, 1.0f, 1.0f);
	float side = vh * DESK_AT_SIDE_H, cy = vh * CF_MID_Y, gap = cf_gap(server, side);
	int n = server->cf_n, order[MAX_CARDS];
	for (int i = 0; i < n; i++) {
		order[i] = i;
	}
	for (int i = 1; i < n; i++) {	/* furthest from the middle first */
		int k = order[i], j = i - 1;
		float dk = fabsf((float)k - server->cf_x);
		for (; j >= 0 && fabsf((float)order[j] - server->cf_x) < dk; j--) {
			order[j + 1] = order[j];
		}
		order[j + 1] = k;
	}
	/* the vanishing point: the screen's middle at the cards' height, on the glass */
	float vx = vw / 2, vy = cy, px = vx, py = vy;
	if (server->frame_on && !server->frame_ident) {
		const float *f = server->frame;
		px = f[0] * vx + f[4] * vy + f[12];
		py = f[1] * vx + f[5] * vy + f[13];
	}
	server->vp_on = true;
	server->vp_x = px;
	server->vp_y = py;
	server->quad_aa = true;
	for (int k = 0; k < n; k++) {
		int i = order[k];
		struct zt_toplevel *t = server->cf_cards[i];
		if (!t->mapped || !t->commit_ms) {
			continue;
		}
		struct wlr_surface *surface = t->xdg_toplevel->base->surface;
		struct wlr_box *g = &t->xdg_toplevel->base->geometry;
		/* from: its column, the app's own picture as tiled */
		float r[4];
		desk_at_tiled(server, t, r);
		double dx;
		double fit = desk_fit(server, t, r[2], &dx);
		double fx = g->width > 0 ? g->x : 0, fy = g->height > 0 ? g->y : 0;
		double fw = g->width > 0 ? g->width : surface->current.width;
		double fh = g->height > 0 ? g->height : surface->current.height;
		fh = fmin(fh, r[3] / fit);
		float w0 = (float)(fw * fit), h0 = (float)(fh * fit);
		float x0 = r[0] + (float)dx + w0 / 2, y0 = r[1] + h0 / 2;
		/* to: its place on the cover-flow */
		float d = (float)i - server->cf_x, ad = fabsf(d), sg = d < 0 ? -1.0f : 1.0f;
		float x1 = vw / 2 + (ad < 1.0f ? d * gap : sg * (gap + (ad - 1.0f) * CF_STEP));
		float a1 = CF_TURN_DIR * CF_TURN_DEG * fmaxf(-1.0f, fminf(1.0f, d));
		float z1 = (CF_FORWARD + (-CF_DEPTH - CF_FORWARD) * fminf(ad, 1.0f)) * server->eye;
		double cx_, cy_, cw_, ch_;
		cf_card_crop(t, &cx_, &cy_, &cw_, &ch_);
		/* between them */
		float ccx = x0 + (x1 - x0) * e, ccy = y0 + (cy - y0) * e, z = z1 * e, angle = a1 * e;
		float w = w0 + (side - w0) * e, h = h0 + (side - h0) * e;
		double crx = fx + (cx_ - fx) * e, cry = fy + (cy_ - fy) * e;
		double crw = fw + (cw_ - fw) * e, crh = fh + (ch_ - fh) * e;
		float alpha = 1.0f - e + e * fminf(1.0f, fmaxf(0.0f, 4.5f - ad));
		if (alpha <= 0.003f) {
			continue;
		}
		/* the reflection on the floor, coming with the cover-flow */
		float rpre[16], len = CF_REFLECT_LEN * h;
		mat_identity(rpre);
		mat_translate3(rpre, ccx, ccy, z);
		mat_rotate_y(rpre, angle);
		mat_translate(rpre, -w / 2, 1.5f * h);
		mat_scale(rpre, 1.0f, -1.0f);
		if (e > 0.003f) {
			server->ramp_on = true;
			server->quad_ramp[0] = h / len;
			server->quad_ramp[1] = -h / len;
			memcpy(m, rpre, sizeof(m));
			mat_scale(m, w, h);
			quad(server, GL_TEXTURE_2D, server->black_tex, m, alpha * e, false, false, 1.0f, 1.0f);
			server->cf_ramp_side = h;
			server->cf_ramp_len = len;
			cf_ramp(server, 0, h);
			surface_crop_quad(server, surface, crx, cry, crw, crh, m, alpha * e * CF_REFLECT);
			/* and its label band and edge, as the cover-flow's cards are
			 * reflected (cf_draw): without them the floor showed only the
			 * window's foot, read as no reflection (the owner, 2026-11-28) */
			struct zt_layer *rbl = &server->cf_band[i];
			if (rbl->tex && server->cf_band_of[i] == t && rbl->tw && rbl->th) {
				float rbh = w * (float)(rbl->h / rbl->w), rbm[16];
				cf_ramp(server, h - rbh, rbh);
				memcpy(rbm, rpre, sizeof(rbm));
				mat_translate(rbm, 0, h - rbh);
				mat_scale(rbm, w, rbh);
				quad(server, GL_TEXTURE_2D, rbl->tex, rbm, alpha * e * CF_REFLECT, true, false,
					(float)rbl->pw / rbl->tw, (float)rbl->ph / rbl->th);
			}
			cf_edge(server, rpre, w, h, alpha * e * CF_REFLECT * CF_EDGE_ALPHA);
			server->cf_ramp_len = 0.0f;
			server->ramp_on = false;
		}
		/* the card */
		float pre[16];
		mat_identity(pre);
		mat_translate3(pre, ccx, ccy, z);
		mat_rotate_y(pre, angle);
		mat_translate(pre, -w / 2, -h / 2);
		memcpy(m, pre, sizeof(m));
		mat_scale(m, w, h);
		surface_crop_quad(server, surface, crx, cry, crw, crh, m, alpha);
		/* its label band, as the cards have it, coming in as it arrives */
		struct zt_layer *bl = &server->cf_band[i];
		if (e > 0.003f && bl->tex && server->cf_band_of[i] == t && bl->tw && bl->th) {
			float bh = w * (float)(bl->h / bl->w), bm[16];
			memcpy(bm, pre, sizeof(bm));
			mat_translate(bm, 0, h - bh);
			mat_scale(bm, w, bh);
			quad(server, GL_TEXTURE_2D, bl->tex, bm, alpha * e, true, false,
				(float)bl->pw / bl->tw, (float)bl->ph / bl->th);
		}
		cf_edge(server, pre, w, h, alpha * e * CF_EDGE_ALPHA);
	}
	server->quad_aa = false;
	server->vp_on = false;
	server->frame_on = frame_on;
	if (!g_at_open && g_at_t <= 0.0005f) {
		g_at_back = false;
	}
}
