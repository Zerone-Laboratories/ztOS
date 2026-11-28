/* ztMETRO Desktop Mode, B: drawing the columns, the dividers and Start per
 * desktop. Included just before render_frame, where struct app_draw and the
 * scissors are known (desk-tiling.c is included earlier, with the other
 * desk files). */

static struct zt_layer desk_dot_layer;	/* the divider's three dots, apart from its bar (they stay round) */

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
	/* the dots: their full size on the wide bar, smaller (still round) on the thin */
	float k = w / DESK_DIV_W;
	k = k < 0.6f ? 0.6f : k > 1.0f ? 1.0f : k;
	mat_identity(m);
	mat_translate(m, mid - dots->w * k / 2, y + h / 2 - dots->h * k / 2);
	mat_scale(m, dots->w * k, dots->h * k);
	quad(server, GL_TEXTURE_2D, dots->tex, m, 1.0f, true, false,
		(float)dots->pw / dots->tw, (float)dots->ph / dots->th);
}

/* the desktops Start is drawn for this frame: the one shown, and mid-slide
 * the one it comes from or goes to as well */
static int desk_pass_first(struct zt_server *server) {
	if (!desk_on(server)) {
		return 0;
	}
	desk_sync(server);
	int lo = (int)floorf(server->desk_y + 0.001f);
	return lo < 0 ? 0 : lo >= server->desk_n ? server->desk_n - 1 : lo;
}
static int desk_pass_last(struct zt_server *server) {
	if (!desk_on(server)) {
		return 0;
	}
	int hi = (int)ceilf(server->desk_y - 0.001f);
	return hi < 0 ? 0 : hi >= server->desk_n ? server->desk_n - 1 : hi;
}
static struct scissor_state desk_pass_ss;
static float desk_pass_dy;
static void desk_pass_begin(struct zt_server *server, int dk) {
	if (!desk_on(server)) {
		return;
	}
	desk_pass_ws = dk;
	desk_pass_dy = (float)((dk - server->desk_y) * area_h(server));
	desk_frame_shift(server, desk_pass_dy);
	/* Start's column only: the apps' columns are drawn over the rest */
	scissor_save(&desk_pass_ss);
	float x0 = (float)desk_start_x(server);
	float y0 = (float)area_y(server) + desk_pass_dy, y1 = y0 + (float)area_h(server);
	scissor_view_box(server, x0 < area_x(server) ? (float)area_x(server) : x0,
		(float)(area_x(server) + area_w(server)), y0 < area_y(server) ? (float)area_y(server) : y0,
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

static bool desk_columns_draw(struct zt_server *server) {
	if (!desk_on(server)) {
		return false;
	}
	desk_div_bake(server);
	int lo = desk_pass_first(server), hi = desk_pass_last(server);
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
			if (t->mapped && !t->awaiting) {
				double dx;
				struct app_draw d = { .server = server, .scale = 1.0f, .alpha = 1.0f, .angle = 0.0f };
				clock_gettime(CLOCK_MONOTONIC, &d.when);
				app_origin(t, &d.ox, &d.oy);
				d.fit = desk_fit(server, t, w, &dx);
				d.x = x + (float)dx;
				d.y = ay + dy - (t == server->shown ? server->app_lift : 0.0f);
				scissor_view_box(server, x < area_x(server) ? (float)area_x(server) : x, x + w,
					fmaxf(ay, ay + dy), fminf(ay + ah, ay + ah + dy), &base);
				wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, draw_app_surface, &d);
				scissor_restore(&base);
				if (t != server->shown) {
					/* (the one in front had its callback as the frame began) */
					wlr_xdg_surface_for_each_surface(t->xdg_toplevel->base, frame_done_surface, &d);
				}
			}
			float dw = wi == server->desk_cur ? server->desk_div_w[c] : DESK_DIV_THIN;
			dw = dw < DESK_DIV_THIN ? DESK_DIV_THIN : dw;
			desk_div_draw(server, x + w + DESK_DIV_THIN / 2, ay + dy, dw);
		}
	}
	scissor_restore(&base);
	return true;
}
