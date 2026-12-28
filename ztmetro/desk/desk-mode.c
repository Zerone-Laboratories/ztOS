/* ztMETRO Desktop Mode, A: the mode, the app strip, the wheel, Meta, the
 * control pipe's desk lines.
 *
 * Desktop Mode is there with `mode = tablet` or `mode = desktop` in the
 * config (desk_avail); `desktop_mode = on|off` keeps where it was left. On,
 * in landscape (desk_on): the nav bar's strip on the glass's bottom (the
 * view's right) holds the open apps' icons instead of back/Start/search,
 * small and turned to face the screen's left (the rail's slant mirrored),
 * a hovered one turning to face forward. Meta alone is Start, Esc and the
 * mouse's back button are back, Meta+arrows move between columns and
 * desktops (desk/desk-tiling.c). The wheel scrolls in Tablet and Desktop
 * Modes alike: Start, the app list, the strip, or the app under the
 * pointer (its wl_pointer axis). */

#define DESK_WHEEL_PT		15.0	/* one wheel step, points */

static void cf_edge(struct zt_server *server, const float pre[16], float cw, float ch, float alpha);

static float g_desk_strip_slant[MAX_CARDS];	/* each strip icon's slant, degrees (animated) */
static bool g_desk_strip_slant_set;
static struct zt_toplevel *g_desk_strip_front;	/* the app the strip shows facing forward */
/* The strip's apps in a fixed order (the owner, 2026-11-28: the icons stay
 * in place, only their tilt changes): in the order they opened, a new one
 * at the end, a closed one taken out. Not the rail's (cf_cards), which is
 * the most recently shown first and would reshuffle on every focus. */
static struct zt_toplevel *g_desk_strip[MAX_CARDS];
static int g_desk_strip_len;

/* The tunnel: m (to its output's plane, z out of it) seen by an eye
 * DESK_TUNNEL_EYE in front of (vx, vy) of that plane, flattened onto it.
 * What leans back is drawn smaller and toward (vx, vy), the nearer edge
 * larger: an icon turned toward the screen's middle is a wall of a tunnel
 * the screen looks down. Upright (z = 0 throughout), nothing changes. */
static float desk_strip_slant(struct zt_server *server);
static struct zt_toplevel *desk_strip_front_app(struct zt_server *server);

static void desk_tunnel(float m[16], float vx, float vy) {
	float p[16];
	mat_identity(p);
	p[8] = -vx / DESK_TUNNEL_EYE;
	p[9] = -vy / DESK_TUNNEL_EYE;
	p[10] = 0.0f;
	p[11] = -1.0f / DESK_TUNNEL_EYE;
	mat_mul(m, p, m);
}

static void desk_mode_set(struct zt_server *server, bool on, bool keep) {
	if (!server->desk_avail) {
		return;
	}
	server->desk_mode = on;
	if (keep) {
		config_keep_text("desktop_mode", on ? "on" : "off");
	}
	cf_rebuild(server, true);
	struct zt_toplevel *t;
	wl_list_for_each(t, &server->toplevels, link) {
		if (t->mapped) {
			app_configure(server, t);	/* (Desktop Mode's zoom on or off too) */
		}
	}
	/* Start: smaller tiles in Desktop Mode, its own again in Tablet Mode */
	if (server->width > 0) {
		place_tiles(server);
		draw_start(server);
		for (int i = 0; i < server->n_tiles; i++) {
			if (server->tiles[i].live) {
				tile_faces(server, i);
			}
		}
		set_scroll(server, server->scroll);
	}
	server->desk_strip_hover = -1;
	server->desk_strip_scroll = 0;
	draw_nav(server);
	draw_shade(server);
	damage(server);
	wlr_log(WLR_INFO, "desk: desktop mode %s", on ? "on" : "off");
}

