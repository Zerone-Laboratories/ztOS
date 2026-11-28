/* ztMETRO Desktop Mode, A: the mode, the app strip, the wheel, keys (stub) */
static bool desk_ctl_tiling(struct zt_server *server, const char *line);
static __attribute__((unused)) bool desk_switcher_hit(struct zt_server *server, double gx, double gy);
static __attribute__((unused)) void desk_mode_set(struct zt_server *server, bool on, bool keep) {}
static __attribute__((unused)) bool desk_key(struct zt_server *server, uint32_t keycode, bool pressed) { return false; }
static __attribute__((unused)) void desk_hover(struct zt_server *server) {}
static __attribute__((unused)) bool desk_strip_draw(struct zt_server *server, float angle) { return false; }
static __attribute__((unused)) bool desk_strip_touch(struct zt_server *server, int index_px, double px) { return false; }
/* the control pipe's Desktop Mode commands; true: handled */
static bool desk_ctl(struct zt_server *server, char *line) {
	return desk_ctl_tiling(server, line);
}
