/* ztMETRO Desktop Mode, C: the status bar's icons, the desktop switcher, the shade's data */
static void desk_status_hover(struct zt_server *server, double gx, double gy) { }
static bool desk_status_touch(struct zt_server *server, double gx, double gy) { return false; }
static bool desk_status_cell_draw(struct zt_server *server, struct zt_layer *l, int k,
		float x0, float y0, float x1, float y1, float cx, float cy, float angle, float alpha) { return false; }
static void desk_switcher_draw(struct zt_server *server, float angle) { }
static bool desk_switcher_hit(struct zt_server *server, double gx, double gy) { return false; }
static bool desk_shade_info_draw(struct zt_server *server) { return false; }
static void desk_shade_info_bake(struct zt_server *server) { }
static bool desk_ctl_status(struct zt_server *server, char *line) { return false; }
