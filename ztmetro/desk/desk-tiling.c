/* ztMETRO Desktop Mode, B: tiling and virtual desktops (stub until B lands) */
static int desk_count(struct zt_server *server) { return 1; }
static int desk_current(struct zt_server *server) { return 0; }
static void desk_switch(struct zt_server *server, int index) { }
static float desk_slide(struct zt_server *server) { return 0.0f; }
static void desk_focus_move(struct zt_server *server, int dx) { }
static void desk_ws_move(struct zt_server *server, int dy) { }
static double desk_start_x(struct zt_server *server) { return 0; }
static double desk_start_w(struct zt_server *server) { return 0; }
static struct wlr_surface *desk_surface_at(struct zt_server *server, double x, double y,
		double *sx, double *sy, struct zt_toplevel **out) { return NULL; }
static bool desk_touch_begin(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) { return false; }
static bool desk_touch_update(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) { return false; }
static bool desk_touch_end(struct zt_server *server, struct touch_point *p, uint32_t time) { return false; }
static void desk_tiling_hover(struct zt_server *server, double vx, double vy) { }
static void desk_tiling_show(struct zt_server *server, struct zt_toplevel *t) { }
static void desk_tiling_forget(struct zt_server *server, struct zt_toplevel *t) { }
static bool desk_configure(struct zt_server *server, struct zt_toplevel *t) { return false; }
static bool desk_columns_draw(struct zt_server *server) { return false; }
static void desk_frame_shift(struct zt_server *server, float view_dy) { }
static bool desk_ctl_tiling(struct zt_server *server, char *line) { return false; }