/* The strip in view points: the glass's nav strip turned into the view */
static void desk_strip_rect(struct zt_server *server, float *x, float *y, float *w, float *h) {
	double ax, ay, bx, by;
	phys_to_view(server, 0, server->height - NAV_H, &ax, &ay);
	phys_to_view(server, server->width, server->height, &bx, &by);
	*x = (float)fmin(ax, bx);
	*y = (float)fmin(ay, by);
	*w = (float)fabs(bx - ax);
	*h = (float)fabs(by - ay);
}

/* how many icons, and where the first one's top is (view y), scrolled */
/* the rail's index of an app (its icon, cf_icon), -1 */
static int desk_strip_cf(struct zt_server *server, struct zt_toplevel *t) {
	for (int i = 0; i < server->cf_n && i < MAX_CARDS; i++) {
		if (server->cf_cards[i] == t) {
			return i;
		}
	}
	return -1;
}

/* g_desk_strip brought up to date with the rail's apps: those gone taken
 * out, those new put at the end (oldest first). A slot that now holds
 * another app takes that app's tilt at once; the others keep turning. */
static void desk_strip_sync(struct zt_server *server) {
	struct zt_toplevel *was[MAX_CARDS];
	int was_n = g_desk_strip_len;
	memcpy(was, g_desk_strip, sizeof(was));
	int n = 0;
	for (int k = 0; k < was_n; k++) {
		if (desk_strip_cf(server, was[k]) >= 0) {
			g_desk_strip[n++] = was[k];
		}
	}
	int cn = server->cf_n < MAX_CARDS ? server->cf_n : MAX_CARDS;
	for (int i = cn - 1; i >= 0 && n < MAX_CARDS; i--) {	/* (the rail: newest first) */
		struct zt_toplevel *t = server->cf_cards[i];
		bool have = false;
		for (int k = 0; k < n; k++) {
			have = have || g_desk_strip[k] == t;
		}
		if (!have) {
			g_desk_strip[n++] = t;
		}
	}
	g_desk_strip_len = n;
	for (int k = n; k < MAX_CARDS; k++) {
		g_desk_strip[k] = NULL;
	}
	if (!g_desk_strip_slant_set) {
		return;
	}
	float rest = desk_strip_slant(server);
	for (int k = 0; k < MAX_CARDS; k++) {
		struct zt_toplevel *t = k < n ? g_desk_strip[k] : NULL;
		if ((k < was_n ? was[k] : NULL) == t) {
			continue;	/* (unchanged: an empty slot snapped on every frame
					 * was an animation without end, and the shell never
					 * idle: the landscape photo, made only when idle,
					 * never came, and Start's tiles had no wallpaper) */
		}
		snap(server, &g_desk_strip_slant[k],
			(t && t == desk_strip_front_app(server)) || k == server->desk_strip_hover ? 0.0f : rest);
	}
}

static int desk_strip_n(struct zt_server *server) {
	(void)server;
	return g_desk_strip_len;
}
static double desk_strip_scroll_max(struct zt_server *server) {
	float x, y, w, h;
	desk_strip_rect(server, &x, &y, &w, &h);
	double max = desk_strip_n(server) * DESK_STRIP_PITCH - h;
	return max > 0 ? max : 0;
}
static float desk_strip_y0(struct zt_server *server) {
	float x, y, w, h;
	desk_strip_rect(server, &x, &y, &w, &h);
	float len = desk_strip_n(server) * DESK_STRIP_PITCH;
	if (len <= h) {
		return y + (h - len) / 2;
	}
	return y - (float)server->desk_strip_scroll;
}

/* the strip icon at a view point, -1 */
static int desk_strip_at(struct zt_server *server, double vx, double vy) {
	float x, y, w, h;
	desk_strip_rect(server, &x, &y, &w, &h);
	if (vx < x || vx > x + w || vy < y || vy > y + h) {
		return -1;
	}
	int i = (int)floor((vy - desk_strip_y0(server)) / DESK_STRIP_PITCH);
	return i >= 0 && i < desk_strip_n(server) ? i : -1;
}

