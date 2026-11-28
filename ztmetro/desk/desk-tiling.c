/* ztMETRO Desktop Mode, B: tiling columns and virtual desktops (stub) */
static __attribute__((unused)) bool desk_ctl_tiling(struct zt_server *server, const char *line) { return false; }
static __attribute__((unused)) int desk_count(struct zt_server *server) { return 1; }
static __attribute__((unused)) int desk_current(struct zt_server *server) { return 0; }
static __attribute__((unused)) void desk_switch(struct zt_server *server, int index) {}
static __attribute__((unused)) float desk_slide(struct zt_server *server) { return 0; }
static __attribute__((unused)) void desk_focus_move(struct zt_server *server, int dx) {}
static __attribute__((unused)) void desk_ws_move(struct zt_server *server, int dy) {}
static __attribute__((unused)) double desk_start_x(struct zt_server *server) { return area_x(server); }
static __attribute__((unused)) double desk_start_w(struct zt_server *server) { return area_w(server); }
static __attribute__((unused)) struct wlr_surface *desk_surface_at(struct zt_server *server, double x, double y,
	double *sx, double *sy, struct zt_toplevel **out) { return NULL; }
static __attribute__((unused)) bool desk_touch_begin(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) { return false; }
static __attribute__((unused)) bool desk_touch_update(struct zt_server *server, struct touch_point *p, double x, double y, uint32_t time) { return false; }
static __attribute__((unused)) bool desk_touch_end(struct zt_server *server, struct touch_point *p, uint32_t time) { return false; }
static __attribute__((unused)) void desk_tiling_hover(struct zt_server *server, double vx, double vy) {}
static __attribute__((unused)) void desk_tiling_show(struct zt_server *server, struct zt_toplevel *t) {}
static __attribute__((unused)) void desk_tiling_forget(struct zt_server *server, struct zt_toplevel *t) {}
static __attribute__((unused)) bool desk_configure(struct zt_server *server, struct zt_toplevel *t) { return false; }
static __attribute__((unused)) bool desk_columns_draw(struct zt_server *server) { return false; }
static __attribute__((unused)) void desk_frame_shift(struct zt_server *server, float view_dy) {}
