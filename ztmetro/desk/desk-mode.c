/* ztMETRO Desktop Mode, A: the mode, the app strip, the wheel (stub) */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"	/* stubs until the workstream lands */
static void desk_mode_set(struct zt_server *server, bool on, bool keep) { (void)server; (void)on; (void)keep; }
static bool desk_key(struct zt_server *server, uint32_t keycode, bool pressed) { (void)server; (void)keycode; (void)pressed; return false; }
static void desk_hover(struct zt_server *server) { (void)server; }
static bool desk_strip_draw(struct zt_server *server, float angle) { (void)server; (void)angle; return false; }
static bool desk_strip_touch(struct zt_server *server, int index_px, double px) { (void)server; (void)index_px; (void)px; return false; }
#pragma GCC diagnostic pop