/* the strip's slant, facing the screen's left (or its right when the
 * strip is on the view's left, turned the other way) */
static float desk_strip_slant(struct zt_server *server) {
	float x, y, w, h;
	desk_strip_rect(server, &x, &y, &w, &h);
	return x + w / 2 > view_w(server) / 2.0f ? DESK_STRIP_SLANT_DEG : -DESK_STRIP_SLANT_DEG;
}

/* each icon faces forward under the pointer and for the app in front (the
 * owner, 2026-11-28: the active one simply not turned), the others turned
 * as walls of the tunnel; turning as a pressed tile comes back up */
/* the app the strip shows facing forward: the one in front, or, while
 * Alt+Tab's cover-flow is up, the card chosen on it (the owner, 2026-11-28) */
static struct zt_toplevel *desk_strip_front_app(struct zt_server *server) {
	if (g_at_open && server->cf_n > 0) {
		int i = (int)lroundf(server->cf_x);
		i = i < 0 ? 0 : i >= server->cf_n ? server->cf_n - 1 : i;
		return server->cf_cards[i];
	}
	return server->shown;
}

static void desk_strip_hover_set(struct zt_server *server, int hover) {
	float rest = desk_strip_slant(server);
	int n = desk_strip_n(server);
	if (!g_desk_strip_slant_set) {
		for (int i = 0; i < MAX_CARDS; i++) {
			bool fwd = i == hover || (i < n && g_desk_strip[i] == desk_strip_front_app(server));
			g_desk_strip_slant[i] = fwd ? 0.0f : rest;
		}
		g_desk_strip_slant_set = true;
		g_desk_strip_front = desk_strip_front_app(server);
	}
	if (hover == server->desk_strip_hover && g_desk_strip_front == desk_strip_front_app(server)) {
		return;
	}
	for (int i = 0; i < MAX_CARDS; i++) {
		bool fwd = i == hover || (i < n && g_desk_strip[i] == desk_strip_front_app(server));
		float to = fwd ? 0.0f : rest;
		if (anim_target(server, &g_desk_strip_slant[i]) != to) {
			animate_wplog(server, &g_desk_strip_slant[i], to, DESK_TURN_MS, 0, DESK_TURN_LOG);
		}
	}
	server->desk_strip_hover = hover;
	g_desk_strip_front = desk_strip_front_app(server);
	damage(server);
}

static void desk_hover(struct zt_server *server) {
	if (!desk_on(server)) {
		if (server->desk_strip_hover >= 0) {
			desk_strip_hover_set(server, -1);
		}
		return;
	}
	desk_tiling_hover(server, server->ptr_vx, server->ptr_vy);
	desk_status_hover(server, server->pointer_x, server->pointer_y);
	desk_strip_sync(server);
	desk_strip_hover_set(server, desk_strip_at(server, server->ptr_vx, server->ptr_vy));
}

/* The strip, drawn in place of the nav bar's buttons (its background as
 * ever): each open app's icon (cf_icon, made for the rail), small, along
 * the strip in the rail's order, slanted to face the screen's left, the
 * app in front on the accent */
