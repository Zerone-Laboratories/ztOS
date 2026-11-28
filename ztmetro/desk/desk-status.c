/* ztMETRO Desktop Mode, C: status icons, the desktop switcher, the shade's data (stub) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"	/* stubs until the workstream lands */
static void desk_status_hover(struct zt_server *server, double gx, double gy) { (void)server; (void)gx; (void)gy; }
static bool desk_status_touch(struct zt_server *server, double gx, double gy) { (void)server; (void)gx; (void)gy; return false; }
static bool desk_status_cell_draw(struct zt_server *server, struct zt_layer *l, int k,
	float x0, float y0, float x1, float y1, float cx, float cy, float angle, float alpha) {
	(void)server; (void)l; (void)k; (void)x0; (void)y0; (void)x1; (void)y1; (void)cx; (void)cy; (void)angle; (void)alpha; return false; }
static void desk_switcher_draw(struct zt_server *server, float angle) { (void)server; (void)angle; }
static bool desk_switcher_hit(struct zt_server *server, double gx, double gy) { (void)server; (void)gx; (void)gy; return false; }
static bool desk_shade_info_draw(struct zt_server *server) { (void)server; return false; }
static void desk_shade_info_bake(struct zt_server *server) { (void)server; }
static bool desk_ctl_status(struct zt_server *server, const char *line) { (void)server; (void)line; return false; }
#pragma GCC diagnostic pop
