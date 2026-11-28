/* ztMETRO Desktop Mode, B: tiling columns and virtual desktops (stub) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"	/* stubs until the workstream lands */
static int  desk_count(struct zt_server *server) { (void)server; return 1; }
static int  desk_current(struct zt_server *server) { (void)server; return 0; }
static void desk_switch(struct zt_server *server, int index) { (void)server; (void)index; }
static float desk_slide(struct zt_server *server) { (void)server; return 0; }
static void desk_focus_move(struct zt_server *server, int dx) { (void)server; (void)dx; }
static void desk_ws_move(struct zt_server *server, int dy) { (void)server; (void)dy; }
static double desk_start_x(struct zt_server *server) { (void)server; return 0; }
static double desk_start_w(struct zt_server *server) { return area_w(server); }
static struct wlr_surface *desk_surface_at(struct zt_server *server, double x, double y,
	double *sx, double *sy, struct zt_toplevel **out) { (void)server; (void)x; (void)y; (void)sx; (void)sy; if (out) *out = NULL; return NULL; }
static bool desk_touch_begin(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) { (void)server; (void)p; (void)x; (void)y; (void)time; return false; }
static bool desk_touch_update(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) { (void)server; (void)p; (void)x; (void)y; (void)time; return false; }
static bool desk_touch_end(struct zt_server *server, struct touch_point *p, uint32_t time) { (void)server; (void)p; (void)time; return false; }
static void desk_tiling_hover(struct zt_server *server, double vx, double vy) { (void)server; (void)vx; (void)vy; }
static void desk_tiling_show(struct zt_server *server, struct zt_toplevel *t) { (void)server; (void)t; }
static void desk_tiling_forget(struct zt_server *server, struct zt_toplevel *t) { (void)server; (void)t; }
static bool desk_configure(struct zt_server *server, struct zt_toplevel *t) { (void)server; (void)t; return false; }
static bool desk_columns_draw(struct zt_server *server) { (void)server; return false; }
static void desk_frame_shift(struct zt_server *server, float view_dy) { (void)server; (void)view_dy; }
static bool desk_ctl_tiling(struct zt_server *server, const char *line) { (void)server; (void)line; return false; }
#pragma GCC diagnostic pop