static bool desk_strip_draw(struct zt_server *server, float angle) {
	(void)angle;	/* (drawn in the view frame: upright there by itself) */
	if (retro_on(server) || NAV_H <= 0) {
		return false;
	}
	desk_strip_sync(server);	/* (the fixed order) */
	desk_strip_hover_set(server, server->desk_strip_hover);	/* (the slants' first values) */
	int n = desk_strip_n(server);
	if (n <= 0) {
		return true;	/* nothing open: an empty strip, no buttons */
	}
	float sx, sy, sw, sh;
	desk_strip_rect(server, &sx, &sy, &sw, &sh);
	bool frame_on = server->frame_on;
	view_begin(server);
	/* the icons are cut at the strip (scrolled, they run past it) */
	GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
	GLint box[4];
	glGetIntegerv(GL_SCISSOR_BOX, box);
	glEnable(GL_SCISSOR_TEST);
	int bar_px = (int)ceilf(NAV_H * server->scale);
	glScissor(0, (int)lroundf(server->height * server->scale) - bar_px,
		(int)ceilf(server->width * server->scale), bar_px);
	float cx = sx + sw / 2, y0 = desk_strip_y0(server);
	for (int i = 0; i < n; i++) {
		struct zt_toplevel *t = g_desk_strip[i];
		int ci = desk_strip_cf(server, t);
		if (!t || ci < 0 || !t->mapped) {
			continue;
		}
		float cy = y0 + i * DESK_STRIP_PITCH + DESK_STRIP_PITCH / 2;
		if (cy + DESK_STRIP_PITCH < sy || cy - DESK_STRIP_PITCH > sy + sh) {
			continue;
		}
		/* its tile (the rail's icon: its glyph on the accent), one rigid
		 * piece, a wall of the tunnel toward the screen's middle (the app
		 * in front, and the one under the pointer, flat: facing forward) */
		struct zt_layer *gl = &server->cf_icon[ci];
		if (!gl->tex || server->cf_icon_of[ci] != t) {
			continue;
		}
		float sz = DESK_STRIP_ICON, m[16];
		mat_identity(m);
		desk_tunnel(m, cx + (g_desk_strip_slant[i] < 0 ? -DESK_TUNNEL_VP : DESK_TUNNEL_VP), cy);
		mat_translate(m, cx, cy);
		mat_rotate_y(m, g_desk_strip_slant[i]);
		mat_translate(m, -sz / 2, -sz / 2);
		mat_scale(m, sz, sz);
		/* turned about its own upright middle, in its slot: the
		 * perspective draws the near edge out further than it draws the
		 * far edge in, so the tile is moved back by that difference and
		 * its middle stays at cx whatever its tilt (the owner,
		 * 2026-11-28: in place, only the tilt changes) */
		float xl = (m[4] * 0.5f + m[12]) / (m[7] * 0.5f + m[15]);
		float xr = (m[0] + m[4] * 0.5f + m[12]) / (m[3] + m[7] * 0.5f + m[15]);
		float back[16];
		mat_identity(back);
		mat_translate(back, cx - (xl + xr) / 2, 0.0f);
		mat_mul(m, back, m);
		server->quad_aa = true;
		server->quad_mip = server->cf_icon_mip[ci];
		quad(server, GL_TEXTURE_2D, gl->tex, m, 1.0f, true, false, (float)gl->pw / gl->tw, (float)gl->ph / gl->th);
		server->quad_mip = false;
		server->quad_aa = false;
	}
	glScissor(box[0], box[1], box[2], box[3]);
	if (!scissor) {
		glDisable(GL_SCISSOR_TEST);
	}
	server->frame_on = frame_on;
	return true;
}

/* A press on the strip (glass x px): its icon's app comes forward (as the
 * rail's tap, without the flip: the tiling places it). index_px >= 0 is
 * an icon already known. */
static bool desk_strip_touch(struct zt_server *server, int index_px, double px) {
	int i = index_px;
	if (i < 0) {
		double vx, vy;
		phys_to_view(server, px, server->height - NAV_H / 2.0, &vx, &vy);
		i = desk_strip_at(server, vx, vy);
	}
	desk_strip_sync(server);
	if (i < 0 || i >= g_desk_strip_len || !g_desk_strip[i] || !g_desk_strip[i]->mapped) {
		return false;
	}
	struct zt_toplevel *t = g_desk_strip[i];
	hap(server, HAP_TAP, HG_NAV);
	wlr_log(WLR_INFO, "desk: strip open '%s'", app_name(t));
	show_toplevel(server, t);
	damage(server);
	return true;
}

