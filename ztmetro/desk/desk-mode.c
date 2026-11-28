/* ztMETRO Desktop Mode, A: the mode, the app strip, the wheel (stub until A lands) */
static void desk_mode_set(struct zt_server *server, bool on, bool keep) { }
static bool desk_key(struct zt_server *server, uint32_t keycode, bool pressed) { return false; }
static void desk_hover(struct zt_server *server) { }
static bool desk_strip_draw(struct zt_server *server, float angle) { return false; }
static bool desk_strip_touch(struct zt_server *server, int index_px, double px) { return false; }
static bool desk_ctl(struct zt_server *server, char *line) {
	return desk_ctl_tiling(server, line) || desk_ctl_status(server, line);
}