/* Keys: Meta alone is Start, Meta+arrows the columns and desktops, Esc
 * back where nothing of an app's would take it. Locked, nothing here. */
static bool desk_key(struct zt_server *server, uint32_t keycode, bool pressed) {
	if (server->locked || server->auth_active) {
		server->meta_down = false;
		return false;
	}
	static uint32_t eaten;	/* an arrow taken with Meta: its release too */
	if (desk_alttab_key(server, keycode, pressed)) {
		return true;	/* (Alt+Tab's cover-flow) */
	}
	if (keycode == KEY_LEFTMETA || keycode == KEY_RIGHTMETA) {
		if (pressed) {
			server->meta_down = true;
			server->meta_used = false;
		} else if (server->meta_down) {
			server->meta_down = false;
			if (!server->meta_used) {
				wlr_log(WLR_INFO, "desk: meta: Start");
				nav_activate(server, NAV_START);
			}
			server->meta_used = false;
		}
		return true;
	}
	if (!pressed && eaten == keycode) {
		eaten = 0;
		return true;
	}
	if (server->meta_down && desk_on(server) &&
			(keycode == KEY_LEFT || keycode == KEY_RIGHT || keycode == KEY_UP || keycode == KEY_DOWN)) {
		server->meta_used = true;
		if (pressed) {
			eaten = keycode;
			wlr_log(WLR_INFO, "desk: meta+%s", keycode == KEY_LEFT ? "left" : keycode == KEY_RIGHT ? "right" :
				keycode == KEY_UP ? "up" : "down");
			if (keycode == KEY_LEFT || keycode == KEY_RIGHT) {
				desk_focus_move(server, keycode == KEY_RIGHT ? 1 : -1);
			} else {
				desk_ws_move(server, keycode == KEY_UP ? -1 : 1);
			}
		}
		return true;
	}
	if (server->meta_down && pressed) {
		server->meta_used = true;	/* another chord: Meta's release is not Start */
	}
	if (keycode == KEY_ESC && !g_tm.open) {	/* (the touch map takes its own Esc) */
		bool back;
		if (desk_on(server)) {
			struct desk_ws *ws = &server->desk_ws[server->desk_cur];
			back = ws->focus >= ws->n || !server->shown || server->shade_open;	/* Start in front, or the panel down */
		} else {
			back = !server->shown || server->searching || !server->seat->keyboard_state.focused_surface;
		}
		if (!back) {
			return false;	/* the app's own Esc */
		}
		if (pressed) {
			eaten = keycode;
			wlr_log(WLR_INFO, "desk: esc: back");
			nav_activate(server, NAV_BACK);
		}
		return true;
	}
	return false;
}

/* ---- the wheel ----------------------------------------------------------- */

/* One axis of the wheel, in points (value), and its 120ths of a step for
 * apps (discrete, 0 when smooth): routed by what is under the pointer. */
static void pointer_axis_do(struct zt_server *server, enum wl_pointer_axis orientation, double value,
		int32_t discrete, enum wl_pointer_axis_source source,
		enum wl_pointer_axis_relative_direction rel, uint32_t time) {
	if (!desk_input_on(server) || server->locked || server->auth_active || !server->screen_on) {
		return;
	}
	bool vertical = orientation == WL_POINTER_AXIS_VERTICAL_SCROLL;
	double gx = server->pointer_x, gy = server->pointer_y, vx, vy;
	phys_to_view(server, gx, gy, &vx, &vy);
	server->ptr_vx = vx;
	server->ptr_vy = vy;
	/* the status bar: the desktop switcher, one desktop a step */
	if (gy < STATUS_H) {
		if (desk_on(server) && vertical && desk_switcher_hit(server, gx, gy) && value != 0) {
			desk_switch(server, desk_current(server) + (value > 0 ? 1 : -1));
		}
		wlr_seat_pointer_clear_focus(server->seat);
		return;
	}
	/* the strip of apps */
	if (gy >= server->height - NAV_H) {
		if (desk_on(server)) {
			double max = desk_strip_scroll_max(server), sc = server->desk_strip_scroll + value;
			server->desk_strip_scroll = sc < 0 ? 0 : sc > max ? max : sc;
			desk_hover(server);
			damage(server);
		}
		wlr_seat_pointer_clear_focus(server->seat);
		return;
	}
	/* an app */
	double sx = 0, sy = 0;
	struct wlr_surface *surface = NULL;
	if (desk_on(server)) {
		surface = desk_surface_at(server, vx, vy, &sx, &sy, NULL);
	} else if (server->shown && server->start_t > 0.5f) {
		surface = surface_at(server, vx, vy, &sx, &sy);
	}
	if (surface) {
		if (server->seat->pointer_state.focused_surface != surface) {
			wlr_seat_pointer_notify_enter(server->seat, surface, sx, sy);
		}
		wlr_seat_pointer_notify_axis(server->seat, time, orientation, value, discrete, source, rel);
		return;
	}
	wlr_seat_pointer_clear_focus(server->seat);
	if (server->shown && !desk_on(server) && server->start_t > 0.5f) {
		return;	/* an app in front, nothing of it there */
	}
	/* the app list, or Start: down the list; Start upright down, in
	 * landscape across (the wheel's down is the tiles' right) */
	bool on_list = (server->page_moving ? server->page_to : anim_target(server, &server->page)) > 0.5f;
	if (on_list) {
		double max = scroll_max(server, true), sc = server->list_scroll + value;
		server->list_v = 0;
		server->list_scroll = sc < 0 ? 0 : sc > max ? max : sc;
		damage(server);
	} else if (vertical || start_land(server)) {
		server->scroll_v = 0;
		set_scroll(server, server->scroll + value);
	}
}

static void pointer_axis(struct wl_listener *listener, void *data) {
	struct zt_pointer_device *device = wl_container_of(listener, device, axis);
	struct wlr_pointer_axis_event *event = data;
	struct zt_server *server = device->server;
	ptr_show(server, device);
	double value = event->delta;
	if (event->delta_discrete != 0 && event->source == WL_POINTER_AXIS_SOURCE_WHEEL) {
		value = event->delta_discrete / (double)WLR_POINTER_AXIS_DISCRETE_STEP * DESK_WHEEL_PT;
	}
	/* the shell's own scroll in points; the app gets the event as it came */
	if (!desk_input_on(server)) {
		return;
	}
	double gx = server->pointer_x, gy = server->pointer_y, vx, vy, sx, sy;
	phys_to_view(server, gx, gy, &vx, &vy);
	struct wlr_surface *app = gy < STATUS_H || gy >= server->height - NAV_H ? NULL :
		desk_on(server) ? desk_surface_at(server, vx, vy, &sx, &sy, NULL) :
		server->shown && server->start_t > 0.5f ? surface_at(server, vx, vy, &sx, &sy) : NULL;
	pointer_axis_do(server, event->orientation, app ? event->delta : value, event->delta_discrete,
		event->source, event->relative_direction, event->time_msec);
}

static void pointer_frame(struct wl_listener *listener, void *data) {
	struct zt_pointer_device *device = wl_container_of(listener, device, frame);
	(void)data;
	if (device->server->seat->pointer_state.focused_surface) {
		wlr_seat_pointer_notify_frame(device->server->seat);
	}
}

/* ---- control pipe -------------------------------------------------------- */

/* desktopmode on|off|toggle, key ..., pointer X Y, pointerbtn B down|up,
 * scroll DX DY, then B's and C's own (desk ..., status ...) */
static bool desk_ctl(struct zt_server *server, const char *line) {
	uint32_t t = now_ms();
	char a[32], b[32];
	double x, y;
	if (sscanf(line, "desktopmode %31s", a) == 1) {
		if (!server->desk_avail) {
			wlr_log(WLR_INFO, "desk: no desktop mode here (mode is not tablet or desktop)");
			return true;
		}
		bool on = !strcmp(a, "toggle") ? !server->desk_mode : !strcmp(a, "on");
		desk_mode_set(server, on, true);
		return true;
	}
	if (sscanf(line, "key %31s", a) == 1 && !strncmp(a, "alt", 3)) {
		/* alt+tab / alt+shift+tab: Alt pressed and kept down, Tab pressed
		 * and let go; alt: Alt let go (chooses) */
		if (!desk_input_on(server)) {
			return true;
		}
		activity(server);
		if (!strcmp(a, "alt")) {
			desk_alttab_key(server, KEY_LEFTALT, g_at_alt ? false : true);
			if (g_at_alt) {
				desk_alttab_key(server, KEY_LEFTALT, false);
			}
			return true;
		}
		bool shift = !strcmp(a, "alt+shift+tab");
		if (!shift && strcmp(a, "alt+tab")) {
			wlr_log(WLR_INFO, "desk: key %s? (alt+tab, alt+shift+tab, alt)", a);
			return true;
		}
		desk_alttab_key(server, KEY_LEFTALT, true);
		if (shift) {
			desk_alttab_key(server, KEY_LEFTSHIFT, true);
		}
		desk_alttab_key(server, KEY_TAB, true);
		desk_alttab_key(server, KEY_TAB, false);
		if (shift) {
			desk_alttab_key(server, KEY_LEFTSHIFT, false);
		}
		return true;
	}
	if (sscanf(line, "key %31s", a) == 1) {
		uint32_t arrow = 0;
		if (!strcmp(a, "meta+right")) arrow = KEY_RIGHT;
		else if (!strcmp(a, "meta+left")) arrow = KEY_LEFT;
		else if (!strcmp(a, "meta+up")) arrow = KEY_UP;
		else if (!strcmp(a, "meta+down")) arrow = KEY_DOWN;
		else if (strcmp(a, "meta") && strcmp(a, "esc")) {
			wlr_log(WLR_INFO, "desk: key %s? (meta, esc, meta+left|right|up|down)", a);
			return true;
		}
		if (!desk_input_on(server)) {
			wlr_log(WLR_INFO, "desk: keys only in tablet or desktop mode");
			return true;
		}
		activity(server);
		if (!strcmp(a, "esc")) {
			if (!desk_key(server, KEY_ESC, true)) {
				wlr_log(WLR_INFO, "desk: esc: the app's");
			}
			desk_key(server, KEY_ESC, false);
			return true;
		}
		desk_key(server, KEY_LEFTMETA, true);
		if (arrow) {
			desk_key(server, arrow, true);
			desk_key(server, arrow, false);
		}
		desk_key(server, KEY_LEFTMETA, false);
		return true;
	}
	if (sscanf(line, "pointer %lf %lf", &x, &y) == 2) {
		server->pointer_x = x;
		server->pointer_y = y;
		pointer_moved(server, t);	/* (calls desk_hover) */
		ptr_show(server, NULL);
		return true;
	}
	if (sscanf(line, "pointerbtn %31s %31s", a, b) == 2) {
		uint32_t button = !strcmp(a, "left") ? BTN_LEFT : !strcmp(a, "right") ? BTN_RIGHT :
			!strcmp(a, "back") ? BTN_SIDE : 0;
		if (!button || (strcmp(b, "down") && strcmp(b, "up"))) {
			wlr_log(WLR_INFO, "desk: pointerbtn left|right|back down|up");
			return true;
		}
		pointer_button_do(server, NULL, button, !strcmp(b, "down"), t);
		return true;
	}
	if (sscanf(line, "scroll %lf %lf", &x, &y) == 2) {
		/* wheel steps: DY > 0 down, DX > 0 right */
		if (y != 0) {
			pointer_axis_do(server, WL_POINTER_AXIS_VERTICAL_SCROLL, y * DESK_WHEEL_PT,
				(int32_t)lround(y * WLR_POINTER_AXIS_DISCRETE_STEP), WL_POINTER_AXIS_SOURCE_WHEEL,
				WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL, t);
		}
		if (x != 0) {
			pointer_axis_do(server, WL_POINTER_AXIS_HORIZONTAL_SCROLL, x * DESK_WHEEL_PT,
				(int32_t)lround(x * WLR_POINTER_AXIS_DISCRETE_STEP), WL_POINTER_AXIS_SOURCE_WHEEL,
				WL_POINTER_AXIS_RELATIVE_DIRECTION_IDENTICAL, t);
		}
		if (server->seat->pointer_state.focused_surface) {
			wlr_seat_pointer_notify_frame(server->seat);
		}
		wlr_log(WLR_INFO, "desk: scroll %.1f %.1f at %.0f,%.0f: start %.0f list %.0f strip %.0f app %s",
			x, y, server->pointer_x, server->pointer_y, server->scroll, server->list_scroll,
			server->desk_strip_scroll, server->seat->pointer_state.focused_surface ? "yes" : "no");
		return true;
	}
	if (!strcmp(line, "desk state")) {
		struct desk_ws *ws = &server->desk_ws[server->desk_cur];
		char cols[256] = "";
		size_t at = 0;
		for (int i = 0; i < ws->n && at < sizeof(cols) - 32; i++) {
			struct wlr_box *g = ws->col[i] ? &ws->col[i]->xdg_toplevel->base->geometry : NULL;
			at += snprintf(cols + at, sizeof(cols) - at, "%s%s:%.2f(%.0f;%dx%d)", i ? "," : "",
				ws->col[i] ? app_name(ws->col[i]) : "?", ws->col_w[i], ws->col_w[i] * area_w(server),
				g ? g->width : 0, g ? g->height : 0);
		}
		char strip_order[192] = "";
		size_t so = 0;
		desk_strip_sync(server);
		for (int k = 0; k < g_desk_strip_len && so < sizeof(strip_order) - 40; k++) {
			so += snprintf(strip_order + so, sizeof(strip_order) - so, "%s%s:%.0f", k ? "," : "",
				g_desk_strip[k] ? app_name(g_desk_strip[k]) : "?", g_desk_strip_slant[k]);
		}
		wlr_log(WLR_INFO, "desk: on=%d cur=%d n=%d focus=%d cols=%s start_x=%.0f start_w=%.0f div_hover=%d entry=%d"
			" avail=%d mode=%d strip=%d order=%s hover=%d slant=%.0f,%.0f tilt=%.0f,%.0f,%.0f units=%d alttab=%d/%.2f",
			desk_on(server), desk_current(server), desk_count(server), ws->focus, cols,
			desk_on(server) ? desk_start_x(server) : land_start_x(server),
			desk_on(server) ? desk_start_w(server) : land_start_w(server),
			server->desk_div_hover, server->desk_shade_entry,
			server->desk_avail, server->desk_mode, desk_strip_n(server), strip_order, server->desk_strip_hover,
			g_desk_strip_slant[0], g_desk_strip_slant[1], server->desk_st_tilt[0], server->desk_st_tilt[2],
			server->desk_st_tilt[5], server->units, g_at_open, g_at_t);
		return true;
	}
	if (!strncmp(line, "desk ", 5)) {
		if (!desk_ctl_tiling(server, line)) {
			int n;
			if (sscanf(line, "desk switch %d", &n) == 1) {
				desk_switch(server, n);
			} else {
				wlr_log(WLR_INFO, "desk: %s?", line);
			}
		}
		return true;
	}
	if (!strncmp(line, "status ", 7)) {
		return desk_ctl_status(server, line);
	}
	return false;
}
