// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ZrnMetroCore: see zrnmetrocore.h. A plain Wayland client underneath
 * (Wayland EGL/GLES, cached Cairo/Pango pages, touch; no toolkit).
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <ctype.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#include <pango/pangocairo.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "../retro/dm-chrome.h"
#include "zrnmetrocore.h"
#include "zrnboard.h"
#include "zrnmetrogpu.h"
#include "zrnmetrorender.h"

#define MARGIN		ZMC_MARGIN
#define HEADER_H	zmc_header_h()	/* the title's height now: smaller in landscape */
#define MAX_HITS	ZMC_MAX_HITS
#define MAX_ROWS	ZMC_MAX_ROWS
#define SLOP		8
/*
 * Page changes, timed off a 30 fps recording of the phone itself (Windows
 * Central, "Notification and Actions on Windows Phone 8.1"). Going into an
 * entry, the rows of the page leave one after another from the top, each
 * turning away round the left edge and fading, about a frame of that video
 * apart and three frames long, the tapped row last; the screen is then black
 * for two or three frames; and the new page's rows arrive the same way.
 * Going back, both pages turn from the bottom up. The first page arrives
 * like that when the app starts and leaves like that when it is closed.
 */
#define ROW_OUT_MS	128	/* one row turning away (UIXMobile TurnstileForwardOut: 0.128 s) */
#define ROW_IN_MS	180	/* one row arriving (the Lumia's Settings: ~150) */
#define ROW_STAGGER_MS	33	/* between one row starting and the next (its Settings: 33) */
/* An app's first page arrives row by row as on the Lumia's Settings screen.
 * The row stagger is from that recording; the 3D turn, depth and travel use
 * the Start tiles' arrival curve in ztmetro.c. A touch ends it at once. */
#define ENTER_STAGGER_MS	28
#define ENTER_ROW_MS	190
#define ENTER_TITLE_MS	200
#define ENTER_HOLD_MS	60	/* before a touch may cut it short */
#define GAP_MS		120	/* black between the two pages */
/* Turns round the left edge, in degrees; positive takes the right-hand side
 * away from the viewer. As on a Lumia (screen capture, 60 fps): going forward
 * the old page's rows swing out toward the viewer, going back (or closing)
 * away from it; the new page's rows always arrive from behind the screen and
 * swing forward into place. */
#define TURN_OUT_DEG	50.0	/* TurnstileForwardOut ends at 50 degrees about Y */
#define TURN_IN_DEG	80.0
#define DEPTH_FOV_DEG	34.0	/* the shell's field of view, for the same depth */
#define ANIM_SCALE	(zmg_ready() ? zmc.scale : 2)	/* GLES keeps native resolution */
#define MAX_SOURCES	40	/* an app with an engine of its own (WebKit) hands its GLib fds in here */

struct zmc_state zmc = { .scale = 4, .width = 360, .height = 640, .running = true,
	.accent = 0x0050ef, .entrance_rate = 1.0 };

static struct {
	int fd;
	void (*ready)(int fd, void *data);
	void *data;
} sources[MAX_SOURCES];
static int timer_fd = -1;
static void (*timer_tick)(void);

#define rowset zmc_rowset
static void present(void);
static bool toplevel_active, toplevel_ever_active;	/* (xdg_toplevel_configure) */
static double scroll_max(void);
/* the window is wider than tall: set with zmc.width and zmc.height, only when
 * a new size is taken (zmc_apply_resize), or at the first configure */
static bool landscape;
static bool zmc_apply_resize(void);
static bool resize_clamp;	/* the page's first drawing at a new size: bring the scroll inside it */

bool zmc_landscape(void) {
	return landscape;
}

int zmc_header_h(void) {
	return landscape ? ZMC_HEADER_H_LANDSCAPE : ZMC_HEADER_H;
}

/*
 * The list on a surface of its own.
 *
 * Drawn the plain way, every frame of a scroll copies the whole window into a
 * buffer here and the shell copies it again into a texture: 15 MB twice, 60
 * times a second, which the phone's small cores cannot do in a frame. So the
 * page as drawn (the cache) is handed to the shell once, as the buffer of a
 * second surface laid over the window under the title, and a scroll only says
 * which part of it to show (wp_viewport): nothing is copied, the GPU moves
 * it. The window's own surface then holds the title and black, and is drawn
 * once.
 *
 * EGL/GLES clients use the same cached-page principle for every motion and
 * do not create the list subsurface. This path remains for EGL fallback.
 */
static uint32_t hold_at;	/* when a resting finger becomes a hold; 0: not armed */
static bool held;		/* the hold was used: the lift is not a tap */
#define HOLD_MS	500
static struct wl_subcompositor *subcompositor;
static struct wp_viewporter *viewporter;
static struct wl_surface *list_surface;
static struct wl_subsurface *list_sub;
static struct wp_viewport *list_view;
static struct {
	struct wl_buffer *buffer;	/* the cache's memory, as the shell can take it */
	void *data;
	size_t size;
} cache_shm;
static unsigned cache_gen = 1;	/* goes up each time the cache is drawn again */
static unsigned list_gen, root_gen;	/* which drawing the two surfaces show; 0: none */
static bool list_shown;

static void gpu_surface_rect(cairo_surface_t *src, double sx0, double sy0, double sx1, double sy1,
		double x0, double y0, double x1, double y1, double alpha) {
	struct zmg_vertex q[4] = { {x0,y0,0}, {x1,y0,0}, {x0,y1,0}, {x1,y1,0} };
	zmg_surface(src, src == zmc.cache ? cache_gen : 0, sx0, sy0, sx1, sy1, q, alpha);
}
#define LIST_MAX_PX	8192	/* a texture no GPU here refuses */
static bool scroll_to_end;
uint32_t zmc_now_ms(void);
static double press_amount(void);
static void fling_step(void);
static double page_y(double y);
static void slider_set(double x, bool done);
static void zmc_trace(const char *what);
static int slider_live = -1;		/* percent while dragging, -1 otherwise */
static void draw_slider_live(double s);
static void zmc_activate(struct zmc_hit *hit);
static void pivot_forget(void);
static void collect_rows(struct zmc_rowset *set, double scroll, double tapped, bool reverse);
static double press_geometry(double w, double h, double *rx, double *ry);
static int out_tapped = -1;	/* the row of out_rows that was tapped, or -1 */
static void begin_animation(bool have_from, bool have_to, int target, double tapped, uint32_t requested_start);

/* set while drawing a frame, which cannot start another: asks for the next one */
static bool board_more;
/* this action leaves the page as it is: no redraw after it */
static bool board_keep_page;
static void board_draw(void);
static void board_forget(void);
static bool board_touch_down(int32_t id, double x, double y);
static bool board_touch_motion(int32_t id, double x, double y);
static bool board_touch_up(int32_t id);
static void board_touch_cancel(void);
static void board_paint(cairo_t *cr);
static void board_drop(void);
static void board_fit(void);
static void back_forget(void);
static cairo_surface_t *pivot_snapshot(int page, double scroll, int scale, struct zmc_rowset *rows,
		double *its_next_dx);
/* The shell plays it, if the user has that kind of touch switched on: one
 * line down its control pipe, never waited for. */
void zmc_haptic(const char *kind) {
	static int fd = -1;
	static uint32_t tried;
	if (fd < 0) {
		uint32_t now = zmc_now_ms();
		const char *runtime = getenv("XDG_RUNTIME_DIR");
		if (!runtime || (tried && now - tried < 2000)) {
			return;
		}
		tried = now ? now : 1;
		char path[300];
		snprintf(path, sizeof(path), "%s/ztmetro.ctl", runtime);
		fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			return;
		}
	}
	char line[48];
	int n = snprintf(line, sizeof(line), "haptic %s\n", kind);
	if (write(fd, line, (size_t)n) < 0 && errno != EAGAIN) {
		close(fd);	/* the shell went away: found again at the next touch */
		fd = -1;
	}
}

uint32_t zmc_now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
#define now_ms zmc_now_ms

void zmc_read_file(const char *path, char *out, size_t size) {
	out[0] = 0;
	FILE *f = fopen(path, "r");
	if (f) {
		if (fgets(out, (int)size, f)) {
			out[strcspn(out, "\n\r")] = 0;
		}
		fclose(f);
	}
}

uint32_t zmc_config_accent(void) {
	static const struct { const char *name; uint32_t color; } accents[] = {
		{ "lime", 0xa4c400 }, { "green", 0x60a917 }, { "emerald", 0x008a00 },
		{ "teal", 0x00aba9 }, { "cyan", 0x1ba1e2 }, { "cobalt", 0x0050ef },
		{ "indigo", 0x6a00ff }, { "violet", 0xaa00ff }, { "pink", 0xf472d0 },
		{ "magenta", 0xd80073 }, { "crimson", 0xa20025 }, { "red", 0xe51400 },
		{ "orange", 0xfa6800 }, { "amber", 0xf0a30a }, { "yellow", 0xe3c800 },
		{ "brown", 0x825a2c }, { "olive", 0x6d8764 }, { "steel", 0x647687 },
		{ "mauve", 0x76608a }, { "taupe", 0x87794e },
	};
	char path[512], line[256];
	uint32_t color = 0x0050ef;
	snprintf(path, sizeof(path), "%s/.config/ztmetro/config", getenv("HOME") ? getenv("HOME") : "");
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		char name[32];
		if (sscanf(line, " accent = %31s", name) == 1) {
			for (size_t i = 0; i < sizeof(accents) / sizeof(accents[0]); i++) {
				if (strcmp(accents[i].name, name) == 0) {
					color = accents[i].color;
				}
			}
		}
	}
	if (f) {
		fclose(f);
	}
	return color;
}

static bool dotmatrix(void) {
	return zmc.style == ZMC_STYLE_DOTMATRIX;
}

void zmc_config_style(void) {
	char path[512], line[256], value[32];
	snprintf(path, sizeof(path), "%s/.config/ztmetro/config", getenv("HOME") ? getenv("HOME") : "");
	FILE *f = fopen(path, "r");
	int palette = 0;
	zmc.style = ZMC_STYLE_METRO;
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, " style = %31s", value) == 1) {
			zmc.style = strcmp(value, "dotmatrix") == 0 ? ZMC_STYLE_DOTMATRIX : ZMC_STYLE_METRO;
		} else if (sscanf(line, " dotmatrix_palette = %31s", value) == 1) {
			palette = isdigit((unsigned char)value[0]) ? atoi(value) : dm_palette_index(value);
		}
	}
	if (f) {
		fclose(f);
	}
	/* the session's style, which the shell was started in, over the file's:
	 * after the file changes the session restarts, and until then an app
	 * keeps the style everything else around it has */
	const char *session = getenv("ZTRF_SHELL_STYLE");
	if (session) {
		zmc.style = strcmp(session, "dotmatrix") == 0 ? ZMC_STYLE_DOTMATRIX : ZMC_STYLE_METRO;
	}
	if (palette < 0 || palette >= DM_PALETTES) palette = 0;
	zmc.dm_main = dm_palettes[palette][0];
	zmc.dm_accent = dm_palettes[palette][1];
	if (zmc.style == ZMC_STYLE_DOTMATRIX) {
		zmc.accent = zmc.dm_accent;
	}
	/* what the app fills and strokes comes out as dots in the style */
	dm_wrap_active = dotmatrix;
	dm_wrap_main = zmc.dm_main;
	dm_wrap_accent = zmc.dm_accent;
	dm_wrap_pitch = 2.3;
}

/*
 * Metro's light or dark theme, modelled on the SDK's Z_THEME_DARK/Z_THEME_LIGHT
 * (zrnui theme.ini [dark]/[light]): the background and the text swap, the accent
 * stays. Read from the same config file and session env as the style; the
 * session value wins so a running app keeps the theme the shell started in.
 * DotMatrix draws from its own palette and ignores the theme.
 */
void zmc_config_theme(void) {
	char path[512], line[256], value[32];
	snprintf(path, sizeof(path), "%s/.config/ztmetro/config", getenv("HOME") ? getenv("HOME") : "");
	FILE *f = fopen(path, "r");
	zmc.theme = ZMC_THEME_DARK;
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, " theme = %31s", value) == 1) {
			zmc.theme = strcmp(value, "light") == 0 ? ZMC_THEME_LIGHT : ZMC_THEME_DARK;
		}
	}
	if (f) {
		fclose(f);
	}
	const char *session = getenv("ZTRF_SHELL_THEME");
	if (session) {
		zmc.theme = strcmp(session, "light") == 0 ? ZMC_THEME_LIGHT : ZMC_THEME_DARK;
	}
}

uint32_t zmc_bg_color(void) {
	return zmc.theme == ZMC_THEME_LIGHT ? 0xffffff : 0x000000;
}

uint32_t zmc_fg_color(void) {
	return zmc.theme == ZMC_THEME_LIGHT ? 0x000000 : 0xffffff;
}

void zmc_bg(cairo_t *cr) {
	uint32_t c = zmc_bg_color();
	cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
}

void zmc_fg(cairo_t *cr) {
	uint32_t c = zmc_fg_color();
	cairo_set_source_rgb(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0);
}

/* A plain rectangle of the theme's background or ink on the GPU: what is
 * cleared behind a pressed row or a moving thumb must not show black in light. */
static void zmg_rect_theme(double x, double y, double w, double h, bool ink) {
	uint32_t c = ink ? zmc_fg_color() : zmc_bg_color();
	zmg_rect(x, y, w, h, ((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, (c & 0xff) / 255.0f);
}

/* The theme's background or ink, with an alpha, for what the core draws over
 * a page (a menu, a picker's box). DotMatrix keeps the black and white it
 * always had: it draws from its own palette. */
static void zmc_theme_rgba(cairo_t *cr, bool ink, double alpha) {
	uint32_t c = dotmatrix() ? (ink ? 0xffffff : 0x000000) : ink ? zmc_fg_color() : zmc_bg_color();
	cairo_set_source_rgba(cr, ((c >> 16) & 0xff) / 255.0, ((c >> 8) & 0xff) / 255.0, (c & 0xff) / 255.0, alpha);
}


/* the dim of an unlit-but-there dot, as on the home screen */
#define DM_DIM_ALPHA	0.42

void zmc_accent(cairo_t *cr) {
	zmc_set_rgb(cr, zmc.accent);
}

/*
 * The loading dots: five of them cross the top of the page one behind the
 * other, quick at the edges and slow through the middle, then a pause.
 */
/* DotMatrix: a dim row of dots across the top and a lit run sweeping it */
static double busy_head(void) {
	return ((now_ms() - zmc.busy_since) % 1400) / 1400.0;
}

static void draw_dots(cairo_t *cr) {
	if (dotmatrix()) {
		double pitch = 6, head = busy_head() * (zmc.width + 8 * pitch);
		for (double x = pitch / 2; x < zmc.width; x += pitch) {
			double back = head - x;
			bool lit = back >= 0 && back < 6 * pitch;
			dm_cairo_dot(cr, x, 4.5, 4, back < pitch && lit ? zmc.dm_accent : zmc.dm_main,
				lit ? 1.0 - back / (6 * pitch) * 0.7 : 0.18, lit ? 0.6 : 0);
		}
		return;
	}
	uint32_t t = (now_ms() - zmc.busy_since) % 2600;
	zmc_accent(cr);
	for (int i = 0; i < 5; i++) {
		double p = ((double)t - i * 160) / 1700.0;
		if (p <= 0 || p >= 1) {
			continue;
		}
		double u = 2 * p - 1;
		double x = zmc.width * (0.5 + 0.5 * (0.25 * u + 0.75 * u * u * u));
		cairo_rectangle(cr, x - 1.5, 3, 3, 3);
		cairo_fill(cr);
	}
}

void zmc_busy(bool busy) {
	if (busy && !zmc.busy) {
		zmc.busy_since = now_ms();
	}
	zmc.busy = busy;
	present();
}

void zmc_picture(cairo_t *cr, cairo_surface_t *picture, double x, double y, double size) {
	int w = cairo_image_surface_get_width(picture), h = cairo_image_surface_get_height(picture);
	int side = w < h ? w : h;
	if (side <= 0) return;
	double ox = (w - side) / 2.0, oy = (h - side) / 2.0;
	if (dotmatrix()) {
		/* (the grid of the shapes around it: dm-wrap.c's) */
		double pitch = dm_wrap_pitch;
		cairo_surface_flush(picture);
		const unsigned char *data = cairo_image_surface_get_data(picture);
		int stride = cairo_image_surface_get_stride(picture);
		int cells = (int)floor(size / pitch);
		double k = (double)side / (cells > 0 ? cells : 1);
		double r = ((zmc.dm_main >> 16) & 255) / 255.0, g = ((zmc.dm_main >> 8) & 255) / 255.0, b = (zmc.dm_main & 255) / 255.0;
		dm_wrap_raw++;
		for (int row = 0; row < cells; row++) {
			const uint32_t *line = (const uint32_t *)(data + (size_t)(oy + (row + 0.5) * k) * stride);
			for (int col = 0; col < cells; col++) {
				uint32_t px = line[(int)(ox + (col + 0.5) * k)];
				double lum = (0.3 * ((px >> 16) & 255) + 0.59 * ((px >> 8) & 255) + 0.11 * (px & 255)) / 255.0;
				lum = 0.12 + 0.88 * lum;
				cairo_set_source_rgb(cr, r * lum, g * lum, b * lum);
				cairo_new_sub_path(cr);
				cairo_arc(cr, x + (col + 0.5) * pitch, y + (row + 0.5) * pitch, pitch * 0.36, 0, 2 * M_PI);
				cairo_fill(cr);
			}
		}
		dm_wrap_raw--;
		return;
	}
	cairo_save(cr);
	cairo_rectangle(cr, x, y, size, size);
	cairo_clip(cr);
	cairo_translate(cr, x, y);
	cairo_scale(cr, size / side, size / side);
	cairo_set_source_surface(cr, picture, -ox, -oy);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_paint(cr);
	cairo_restore(cr);
}

void zmc_set_rgb(cairo_t *cr, uint32_t color) {
	if (dotmatrix() && !dm_map_raw) {
		color = dm_palette_colour(color, zmc.dm_main, zmc.dm_accent);	/* the palette's two */
	}
	cairo_set_source_rgb(cr, ((color >> 16) & 0xff) / 255.0,
		((color >> 8) & 0xff) / 255.0, (color & 0xff) / 255.0);
}

/* A layout whose glyphs sit where the outlines say, not snapped to pixels.
 * Pages are drawn at half size while they turn and at full size at rest;
 * snapped, the same text landed a pixel or two apart in the two. */
/* One text layout for everything drawn, made once: a new layout, context and
 * set of font options for every line of every page was most of the time a
 * page took to draw. Each caller gets it with a reference of its own and
 * gives that back, as it would a new one. */
static PangoLayout *steady_layout(cairo_t *cr) {
	static PangoContext *context;
	static PangoLayout *layout;
	if (!context) {
		context = pango_font_map_create_context(pango_cairo_font_map_get_default());
		cairo_font_options_t *options = cairo_font_options_create();
		cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
		cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_NONE);
		pango_cairo_context_set_font_options(context, options);
		cairo_font_options_destroy(options);
		pango_context_set_round_glyph_positions(context, FALSE);
		layout = pango_layout_new(context);
	}
	pango_cairo_update_context(cr, context);
	pango_layout_context_changed(layout);
	/* as a new one would be */
	pango_layout_set_width(layout, -1);
	pango_layout_set_wrap(layout, PANGO_WRAP_WORD);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_NONE);
	pango_layout_set_alignment(layout, PANGO_ALIGN_LEFT);
	pango_layout_set_attributes(layout, NULL);
	return g_object_ref(layout);
}

/* A font by name and size, parsed once. */
static PangoFontDescription *font_at(const char *font, double size) {
	static struct { const char *font; double size; PangoFontDescription *desc; } known[32];
	static int n;
	for (int i = 0; i < n; i++) {
		if (known[i].size == size && (known[i].font == font || strcmp(known[i].font, font) == 0)) {
			return known[i].desc;
		}
	}
	PangoFontDescription *desc = pango_font_description_from_string(font);
	pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
	if (n < 32) {
		known[n].font = strdup(font);
		known[n].size = size;
		known[n++].desc = desc;
	}
	return desc;
}

double zmc_text(cairo_t *cr, const char *s, const char *font, double size,
		double x, double y, double wrap_width) {
	if (dotmatrix()) {
		return dm_type(cr, s, size, x, y, 0, 0, false, wrap_width);
	}
	PangoLayout *layout = steady_layout(cr);
	pango_layout_set_font_description(layout, font_at(font, size));
	pango_layout_set_text(layout, s, -1);
	if (wrap_width > 0) {
		pango_layout_set_width(layout, (int)(wrap_width * PANGO_SCALE));
		pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
	}
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, layout);
	int px_w, px_h;
	pango_layout_get_pixel_size(layout, &px_w, &px_h);
	g_object_unref(layout);
	return px_h;
}

/* One line of it, with an ellipsis where it would not fit in the width. */
void zmc_text_line(cairo_t *cr, const char *s, const char *font, double size, double x, double y, double width) {
	if (dotmatrix()) {
		dm_type(cr, s, size, x, y, width, 0, false, 0);
		return;
	}
	PangoLayout *layout = steady_layout(cr);
	pango_layout_set_font_description(layout, font_at(font, size));
	pango_layout_set_text(layout, s, -1);
	pango_layout_set_width(layout, (int)(width * PANGO_SCALE));
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, layout);
	g_object_unref(layout);
}

bool zmc_perflog(void) {
	static int on = -1;
	if (on < 0) {
		const char *v = getenv("ZTMETRO_PERFLOG");
		on = v && *v && *v != '0';
	}
	return on;
}

void zmc_add_hit(double x, double y, double w, double h, int action, int arg) {
	if (zmc.n_hits < MAX_HITS) {
		zmc.hits[zmc.n_hits++] = (struct zmc_hit){ x, y, w, h, action, arg, false };
	}
}

/*
 * The header every page shares. Metrics are measured off a screenshot of the
 * phone's settings hub and scaled to a 360 point wide screen: the small caps
 * line 14 points down, the page title in 48 point Semilight under it, the first
 * entry 108 points down. A pivot's title is followed by the next one in grey,
 * running off the edge.
 */
/* In landscape the header is ZMC_HEADER_H_LANDSCAPE tall and everything in it
 * comes down in proportion: the title 30 points (48 x 64 / 104), the caps line
 * 6 points down, the title 14, the first entry 68. */
static double title_size(void) {
	return landscape ? 30 : 48;
}

/* How wide a pivot title is, set in the title face. */
static int pivot_title_width(cairo_t *cr, const char *text) {
	if (dotmatrix()) {
		return (int)ceil(dm_type_width(text, title_size()));
	}
	PangoLayout *layout = steady_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(FONT_SEMILIGHT);
	pango_font_description_set_absolute_size(desc, title_size() * PANGO_SCALE);
	pango_layout_set_font_description(layout, desc);
	pango_layout_set_text(layout, text, -1);
	int w, h;
	pango_layout_get_pixel_size(layout, &w, &h);
	pango_font_description_free(desc);
	g_object_unref(layout);
	return w;
}

double zmc_pivot_next(cairo_t *cr, const char *title, const char *next, int action, int arg) {
	/* (portrait: the measured numbers; landscape: the same, scaled to its header) */
	double size = title_size(), tx = landscape ? MARGIN - 2 : MARGIN - 3, ty = landscape ? 14 : 24;
	double hit_h = HEADER_H - 14;
	if (dotmatrix() && !next) {
		/* the app's name small and dim, the page's title in the dot font */
		dm_cairo_text(cr, zmc.app->caps, MARGIN, landscape ? 4 : 12, 2.2, zmc.dm_main, DM_DIM_ALPHA, 0);
		double pitch = landscape ? 3.2 : 5;
		cairo_save(cr);
		cairo_rectangle(cr, 0, 0, zmc.width, HEADER_H);
		cairo_clip(cr);
		dm_cairo_text(cr, title, MARGIN, landscape ? 24 : 38, pitch, zmc.dm_main, 1, 0.7);
		cairo_restore(cr);
		zmc_add_hit(0, 0, zmc.width, hit_h, ZMC_ACT_BACK, 0);
		return HEADER_H + 4;
	}
	zmc_fg(cr);
	zmc_text(cr, zmc.app->caps, FONT_SEMIBOLD, 11.5, MARGIN, landscape ? 6 : 14, 0);
	zmc_text(cr, title, FONT_SEMILIGHT, size, tx, ty, 0);
	if (next) {
		int w = pivot_title_width(cr, title);
		cairo_set_source_rgb(cr, 0.38, 0.38, 0.38);
		zmc_text(cr, next, FONT_SEMILIGHT, size, tx + w + 16, ty, 0);
		/* The tabs go round: after the next title comes this one again, as it
		 * does while the tabs move. Drawn at rest too, or two short titles
		 * show a third one that was not there a moment ago, popping in at the
		 * edge as soon as a finger moves them. */
		zmc_text(cr, zmc.pivot_after ? zmc.pivot_after : title, FONT_SEMILIGHT, size,
			tx + w + 16 + pivot_title_width(cr, next) + 16, ty, 0);
		if (action) {
			/* the next tab, to its right edge of the screen: before the
			 * title's own hit, which would otherwise take the tap. It
			 * slides across, as a swipe would. */
			zmc_add_hit(MARGIN + w + 8, 0, zmc.width - (MARGIN + w + 8), hit_h, ZMC_ACT_PIVOT, arg);
			zmc.pivot_set = true;
			zmc.pivot_page = arg;
			zmc.pivot_next_dx = w + 16;
		}
	}
	zmc_add_hit(0, 0, zmc.width, hit_h, ZMC_ACT_BACK, 0);
	return HEADER_H + 4;
}

double zmc_pivot(cairo_t *cr, const char *title, const char *next) {
	return zmc_pivot_next(cr, title, next, 0, 0);
}

double zmc_header(cairo_t *cr, const char *title) {
	return zmc_pivot(cr, title, NULL);
}

/* A hub entry: a 25.5 point title, a 12 point grey line under it, 59 points
 * from one entry to the next, and nothing drawn between them. */
double zmc_entry(cairo_t *cr, double y, const char *title, const char *detail,
		int action, int arg) {
	zmc_fg(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 25.5, MARGIN, y, 0);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, detail, FONT_REGULAR, 12, MARGIN, y + 31, 0);
	zmc_add_hit(0, y - 2, zmc.width, 57, action, arg);
	return y + 59;
}

void zmc_toggle(cairo_t *cr, double x, double y, bool on) {
	if (dotmatrix()) {
		/* 11 x 5 dots: a rounded frame, and a 3 x 3 knob that sits right when on */
		double pitch = 54.0 / 11, ox = x + pitch / 2, oy = y + 24.0 / 2 - 2 * pitch;
		for (int r = 0; r < 5; r++) {
			for (int c = 0; c < 11; c++) {
				bool edge = r == 0 || r == 4 || c == 0 || c == 10, corner = (r == 0 || r == 4) && (c == 0 || c == 10);
				bool knob = r >= 1 && r <= 3 && (on ? c >= 7 && c <= 9 : c >= 1 && c <= 3);
				if (corner || (!edge && !knob)) {
					continue;
				}
				uint32_t col = knob && on ? zmc.dm_accent : zmc.dm_main;
				double a = knob ? 1 : on ? 1 : DM_DIM_ALPHA;
				dm_cairo_dot(cr, ox + c * pitch, oy + r * pitch, pitch, col, a, knob && on ? 0.7 : 0);
			}
		}
		return;
	}
	zmc_fg(cr);
	cairo_set_line_width(cr, 2);
	cairo_rectangle(cr, x + 1, y + 1, 52, 22);
	cairo_stroke(cr);
	if (on) {
		zmc_set_rgb(cr, zmc.accent);
	} else {
		cairo_set_source_rgb(cr, 0.2, 0.2, 0.2);
	}
	cairo_rectangle(cr, x + 4, y + 4, 46, 16);
	cairo_fill(cr);

	zmc_fg(cr);
	if (on) {
		cairo_rectangle(cr, x + 41, y - 1, 12, 26);
	} else {
		cairo_rectangle(cr, x + 1, y - 1, 12, 26);
	}
	cairo_fill(cr);
}

void zmc_slider(cairo_t *cr, double x, double y, double w, int percent, const char *caption,
		int action) {
	if (zmc.n_hits < MAX_HITS) {
		zmc.hits[zmc.n_hits++] = (struct zmc_hit){ x, y, w, 46, action, 0, true };
	}
	if (caption) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, caption, FONT_REGULAR, 13, x, y, 0);
	}
	char pct_str[16];
	snprintf(pct_str, sizeof(pct_str), "%d%%", percent);
	zmc_fg(cr);
	zmc_text(cr, pct_str, FONT_SEMIBOLD, 14, x + w - 42, y, 0);

	double track_y = y + 24;
	if (dotmatrix()) {
		/* a row of dots, lit to the value, with a three-dot knob */
		double pitch = 5;
		int n = (int)(w / pitch), lit = (int)lround(percent / 100.0 * (n - 1));
		for (int i = 0; i < n; i++) {
			bool on = i <= lit;
			dm_cairo_dot(cr, x + pitch / 2 + i * pitch, track_y + 2, pitch, zmc.dm_main, on ? 1 : DM_DIM_ALPHA, 0);
		}
		for (int k = -1; k <= 1; k++) {
			dm_cairo_dot(cr, x + pitch / 2 + lit * pitch, track_y + 2 + k * pitch, pitch, zmc.dm_accent, 1, 0.7);
		}
		return;
	}
	cairo_set_source_rgb(cr, 0.22, 0.22, 0.22);
	cairo_rectangle(cr, x, track_y, w, 4);
	cairo_fill(cr);

	double fill_w = w * (percent / 100.0);
	zmc_set_rgb(cr, zmc.accent);
	cairo_rectangle(cr, x, track_y, fill_w, 4);
	cairo_fill(cr);

	zmc_fg(cr);
	cairo_rectangle(cr, x + fill_w - 5, track_y - 7, 10, 18);
	cairo_fill(cr);
}

static void buffer_release(void *data, struct wl_buffer *wl_buffer) {
	struct zmc_buffer *buffer = data;
	buffer->busy = false;
}

static const struct wl_buffer_listener buffer_listener = { .release = buffer_release };

static struct zmc_buffer *buffer_get(int width, int height) {
	struct zmc_buffer *buffer = NULL;
	for (int i = 0; i < 2; i++) {
		if (!zmc.buffers[i].busy) {
			buffer = &zmc.buffers[i];
			break;
		}
	}
	if (!buffer) return NULL;
	if (buffer->wl_buffer && (buffer->width != width || buffer->height != height)) {
		wl_buffer_destroy(buffer->wl_buffer);
		munmap(buffer->data, buffer->size);
		buffer->wl_buffer = NULL;
	}
	if (!buffer->wl_buffer) {
		int stride = width * 4;
		buffer->size = (size_t)stride * height;
		int fd = memfd_create("ztsettings", MFD_CLOEXEC);
		if (fd < 0 || ftruncate(fd, (off_t)buffer->size) < 0) return NULL;
		buffer->data = mmap(NULL, buffer->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		struct wl_shm_pool *pool = wl_shm_create_pool(zmc.shm, fd, (int32_t)buffer->size);
		buffer->wl_buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride,
			WL_SHM_FORMAT_XRGB8888);
		wl_buffer_add_listener(buffer->wl_buffer, &buffer_listener, buffer);
		wl_shm_pool_destroy(pool);
		close(fd);
		buffer->width = width;
		buffer->height = height;
	}
	return buffer;
}

/* the app's step for each frame (zmc_on_frame), or none */
static void (*frame_hook)(void);

void zmc_on_frame(void (*step)(void)) {
	frame_hook = step;
	if (step) present();
}

static void frame_done(void *data, struct wl_callback *callback, uint32_t time) {
	wl_callback_destroy(callback);
	zmc.frame = NULL;
	if (getenv("ZTB_TIMELINE")) {
		struct timespec ts;
		clock_gettime(CLOCK_MONOTONIC, &ts);
		fprintf(stderr, "T done %.1f\n", ts.tv_sec * 1e3 + ts.tv_nsec / 1e6);
	}
	if (zmc.entrance && zmc.anim_active && (int32_t)(zmc.anim_start - now_ms()) > 0) {
		return;	/* the first black frame is enough until Start has left */
	}
	bool coasting = zmc.fling && !zmc.touching;
	if (coasting) {
		fling_step();
	}
	if (frame_hook) {
		frame_hook();	/* may end itself (zmc_on_frame(NULL)) */
	}
	double p = press_amount();
	bool tilting = p != zmc.press_to;
	if (zmc.picker_until && (int32_t)(zmc.picker_until - now_ms()) > 0 && !zmc.anim_active) {
		zmc.cache_stale = true;	/* a list picker is opening or closing: draw the page again */
		zmc.dirty = true;
	}
	if (zmc.dirty || frame_hook || zmc.anim_active || zmc.anim_from_surface || coasting || zmc.busy || tilting ||
			zmc.slide_active || zmc.spring) {
		present();
	}
}

static const struct wl_callback_listener frame_listener = { .done = frame_done };

/* One page drawn whole, at `scale` pixels per point. */
/* ---- a long list (zmc_list) --------------------------------------------------
 *
 * The page's cache holds what is above the list, and at the top of the list the
 * rows that fit on the first screen, so that everything that takes the cache as
 * a picture of the page at rest still can. Every other row is drawn when it
 * comes near the screen into one small texture, kept while it stays near, and
 * only moved after that. Pictures of the page scrolled (a page turn, a pivot)
 * are drawn fresh with just the rows in sight.
 */
#define LIST_SLOTS	24
#define LIST_HEADS	64
#define LIST_PAGES	32
static struct {
	bool active;
	struct zmc_list l;
	double top;
	int cache_rows;		/* rows drawn into the page's cache: the first ones */
	int heads[LIST_HEADS], n_heads;
} vl;
static double vl_window = -1;	/* drawing a picture of the page scrolled so far; -1: the cache */
static bool vl_skip;		/* a second pass, for the title only: no rows */
static double vl_saved[LIST_PAGES];	/* where each list was left, or is to be shown */
static double vl_mem_top, vl_mem_row;
static int vl_mem_count;
static uint64_t vl_heads_rev = 1;
static int vl_heads_count = -1;
static int vl_heads_mem[LIST_HEADS], vl_heads_n;
static bool vl_frozen;
static struct {
	int row;		/* -1: free */
	uint64_t rev;
	unsigned tex;
	cairo_surface_t *cpu;	/* without the GPU */
	unsigned used;
} vl_slot[LIST_SLOTS];
static bool vl_slots_set;
static int vl_slots_w, vl_slots_h, vl_slots_n, vl_used;
static cairo_surface_t *vl_scratch;
static int vl_last_r0;		/* which way the list is going */
static int vl_r0, vl_r1;	/* the rows in use this frame */
static double vl_pin_at;	/* the pinned head: where on the screen; */
static int vl_pin_row = -1;	/* and which row */

static void vl_begin(double window) {
	vl.active = false;
	vl_window = window;
}

/* the part of a head that is pinned, drawn straight into a picture */
static void vl_pin_where(double scroll) {
	vl_pin_row = -1;
	if (!vl.active || !vl.l.is_head || vl.n_heads == 0 || scroll <= 0) return;
	double h = vl.l.row_h;
	int at = (int)floor((scroll + HEADER_H - vl.top) / h);
	if (at < 0) return;
	int head = -1, next = -1;
	for (int i = 0; i < vl.n_heads; i++) {
		if (vl.heads[i] <= at) {
			head = vl.heads[i];
		} else {
			next = vl.heads[i];
			break;
		}
	}
	if (head < 0) return;
	double y = HEADER_H;
	if (next >= 0) {
		double ny = vl.top + next * h - scroll;
		if (ny - h < y) y = ny - h;
	}
	vl_pin_row = head;
	vl_pin_at = y;
}

static void vl_pin_cairo(cairo_t *cr, double scroll) {
	vl_pin_where(scroll);
	if (vl_pin_row < 0) return;
	cairo_save(cr);
	cairo_rectangle(cr, vl.l.pin_x, fmax(vl_pin_at + vl.l.pin_y, HEADER_H), vl.l.pin_w,
		vl.l.pin_h);
	cairo_clip(cr);
	zmc_bg(cr);
	cairo_paint(cr);
	cairo_translate(cr, 0, vl_pin_at);
	vl.l.draw_row(cr, vl_pin_row);
	cairo_restore(cr);
}

double zmc_list(cairo_t *cr, double y, const struct zmc_list *list) {
	vl.active = true;
	vl.l = *list;
	vl.top = y;
	vl_mem_top = y;
	vl_mem_row = list->row_h;
	vl_mem_count = list->count;
	if (vl_heads_rev != list->revision || vl_heads_count != list->count) {
		vl_heads_rev = list->revision;
		vl_heads_count = list->count;
		vl_heads_n = 0;
		for (int i = 0; i < list->count && list->is_head && vl_heads_n < LIST_HEADS; i++) {
			if (list->is_head(i)) vl_heads_mem[vl_heads_n++] = i;
		}
	}
	vl.n_heads = vl_heads_n;
	memcpy(vl.heads, vl_heads_mem, sizeof(vl.heads));
	int first = 0, last = -1;
	double h = list->row_h;
	if (vl_skip) {
		last = -1;
	} else if (vl_window >= 0) {
		first = (int)floor((vl_window + HEADER_H - y) / h);
		last = (int)floor((vl_window + zmc.height - y) / h);
		if (first < 0) first = 0;
		vl.cache_rows = 0;
	} else if (zmc.scroll == 0) {
		last = (int)floor((zmc.height - y) / h) - 1;
		vl.cache_rows = last + 1 > list->count ? list->count : last + 1 > 0 ? last + 1 : 0;
	} else {
		vl.cache_rows = 0;	/* only ever seen again by way of a scroll: rows are the textures' */
	}
	if (last >= list->count) last = list->count - 1;
	for (int r = first; r <= last; r++) {
		cairo_save(cr);
		cairo_translate(cr, 0, y + r * h);
		list->draw_row(cr, r);
		cairo_restore(cr);
	}
	if (vl_window > 0 && !vl_skip) {
		/* in a picture of it: the pin too, under whatever .render draws next */
		cairo_save(cr);
		cairo_translate(cr, 0, vl_window);
		vl_pin_cairo(cr, vl_window);
		cairo_restore(cr);
	}
	return y + list->count * h;
}

void zmc_list_show(int page, int row) {
	if (page < 0 || page >= LIST_PAGES) return;
	double at = vl_mem_top + row * vl_mem_row - HEADER_H;
	double max = vl_mem_top + vl_mem_count * vl_mem_row + 24 - zmc.height;
	vl_saved[page] = at < 0 ? 0 : at > max && max > 0 ? max : at;
	back_forget();
	if (page == zmc.page && !zmc.anim_active) {
		/* the page in front: there, at once (a letter tapped on the board over it) */
		zmc.scroll = vl_saved[page];
		zmc.fling = false;
		zmc.vel = 0;
	}
}

void zmc_list_freeze(bool freeze) {
	vl_frozen = freeze;
}

static void vl_slots_forget(void) {
	for (int i = 0; i < LIST_SLOTS; i++) {
		if (vl_slot[i].tex) zmg_row_free(vl_slot[i].tex);
		if (vl_slot[i].cpu) cairo_surface_destroy(vl_slot[i].cpu);
		memset(&vl_slot[i], 0, sizeof(vl_slot[i]));
		vl_slot[i].row = -1;
	}
	if (vl_scratch) cairo_surface_destroy(vl_scratch);
	vl_scratch = NULL;
	vl_slots_set = true;
}

/* ---- rows drawn ahead, on a thread ----------------------------------------
 *
 * Drawing a row takes up to 25 ms on a small core (a photo to decode, a name to
 * lay out), and a fling brings over a row a frame. So one thread draws the rows
 * about to arrive, while the frame only uploads what is ready (1.5 ms). Anything
 * that draws with the app's own drawing holds vl_lock: Pango's and the photo
 * cache's state are one thread's at a time. vl_q holds what the two share. */
#define VL_READY 6
static pthread_mutex_t vl_lock;
static pthread_mutex_t vl_q = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vl_wake = PTHREAD_COND_INITIALIZER;
static pthread_once_t vl_lock_once = PTHREAD_ONCE_INIT;
static int vl_drawing = -1;	/* the row on the thread right now */
static struct { int row; uint64_t rev; cairo_surface_t *surface; bool busy; } vl_ready[VL_READY];
static struct {
	bool started, set;
	struct zmc_list l;
	double top;
	int r0, r1, dir, scale, w, h;
	int have[LIST_SLOTS], n_have;
} vl_want;

static void vl_lock_init(void) {
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&vl_lock, &a);
	pthread_mutexattr_destroy(&a);
}

void zmc_list_lock(bool lock) {
	pthread_once(&vl_lock_once, vl_lock_init);
	if (lock) pthread_mutex_lock(&vl_lock);
	else pthread_mutex_unlock(&vl_lock);
}

/* the next row to draw ahead, and a free picture for it; caller holds vl_q */
static int vl_pick(int *row_out) {
	struct zmc_list *l = &vl_want.l;
	int free_at = -1;
	for (int i = 0; i < VL_READY; i++) {
		if (vl_ready[i].busy) continue;
		if (vl_ready[i].row < 0 || vl_ready[i].rev != l->revision ||
				(vl_want.dir > 0 && vl_ready[i].row <= vl_want.r1) ||
				(vl_want.dir < 0 && vl_ready[i].row >= vl_want.r0) ||
				vl_ready[i].row < vl_want.r0 - VL_READY || vl_ready[i].row > vl_want.r1 + VL_READY) {
			vl_ready[i].row = -1;
			free_at = i;
		}
	}
	if (free_at < 0) return -1;
	/* the way it is going, all of it first; only at rest the other way too */
	bool down = vl_want.dir >= 0;
	for (int pass = 0; pass < (vl_want.dir ? 1 : 2); pass++) {
		for (int k = 1; k <= VL_READY - (pass ? 4 : 0); k++) {
			int row = down != (pass == 1) ? vl_want.r1 + k : vl_want.r0 - k;
			if (row < 0 || row >= l->count) continue;
			bool known = false;
			for (int i = 0; i < VL_READY && !known; i++) {
				known = vl_ready[i].row == row && vl_ready[i].rev == l->revision;
			}
			for (int i = 0; i < vl_want.n_have && !known; i++) {
				known = vl_want.have[i] == row;
			}
			if (!known) {
				*row_out = row;
				return free_at;
			}
		}
	}
	return -1;
}

static void vl_paint_row(cairo_surface_t *target, const struct zmc_list *l, double top, int row, int scale) {
	cairo_t *cr = cairo_create(target);
	zmc_bg(cr);
	cairo_paint(cr);
	cairo_scale(cr, scale, scale);
	dm_wrap_origin_y = (top + row * l->row_h) * scale;
	l->draw_row(cr, row);
	dm_wrap_origin_y = 0;
	cairo_destroy(cr);
	cairo_surface_flush(target);
}

static void *vl_worker(void *unused) {
	(void)unused;
	pthread_mutex_lock(&vl_q);
	for (;;) {
		int row = -1, at = vl_want.set ? vl_pick(&row) : -1;
		if (at < 0) {
			pthread_cond_wait(&vl_wake, &vl_q);
			continue;
		}
		struct zmc_list l = vl_want.l;
		double top = vl_want.top;
		int scale = vl_want.scale, w = vl_want.w, h = vl_want.h;
		vl_ready[at].busy = true;
		vl_drawing = row;
		cairo_surface_t *target = vl_ready[at].surface;
		if (!target || cairo_image_surface_get_width(target) != w || cairo_image_surface_get_height(target) != h) {
			if (target) cairo_surface_destroy(target);
			target = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
			vl_ready[at].surface = target;
		}
		pthread_mutex_unlock(&vl_q);
		zmc_list_lock(true);
		/* (the app's rows may have changed since this was asked for) */
		if (row < vl.l.count && vl.l.revision == l.revision) {
			vl_paint_row(target, &l, top, row, scale);
		} else {
			row = -1;
		}
		zmc_list_lock(false);
		pthread_mutex_lock(&vl_q);
		if (row < 0) vl_want.set = false;	/* until the next frame says what is wanted */
		vl_ready[at].row = row;
		vl_ready[at].rev = l.revision;
		vl_ready[at].busy = false;
		vl_drawing = -1;
	}
	return NULL;
}

/* what the frame now shows, and so what to draw next */
static void vl_publish(int r0, int r1, int dir, int scale) {
	pthread_mutex_lock(&vl_q);
	if (!vl_want.started) {
		for (int i = 0; i < VL_READY; i++) vl_ready[i].row = -1;
		pthread_t thread;
		if (pthread_create(&thread, NULL, vl_worker, NULL) == 0) {
			pthread_detach(thread);
			vl_want.started = true;
		}
	}
	vl_want.set = true;
	vl_want.l = vl.l;
	vl_want.top = vl.top;
	vl_want.r0 = r0;
	vl_want.r1 = r1;
	vl_want.dir = dir;
	vl_want.scale = scale;
	vl_want.w = vl_slots_w;
	vl_want.h = vl_slots_h;
	vl_want.n_have = 0;
	for (int i = 0; i < vl_slots_n; i++) {
		if (vl_slot[i].row >= 0 && vl_slot[i].rev == vl.l.revision) vl_want.have[vl_want.n_have++] = vl_slot[i].row;
	}
	pthread_cond_signal(&vl_wake);
	pthread_mutex_unlock(&vl_q);
}

/* the texture (or picture) of a row, drawn now if it has none */
static int vl_get(int row, int scale) {
	int r0 = vl_r0, r1 = vl_r1;
	int w = zmc.width * scale, h = (int)ceil(vl.l.row_h * scale);
	if (!vl_slots_set || w != vl_slots_w || h != vl_slots_h) {
		vl_slots_forget();
		vl_slots_w = w;
		vl_slots_h = h;
		/* a screen of rows, and a little more either way */
		vl_slots_n = (int)ceil(zmc.height / vl.l.row_h) + 7;
		if (vl_slots_n > LIST_SLOTS) vl_slots_n = LIST_SLOTS;
	}
	int found = -1, victim = -1;
	long worst = -1;
	for (int i = 0; i < vl_slots_n; i++) {
		if (vl_slot[i].rev == vl.l.revision && vl_slot[i].row == row) {
			found = i;
			break;
		}
		long far;
		if (vl_slot[i].row < 0 || vl_slot[i].rev != vl.l.revision) {
			far = 1000000;
		} else if (vl_slot[i].row == vl_pin_row || (vl_slot[i].row >= r0 && vl_slot[i].row <= r1)) {
			far = -1;	/* in use this frame */
		} else {
			far = vl_slot[i].row < r0 ? r0 - vl_slot[i].row : vl_slot[i].row - r1;
		}
		if (far > worst) {
			worst = far;
			victim = i;
		}
	}
	if (found >= 0) {
		vl_slot[found].used = ++vl_used;
		return found;
	}
	if (victim < 0) return -1;
	bool gl = zmg_ready();
	cairo_surface_t *target;
	if (gl) {
		if (!vl_scratch) vl_scratch = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
		target = vl_scratch;
		if (!vl_slot[victim].tex) vl_slot[victim].tex = zmg_row_new(w, h);
	} else {
		if (!vl_slot[victim].cpu) vl_slot[victim].cpu = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
		target = vl_slot[victim].cpu;
	}
	/* ready on the thread's side? */
	cairo_surface_t *drawn = NULL;
	int ready_at = -1;
	pthread_mutex_lock(&vl_q);
	if (vl_drawing == row) {
		/* nearly there: cheaper to wait than to draw it twice */
		pthread_mutex_unlock(&vl_q);
		zmc_list_lock(true);
		zmc_list_lock(false);
		for (int spin = 0; spin < 50; spin++) {
			pthread_mutex_lock(&vl_q);
			if (vl_drawing != row) break;
			pthread_mutex_unlock(&vl_q);
			struct timespec nap = { 0, 100000 };
			nanosleep(&nap, NULL);
			if (spin == 49) pthread_mutex_lock(&vl_q);
		}
	}
	for (int i = 0; i < VL_READY; i++) {
		if (!vl_ready[i].busy && vl_ready[i].row == row && vl_ready[i].rev == vl.l.revision &&
				vl_ready[i].surface && cairo_image_surface_get_width(vl_ready[i].surface) == w &&
				cairo_image_surface_get_height(vl_ready[i].surface) == h) {
			ready_at = i;
			vl_ready[i].busy = true;
			drawn = vl_ready[i].surface;
			break;
		}
	}
	pthread_mutex_unlock(&vl_q);
	if (!drawn) {
		zmc_list_lock(true);
		vl_paint_row(target, &vl.l, vl.top, row, scale);
		zmc_list_lock(false);
		drawn = target;
	}
	if (gl) {
		zmg_row_upload(vl_slot[victim].tex, drawn);
	} else if (drawn != target) {
		/* no GPU: the two pictures change places */
		cairo_surface_t *old = vl_slot[victim].cpu;
		vl_slot[victim].cpu = drawn;
		vl_ready[ready_at].surface = old;
	}
	if (ready_at >= 0) {
		pthread_mutex_lock(&vl_q);
		vl_ready[ready_at].row = -1;
		vl_ready[ready_at].busy = false;
		if (vl_want.n_have < LIST_SLOTS) vl_want.have[vl_want.n_have++] = row;	/* it is a slot's now */
		pthread_cond_signal(&vl_wake);
		pthread_mutex_unlock(&vl_q);
	}
	vl_slot[victim].row = row;
	vl_slot[victim].rev = vl.l.revision;
	vl_slot[victim].used = ++vl_used;
	return victim;
}

/* a piece of a row (points, in the row) to the screen at sx, sy */
static void vl_blit(cairo_t *cr, int slot, double px, double py, double pw, double ph,
		double sx, double sy, int scale) {
	if (slot < 0) return;
	if (!cr) {
		struct zmg_vertex q[4] = { {sx,sy,0}, {sx+pw,sy,0}, {sx,sy+ph,0}, {sx+pw,sy+ph,0} };
		double W = vl_slots_w, H = vl_slots_h;
		zmg_row_draw(vl_slot[slot].tex, px * scale / W, py * scale / H,
			(px + pw) * scale / W, (py + ph) * scale / H, q, 1);
		return;
	}
	cairo_save(cr);
	cairo_rectangle(cr, sx * scale, sy * scale, pw * scale, ph * scale);
	cairo_clip(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, vl_slot[slot].cpu, (sx - px) * scale, lround((sy - py) * scale));
	cairo_paint(cr);
	cairo_restore(cr);
}

/* The list as it stands on the screen, and what is above it. cr NULL: the GPU.
 * The title goes over it afterwards. */
static void vl_draw(cairo_t *cr, int scale) {
	double off = zmc.scroll, s = scale, h = vl.l.row_h;
	double top = HEADER_H + (off < 0 ? -off : 0);
	double from = HEADER_H + (off > 0 ? off : 0);
	double end = from + zmc.height - top;
	double limit = vl.top + vl.cache_rows * h;
	if (from < limit) {
		double to = end < limit ? end : limit;
		if (!cr) {
			gpu_surface_rect(zmc.cache, 0, from * s, zmc.width * s, to * s,
				0, top, zmc.width, top + to - from, 1);
		} else {
			cairo_save(cr);
			cairo_rectangle(cr, 0, top * s, zmc.width * s, (to - from) * s);
			cairo_clip(cr);
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_surface(cr, zmc.cache, 0, -lround(off * s));
			cairo_paint(cr);
			cairo_restore(cr);
		}
	}
	int r0 = (int)floor((from - vl.top) / h), r1 = (int)floor((end - 0.001 - vl.top) / h);
	if (r0 < 0) r0 = 0;
	if (r1 >= vl.l.count) r1 = vl.l.count - 1;
	vl_r0 = r0;
	vl_r1 = r1;
	vl_pin_where(off);
	for (int r = r0 > vl.cache_rows ? r0 : vl.cache_rows; r <= r1; r++) {
		vl_blit(cr, vl_get(r, scale), 0, 0, zmc.width, h, 0, vl.top + r * h - off, scale);
	}
	if (vl_pin_row >= 0) {
		double y = vl_pin_at + vl.l.pin_y;
		vl_blit(cr, vl_get(vl_pin_row, scale), vl.l.pin_x, vl.l.pin_y, vl.l.pin_w, vl.l.pin_h,
			vl.l.pin_x, y, scale);
	}
	/* (a list at rest looks both ways, once the finger is off it and it has stopped) */
	vl_publish(r0, r1, r0 > vl_last_r0 ? 1 : r0 < vl_last_r0 ? -1 :
		(zmc.fling || zmc.touching ? vl_want.dir : 0), scale);
	vl_last_r0 = r0;
}

/* the row under a point of the page, the pinned head over all */
static bool vl_hit(double x, double y, double cy, struct zmc_hit *out) {
	if (!vl.active || vl_frozen || y < HEADER_H) return false;
	double h = vl.l.row_h;
	int row;
	bool pinned = false;
	vl_pin_where(zmc.scroll);
	if (vl_pin_row >= 0 && x >= vl.l.pin_x && x < vl.l.pin_x + vl.l.pin_w &&
			y >= vl_pin_at + vl.l.pin_y && y < vl_pin_at + vl.l.pin_y + vl.l.pin_h) {
		row = vl_pin_row;
		pinned = true;
	} else {
		if (cy < vl.top) return false;
		row = (int)floor((cy - vl.top) / h);
		if (row >= vl.l.count) return false;
	}
	struct zmc_hit hit = {0};
	double ly = pinned ? vl.l.pin_y + vl.l.pin_h / 2 : cy - vl.top - row * h;
	if (!vl.l.row_hit || !vl.l.row_hit(row, x, ly, &hit)) {
		if (!pinned) return false;
		memset(out, 0, sizeof(*out));	/* the square is over what is under it, and answers nothing */
		out->action = 0;
		return true;
	}
	hit.y += vl.top + row * h;
	if (pinned) hit.w = hit.h = 0;	/* no tilt for what is only a window on the row */
	*out = hit;
	return true;
}

static void cache_ensure(int scale);

/* The page in front as it is on the screen, at `scale`, from the full-size
 * drawing scrolling already uses: a few milliseconds, where drawing the page
 * again took a good part of a second. */
static cairo_surface_t *cache_snapshot(int scale) {
	if (vl.active && !vl_frozen && (zmc.scroll != 0 || vl.cache_rows == 0)) {
		struct zmc_rowset rows;
		double next_dx;
		return pivot_snapshot(zmc.page, zmc.scroll, scale, &rows, &next_dx);
	}
	cache_ensure(zmc.scale);
	cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24,
		zmc.width * scale, zmc.height * scale);
	cairo_t *cr = cairo_create(surface);
	zmc_bg(cr);
	cairo_paint(cr);
	double k = (double)scale / zmc.scale, zs = zmc.scale;
	cairo_scale(cr, k, k);
	double top = HEADER_H * zs + (zmc.scroll < 0 ? -zmc.scroll * zs : 0);
	cairo_save(cr);
	cairo_rectangle(cr, 0, top, zmc.width * zs, zmc.height * zs - top);
	cairo_clip(cr);
	cairo_set_source_surface(cr, zmc.cache, 0, -lround(zmc.scroll * zs));
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_paint(cr);
	cairo_restore(cr);
	cairo_rectangle(cr, 0, 0, zmc.width * zs, HEADER_H * zs);
	cairo_clip(cr);
	cairo_set_source_surface(cr, zmc.cache, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_paint(cr);
	cairo_destroy(cr);
	return surface;
}

static cairo_surface_t *page_snapshot(int page, double scroll, int scale) {
	zmc_list_lock(true);
	vl_begin(scroll > 0 ? scroll : 0);
	cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24,
		zmc.width * scale, zmc.height * scale);
	cairo_t *cr = cairo_create(surface);
	cairo_scale(cr, scale, scale);
	zmc_bg(cr);
	cairo_paint(cr);
	if (scroll != 0) {
		/* the list where it was scrolled to, the title over it */
		cairo_save(cr);
		double top = HEADER_H + (scroll < 0 ? -scroll : 0);
		cairo_rectangle(cr, 0, top, zmc.width, zmc.height - top);
		cairo_clip(cr);
		cairo_translate(cr, 0, -scroll);
		zmc.app->render(cr, page);
		cairo_restore(cr);
		cairo_rectangle(cr, 0, 0, zmc.width, HEADER_H);
		cairo_clip(cr);
		zmc_bg(cr);
		cairo_paint(cr);
		vl_skip = true;
	}
	zmc.n_hits = 0;
	zmc.app->render(cr, page);
	vl_skip = false;
	cairo_destroy(cr);
	zmc_list_lock(false);
	return surface;
}

/* A strip of `source` between two heights, turned by `degrees` round the left
 * edge (positive: its right-hand side away from the viewer) and faded, seen in
 * perspective from in front of the strip's middle, at the shell's depth.
 * Cairo has no perspective, so the strip is drawn as narrow vertical slices,
 * each placed and scaled for its own depth: the far end grows when it comes
 * toward the viewer and shrinks when it goes away. Coordinates in points. */
#define SLICES	16
static void turned_strip_motion(cairo_t *cr, cairo_surface_t *source, double y0, double y1,
		double degrees, double alpha, double dx, double depth) {
	if (alpha <= 0.01) {
		return;
	}
	if (dotmatrix() && (fabs(degrees) >= 0.05 || alpha < 1)) {
		/* no turn in this style: the row lights up, or goes out, dot by dot,
		 * on the turn's clock */
		double reveal = alpha * (1 - fmin(1, fabs(degrees) / TURN_IN_DEG));
		if (reveal <= 0.001) return;
		degrees = 0;
		if (!cr) {
			zmg_reveal = (float)reveal;
			double w = zmc.width;
			struct zmg_vertex q[4] = { {dx,y0,depth}, {dx+w,y0,depth}, {dx,y1,depth}, {dx+w,y1,depth} };
			zmg_surface(source, source == zmc.cache ? cache_gen : 0,
				0, y0 * ANIM_SCALE, w * ANIM_SCALE, y1 * ANIM_SCALE, q, 1);
			zmg_reveal = 1;
			return;
		}
		alpha = reveal;		/* (no dots without the GPU: a fade) */
	}
	if (!cr) {
		double a = degrees * M_PI / 180.0, w = zmc.width;
		struct zmg_vertex q[4] = {
			{dx,y0,depth}, {dx+w*cos(a),y0,depth-w*sin(a)},
			{dx,y1,depth}, {dx+w*cos(a),y1,depth-w*sin(a)}
		};
		zmg_surface(source, source == zmc.cache ? cache_gen : 0,
			0, y0 * ANIM_SCALE, w * ANIM_SCALE, y1 * ANIM_SCALE, q, alpha);
		return;
	}
	if (fabs(degrees) < 0.05 && fabs(dx) < 0.01 && fabs(depth) < 0.01) {
		cairo_save(cr);
		cairo_rectangle(cr, 0, y0 * ANIM_SCALE, zmc.width * ANIM_SCALE, (y1 - y0) * ANIM_SCALE);
		cairo_clip(cr);
		cairo_set_source_surface(cr, source, 0, 0);
		if (alpha >= 1) {
			/* at rest: a straight copy, which is most rows of most frames */
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_paint(cr);
		} else {
			cairo_paint_with_alpha(cr, alpha);
		}
		cairo_restore(cr);
		return;
	}
	double a = degrees * M_PI / 180.0, w = zmc.width, cx = w / 2, cy = (y0 + y1) / 2;
	double d = (zmc.height / 2.0) / tan(DEPTH_FOV_DEG * M_PI / 360.0);
	for (int k = 0; k < SLICES; k++) {
		double x0 = w * k / SLICES, x1 = w * (k + 1) / SLICES, xm = (x0 + x1) / 2;
		/* where x lands: turned, then seen from d in front of the middle */
		double s0 = d / (d - depth + x0 * sin(a));
		double s1 = d / (d - depth + x1 * sin(a));
		double sm = d / (d - depth + xm * sin(a));
		double px0 = cx + (x0 * cos(a) + dx - cx) * s0;
		double px1 = cx + (x1 * cos(a) + dx - cx) * s1;
		if (px1 - px0 < 0.05 || sm <= 0) {
			continue;	/* edge on */
		}
		double kx = (px1 - px0) / (x1 - x0);
		cairo_save(cr);
		cairo_rectangle(cr, floor(px0 * ANIM_SCALE), (cy - (cy - y0) * sm) * ANIM_SCALE,
			ceil(px1 * ANIM_SCALE) - floor(px0 * ANIM_SCALE), (y1 - y0) * sm * ANIM_SCALE);
		cairo_clip(cr);
		cairo_translate(cr, (px0 - x0 * kx) * ANIM_SCALE, cy * (1 - sm) * ANIM_SCALE);
		cairo_scale(cr, kx, sm);
		cairo_set_source_surface(cr, source, 0, 0);
		cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
		cairo_paint_with_alpha(cr, alpha);
		cairo_restore(cr);
	}
}

static void turned_strip(cairo_t *cr, cairo_surface_t *source, double y0, double y1,
		double degrees, double alpha) {
	turned_strip_motion(cr, source, y0, y1, degrees, alpha, 0, 0);
}

static double clamp01(double v) {
	return v < 0 ? 0 : v > 1 ? 1 : v;
}

static uint32_t rows_duration(const struct rowset *set, uint32_t row_ms) {
	int last = 0;
	for (int i = 0; i < set->n; i++) {
		last = set->rows[i].order > last ? set->rows[i].order : last;
	}
	return set->n ? last * ROW_STAGGER_MS + row_ms : 0;
}

/* The tapped row while it waits its turn to leave (it goes last): drawn as
 * it is pressed, so its release goes on, on its Log(10) curve, as a Start
 * tile's does while the others turn; it was drawn flat, the press cut off */
static void pressed_strip(cairo_t *cr, cairo_surface_t *source, double y0, double y1, double k) {
	double w = zmc.width, cx = w / 2, cy = (y0 + y1) / 2;
	double ax = cx - cx * k, bx = cx + (w - cx) * k, ay = cy - (cy - y0) * k, by = cy + (y1 - cy) * k;
	if (!cr) {
		struct zmg_vertex q[4] = { {ax, ay, 0}, {bx, ay, 0}, {ax, by, 0}, {bx, by, 0} };
		zmg_surface(source, source == zmc.cache ? cache_gen : 0,
			0, y0 * ANIM_SCALE, w * ANIM_SCALE, y1 * ANIM_SCALE, q, 1);
		return;
	}
	cairo_save(cr);
	cairo_rectangle(cr, ax * ANIM_SCALE, ay * ANIM_SCALE, (bx - ax) * ANIM_SCALE, (by - ay) * ANIM_SCALE);
	cairo_clip(cr);
	cairo_translate(cr, cx * ANIM_SCALE, cy * ANIM_SCALE);
	cairo_scale(cr, k, k);
	cairo_translate(cr, -cx * ANIM_SCALE, -cy * ANIM_SCALE);
	cairo_set_source_surface(cr, source, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
}

/* One frame of a page change, at `ms` since it began: the old page's rows
 * going, a moment of black, the new page's rows coming. */
static void draw_turnstile(cairo_t *cr, uint32_t ms) {
	uint32_t out_ms = zmc.anim_from_surface ? rows_duration(&zmc.out_rows, ROW_OUT_MS) : 0;
	uint32_t in_start = out_ms + (zmc.anim_from_surface && zmc.anim_to_surface ? GAP_MS : 0);
	if (zmc.anim_from_surface && ms < out_ms) {
		for (int i = 0; i < zmc.out_rows.n; i++) {
			double t = clamp01(((double)ms - zmc.out_rows.rows[i].order * ROW_STAGGER_MS) / ROW_OUT_MS);
			double p = i == out_tapped && t <= 0 ? press_amount() : 0;
			if (p > 0.001) {
				double rx, ry, sink = press_geometry(zmc.pressed.w, zmc.pressed.h, &rx, &ry);
				pressed_strip(cr, zmc.anim_from_surface, zmc.out_rows.rows[i].y0,
					zmc.out_rows.rows[i].y1, 1.0 - sink * p);
				continue;
			}
			double e = t * t;	/* gathering speed as it goes */
			/* solid while it turns, gone only at the end (as on the Lumia) */
			double alpha = e < 0.7 ? 1 : (1 - e) / 0.3;
			turned_strip(cr, zmc.anim_from_surface, zmc.out_rows.rows[i].y0,
				zmc.out_rows.rows[i].y1, (zmc.anim_back ? TURN_OUT_DEG : -TURN_OUT_DEG) * e, alpha);
		}
	}
	if (zmc.anim_to_surface && ms >= in_start) {
		for (int i = 0; i < zmc.in_rows.n; i++) {
			bool title = zmc.in_rows.rows[i].y0 < 1;
			double t, e;
			if (zmc.entrance) {
				double life = (title ? ENTER_TITLE_MS : ENTER_ROW_MS) * zmc.entrance_rate;
				t = clamp01(((double)(ms - in_start) -
					zmc.in_rows.rows[i].order * ENTER_STAGGER_MS * zmc.entrance_rate) / life);
				if (t <= 0) {
					continue;
				}
				/* Same fitted angle, depth, travel and shading as Start's tiles. */
				double angle, depth, travel, alpha;
				double eye = (zmc.height / 2.0) / tan(DEPTH_FOV_DEG * M_PI / 360.0);
				zmr_entrance(t, eye, &angle, &depth, &travel, &alpha);
				turned_strip_motion(cr, zmc.anim_to_surface, zmc.in_rows.rows[i].y0,
					zmc.in_rows.rows[i].y1, angle, alpha, travel, depth);
				continue;
			} else {
				t = clamp01(((double)(ms - in_start) -
					zmc.in_rows.rows[i].order * ROW_STAGGER_MS) / ROW_IN_MS);
				e = 1 - (1 - t) * (1 - t) * (1 - t);	/* settling as it lands */
			}
			if (t <= 0) {
				continue;	/* not set off yet */
			}
			double alpha = e > 0.3 ? 1 : e / 0.3;	/* solid for most of the turn */
			turned_strip(cr, zmc.anim_to_surface, zmc.in_rows.rows[i].y0,
				zmc.in_rows.rows[i].y1, TURN_IN_DEG * (1 - e), alpha);
		}
	}
}

/* The cache's pixels: in memory the shell can be handed (when there is a
 * shell), so that the list's surface can show them without a copy made here. */
static cairo_surface_t *cache_create(int w, int h) {
	if (cache_shm.buffer) {
		wl_buffer_destroy(cache_shm.buffer);
		munmap(cache_shm.data, cache_shm.size);
		cache_shm.buffer = NULL;
		cache_shm.data = NULL;
	}
	if (zmc.shm && list_surface) {
		size_t size = (size_t)w * 4 * h;
		int fd = memfd_create("zmc-page", MFD_CLOEXEC);
		void *data = fd >= 0 && ftruncate(fd, (off_t)size) == 0 ?
			mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
		if (data != MAP_FAILED) {
			struct wl_shm_pool *pool = wl_shm_create_pool(zmc.shm, fd, (int32_t)size);
			cache_shm.buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
			wl_shm_pool_destroy(pool);
			cache_shm.data = data;
			cache_shm.size = size;
			close(fd);
			return cairo_image_surface_create_for_data(data, CAIRO_FORMAT_RGB24, w, h, w * 4);
		}
		if (fd >= 0) {
			close(fd);
		}
	}
	return cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
}

/* The page as it is now, whole and at full size, to be moved about under the
 * finger without being drawn again. */
static void cache_ensure(int scale) {
	if (zmc.cache && !zmc.cache_stale &&
			cairo_image_surface_get_width(zmc.cache) == zmc.width * scale) {
		return;
	}
	int h = zmc.cache ? cairo_image_surface_get_height(zmc.cache) : zmc.height * scale;
	uint32_t began = now_ms();
	double held_at = zmc.scroll > 0 ? zmc.scroll : 0;
	zmc_list_lock(true);
	for (int pass = 0; pass < 2; pass++) {
		if (!zmc.cache || cairo_image_surface_get_height(zmc.cache) != h ||
				cairo_image_surface_get_width(zmc.cache) != zmc.width * scale) {
			if (zmc.cache) {
				cairo_surface_destroy(zmc.cache);
			}
			zmc.cache = cache_create(zmc.width * scale, h);
		}
		cairo_t *cr = cairo_create(zmc.cache);
		zmc_bg(cr);
		cairo_paint(cr);
		cairo_scale(cr, scale, scale);
		vl_begin(vl_frozen ? held_at : -1);
		if (vl_frozen) {
			/* a picture of the list where it stands, with what lies over it,
			 * and the title in its own place */
			cairo_save(cr);
			cairo_rectangle(cr, 0, HEADER_H, zmc.width, zmc.height - HEADER_H);
			cairo_clip(cr);
			cairo_translate(cr, 0, -held_at);
			zmc.n_hits = 0;
			zmc.pivot_set = false;
			zmc.app->render(cr, zmc.page);
			cairo_restore(cr);
			cairo_rectangle(cr, 0, 0, zmc.width, HEADER_H);
			cairo_clip(cr);
			vl_skip = true;
		}
		zmc.n_hits = 0;
		zmc.pivot_set = false;
		zmc.content_h = zmc.app->render(cr, zmc.page);
		vl_skip = false;
		if (vl.active) {
			if (!vl_frozen && zmc.scroll > scroll_max() && !zmc.touching && !zmc.fling) {
				zmc.scroll = scroll_max();	/* fewer people than when it was left */
			}
		}
		if (scroll_to_end) {
			scroll_to_end = false;
			zmc.scroll = scroll_max();
			zmc.vel = 0;
			zmc.fling = false;
		}
		cairo_destroy(cr);
		int need = (int)ceil((zmc.content_h > zmc.height && !vl.active ? zmc.content_h : zmc.height) * scale);
		if (need <= h) {
			break;
		}
		h = need;	/* longer than what we had: once more, with room */
	}
	if (resize_clamp) {
		/* a new size: any page may now be shorter than where it was scrolled
		 * to (above, only a long list is), or have been pulled past an end.
		 * A list under a menu stays where the menu's picture has it. */
		resize_clamp = false;
		if (!vl_frozen) {
			double max = scroll_max();
			zmc.scroll = zmc.scroll > max ? max : zmc.scroll < 0 ? 0 : zmc.scroll;
		}
	}
	zmc_list_lock(false);
	zmc.cache_stale = false;
	cache_gen++;
	/* into the session log: a page drawn again that cost a frame or more */
	uint32_t took = now_ms() - began;
	if (took >= 16) {
		if (zmc_perflog()) fprintf(stderr, "%s: page %d drawn in %u ms (%dx%d px)\n", zmc.app->app_id, zmc.page, took,
			cairo_image_surface_get_width(zmc.cache), cairo_image_surface_get_height(zmc.cache));
	}
}


/* Something on the page changed. */
void zmc_scroll_end(void) {
	scroll_to_end = true;
	zmc_redraw();
}

void zmc_redraw(void) {
	zmc.cache_stale = true;
	/* Out of the front, nothing is drawn: no one sees it, and apps that tick
	 * in the background (Power Management's every second, Settings' pages)
	 * kept a core busy redrawing for nobody (ztpower 0.7-0.9 of a core,
	 * 2026-10-26). Coming back to the front commits a fresh buffer anyway
	 * (xdg_toplevel_configure). An app never yet in front still draws: its
	 * first buffer maps the window. */
	if (toplevel_ever_active && !toplevel_active)
		return;
	back_forget();
	if (!zmc.slide_active && !zmc.swiping && !zmc.spring) {
		pivot_forget();	/* drawn again when idle */
	}
	present();
}

/* ---- the tilt effect -------------------------------------------------------
 *
 * What the finger is on sinks back a little as it touches, the side under
 * the finger furthest, and springs back when it lifts or starts to scroll.
 * In 2D that is a small shrink anchored on the far side from the finger. */
#define PRESS_IN_MS	ZMC_TILT_IN_MS
#define PRESS_OUT_MS	ZMC_TILT_OUT_MS

/* As the shell's tiles (Windows Phone's tilt): in, linearly; out on WP's
 * Log(10) curve, fast and then slower and slower, and only once the dip has
 * gone all the way, so that a quick tap still shows a whole press. */
static double press_in_from;
static uint32_t press_in_start;

static double press_amount(void) {
	uint32_t now = now_ms();
	if (zmc.press_to < zmc.press_from && (int32_t)(now - zmc.press_start) < 0) {
		/* lifted, but the dip is still on its way down */
		double t = clamp01((double)(now - press_in_start) / PRESS_IN_MS);
		return press_in_from + (1.0 - press_in_from) * t;
	}
	if (zmc.press_to >= zmc.press_from) {
		double t = clamp01((double)(now - zmc.press_start) / PRESS_IN_MS);
		return zmc.press_from + (zmc.press_to - zmc.press_from) * t;
	}
	double t = clamp01((double)(now - zmc.press_start) / PRESS_OUT_MS);
	t = (1.0 - pow(0.1, t)) / 0.9;	/* Log(10) = (b^t - 1)/(b - 1), b = 1/10 */
	return zmc.press_from + (zmc.press_to - zmc.press_from) * t;
}

static void press_set(double to) {
	uint32_t now = now_ms();
	if (to > 0) {
		press_in_from = press_amount();
		press_in_start = now;
		zmc.press_from = press_in_from;
		zmc.press_start = now;
	} else if (zmc.press_to > 0 && (int32_t)(now - (zmc.press_start + PRESS_IN_MS)) < 0) {
		/* back up from the bottom, once there */
		zmc.press_from = 1.0;
		zmc.press_start = zmc.press_start + PRESS_IN_MS;
	} else {
		zmc.press_from = press_amount();
		zmc.press_start = now;
	}
	zmc.press_to = to;
	present();
}

/* the hit under a point of the screen, sliders excepted */
static bool hit_at(double x, double y, struct zmc_hit *out) {
	double cy = page_y(y);
	for (int i = 0; i < zmc.n_hits; i++) {
		struct zmc_hit *h = &zmc.hits[i];
		if (!h->slider && x >= h->x && x < h->x + h->w && cy >= h->y && cy < h->y + h->h) {
			*out = *h;
			return true;
		}
	}
	return vl_hit(x, y, cy, out) && out->w > 0;
}

/* The thing under the finger leans toward it, as a tile on Start does: it
 * turns about its own middle so that the touched point sinks and the far side
 * rises, and the whole of it drops back a little. Cairo has no perspective,
 * so it is drawn as a grid of small cells, each one placed where its corners
 * fall when seen from in front of the thing's middle at the shell's depth. */
#define PRESS_NX	12
#define PRESS_NY	4
/* Windows Phone's magnetic tilt, as the shell's Start tiles have it: the lean
 * grows with how far off the middle the finger is, (|nx| + |ny|) of a quarter
 * of a radian, toward the finger; lean and sink both fade out PRESS_RANGE
 * points from the middle; a press at the middle sinks to 88% of its size.
 * w and h in points; rx, ry in radians; returns how much smaller it gets. */
#define PRESS_RANGE	188.0	/* WP's 250 px threshold, at 480 px across */
#define PRESS_SINK	0.12	/* shrinks to 88%, as the shell's tiles (a scale, not depth: the
				 * GPU's projection made a depth sink of the same size all but invisible) */
static double press_geometry(double w, double h, double *rx, double *ry) {
	double nx = zmc.press_fx - 0.5, ny = zmc.press_fy - 0.5;
	double dist = hypot(nx * w, ny * h), len = hypot(nx, ny);
	double fall = dist < PRESS_RANGE ? 1.0 - dist / PRESS_RANGE : 0.0;
	/* a row as wide as the screen is pressed far from its middle in points
	 * but not for its size: fading only by points left it a 5% sink and a
	 * 2-degree lean (recorded beside a tile); fade by its own size too, and
	 * take whichever leaves more */
	double fall_own = 1.0 - len / M_SQRT1_2;
	if (fall_own > fall) fall = fall_own;
	double ang = 0.25 * (fabs(nx) + fabs(ny)) * fall;
	*ry = len > 1e-6 ? ang * nx / len : 0;
	*rx = len > 1e-6 ? ang * ny / len : 0;
	return PRESS_SINK * fall;
}

/* What lies behind the thing pressed, to clear its place with as it sinks. In
 * light, the page's own colour just outside its top left corner, so that a tile
 * on a surface of its own (the call screen's dark) leaves no frame of the
 * theme's white round it; in dark and DotMatrix the background, as it always
 * was. x, y: the corner in the cache, points. */
static uint32_t press_behind(double x, double y) {
	uint32_t c = zmc_bg_color();
	if (zmc.theme != ZMC_THEME_LIGHT || dotmatrix() || !zmc.cache) {
		return c;
	}
	int cw = cairo_image_surface_get_width(zmc.cache), ch = cairo_image_surface_get_height(zmc.cache);
	double k = (double)cw / zmc.width;
	int px = (int)floor(x * k) - 1, py = (int)floor(y * k) - 1;
	if (px < 0) px = 0;
	if (py < 0) py = 0;
	if (px >= cw || py >= ch) {
		return c;
	}
	cairo_surface_flush(zmc.cache);
	const unsigned char *data = cairo_image_surface_get_data(zmc.cache);
	if (!data) {
		return c;
	}
	return *(const uint32_t *)(data + (size_t)py * cairo_image_surface_get_stride(zmc.cache) + (size_t)px * 4) & 0xffffff;
}

static void draw_press(cairo_t *cr, int scale) {
	double p = press_amount();
	if (p <= 0.001) {
		return;
	}
	if (!cr) {
		struct zmc_hit *hit = &zmc.pressed;
		double w = hit->w, h = hit->h, x = hit->x, y = hit->y - zmc.scroll;
		if (w <= 0 || h <= 0) return;
		double rx, ry, sink = press_geometry(w, h, &rx, &ry);
		rx *= p; ry *= p;
		double k = 1.0 - sink * p;
		struct zmg_vertex q[4];
		for (int i = 0; i < 4; i++) {
			double X = ((i & 1) ? 0.5 : -0.5) * w * k;
			double Y = ((i & 2) ? 0.5 : -0.5) * h * k;
			q[i] = (struct zmg_vertex){ x+w/2+X*cos(ry), y+h/2+Y*cos(rx),
				-X*sin(ry)-Y*sin(rx) };
		}
		zmg_clip(0, HEADER_H, zmc.width, zmc.height - HEADER_H);
		bool own_row = vl.active && !vl_frozen && hit->y >= vl.top + vl.cache_rows * vl.l.row_h;
		uint32_t behind = own_row ? zmc_bg_color() :
			press_behind(x, hit->y - (vl.active && vl_frozen ? zmc.scroll : 0));
		zmg_rect(x, y, w, h, ((behind >> 16) & 0xff) / 255.0f, ((behind >> 8) & 0xff) / 255.0f,
			(behind & 0xff) / 255.0f);
		if (vl.active && !vl_frozen && hit->y >= vl.top + vl.cache_rows * vl.l.row_h) {
			/* a row of a long list: from its own texture */
			int r = (int)floor((hit->y + 0.01 - vl.top) / vl.l.row_h), slot = vl_get(r, scale);
			double ry = hit->y - (vl.top + r * vl.l.row_h);
			if (slot >= 0) {
				zmg_row_draw(vl_slot[slot].tex, x * scale / (double)vl_slots_w,
					ry * scale / (double)vl_slots_h, (x + w) * scale / (double)vl_slots_w,
					(ry + h) * scale / (double)vl_slots_h, q, 1);
			}
		} else {
			double from = hit->y - (vl.active && vl_frozen ? zmc.scroll : 0);
			zmg_surface(zmc.cache, cache_gen, x*scale, from*scale,
				(x+w)*scale, (from+h)*scale, q, 1);
		}
		zmg_clip(0, 0, zmc.width, zmc.height);
		return;
	}
	struct zmc_hit *h = &zmc.pressed;
	double off = zmc.scroll;
	double x = h->x * scale, y = (h->y - off) * scale, w = h->w * scale, hh = h->h * scale;
	double top = HEADER_H * scale;
	double eye = (zmc.height * scale / 2.0) / tan(DEPTH_FOV_DEG * M_PI / 360.0);
	/* The lean and sink: press_geometry (WP's magnetic tilt). Positive
	 * about the vertical carries the right-hand side away, about the
	 * horizontal the bottom. */
	double rx, ry, sink = press_geometry(h->w, h->h, &rx, &ry);
	rx *= p; ry *= p;
	double k = 1.0 - sink * p, z0 = 0;
	double cx = x + w / 2, cy = y + hh / 2;
	double gx[PRESS_NX + 1][PRESS_NY + 1], gy[PRESS_NX + 1][PRESS_NY + 1];
	for (int i = 0; i <= PRESS_NX; i++) {
		for (int j = 0; j <= PRESS_NY; j++) {
			double X = ((double)i / PRESS_NX - 0.5) * w * k, Y = ((double)j / PRESS_NY - 0.5) * hh * k;
			double Z = z0 - X * sin(ry) - Y * sin(rx);
			double s = eye / (eye - Z);
			gx[i][j] = cx + X * cos(ry) * s;
			gy[i][j] = cy + Y * cos(rx) * s;
		}
	}
	cairo_save(cr);
	cairo_reset_clip(cr);
	cairo_identity_matrix(cr);
	cairo_rectangle(cr, 0, top, zmc.width * scale, zmc.height * scale - top);
	cairo_clip(cr);
	/* black where it was (it only ever gets smaller), then the cells */
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	uint32_t behind = vl.active && !vl_frozen && h->y >= vl.top + vl.cache_rows * vl.l.row_h ?
		zmc_bg_color() : press_behind(h->x, h->y - (vl.active && vl_frozen ? off : 0));
	cairo_set_source_rgb(cr, ((behind >> 16) & 0xff) / 255.0, ((behind >> 8) & 0xff) / 255.0,
		(behind & 0xff) / 255.0);
	cairo_rectangle(cr, x, y, w, hh);
	cairo_fill(cr);
	cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
	double sw = w / PRESS_NX, sh = hh / PRESS_NY, src_y = lround(off * scale);
	for (int i = 0; i < PRESS_NX; i++) {
		for (int j = 0; j < PRESS_NY; j++) {
			double x00 = gx[i][j], y00 = gy[i][j], x10 = gx[i + 1][j], y10 = gy[i + 1][j];
			double x01 = gx[i][j + 1], y01 = gy[i][j + 1], x11 = gx[i + 1][j + 1], y11 = gy[i + 1][j + 1];
			double sx0 = x + i * sw, sy0 = y + j * sh + src_y;
			cairo_matrix_t m;
			cairo_save(cr);
			/* a hair over its own edges, so no seam shows between cells */
			cairo_move_to(cr, x00 - 0.5, y00 - 0.5);
			cairo_line_to(cr, x10 + 0.5, y10 - 0.5);
			cairo_line_to(cr, x11 + 0.5, y11 + 0.5);
			cairo_line_to(cr, x01 - 0.5, y01 + 0.5);
			cairo_close_path(cr);
			cairo_clip(cr);
			double a = (x10 - x00) / sw, b = (y10 - y00) / sw, c = (x01 - x00) / sh, d = (y01 - y00) / sh;
			cairo_matrix_init(&m, a, b, c, d, x00 - a * sx0 - c * sy0, y00 - b * sx0 - d * sy0);
			cairo_set_matrix(cr, &m);
			if (vl.active && !vl_frozen && h->y >= vl.top + vl.cache_rows * vl.l.row_h) {
				int r = (int)floor((h->y + 0.01 - vl.top) / vl.l.row_h);
				int slot = vl_get(r, scale);
				if (slot < 0) { cairo_restore(cr); continue; }
				cairo_set_source_surface(cr, vl_slot[slot].cpu, 0, (vl.top + r * vl.l.row_h) * scale);
			} else {
				cairo_set_source_surface(cr, zmc.cache, 0, vl.active && vl_frozen ? -src_y : 0);
			}
			/* nearest: at four pixels to the point the difference is not
			 * seen, and it is several times quicker on the row's whole area */
			cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_FAST);
			cairo_paint(cr);
			cairo_restore(cr);
		}
	}
	cairo_restore(cr);
}

/* ---- pivots ------------------------------------------------------------------
 *
 * As a Lumia 830's Settings does it (YouTube XydLr4YBiUQ, 0:52): the tabs lie
 * side by side a screen apart and move whole, under the finger and after it;
 * the title strip moves with them but slower, a title's width while the
 * tabs move a screen's, so that the next title arrives where this one was as
 * the next tab does. Past PIVOT_SWITCH the next title lights up. Let go, the
 * tabs carry on at the finger's own speed into place (or back), on a spring
 * that does not overshoot: no jump in speed anywhere. The app's name stays.
 */
#define PIVOT_SWITCH	50.0	/* points dragged that turn to the next tab */
#define PIVOT_LIGHT	60.0	/* and over which its title lights up */
#define PIVOT_FLICK	0.3	/* or this fast, points per ms */
#define PIVOT_SPRING_W	0.018	/* per ms: in place in about a quarter second */
#define CAPS_H		(landscape ? 22 : 32)	/* includes Segoe UI caps descenders; stays fixed during pivots */

/* A page drawn whole with nothing behind it (so that two can lie over each
 * other), at `scale`, scrolled by `scroll`; its rows into `rows`. What the
 * page in front has registered (its hits, its pivot) is left as it was. */
static cairo_surface_t *pivot_snapshot(int page, double scroll, int scale, struct zmc_rowset *rows,
		double *its_next_dx) {
	static struct zmc_hit saved[MAX_HITS];
	int n = zmc.n_hits;
	memcpy(saved, zmc.hits, sizeof(saved[0]) * (size_t)n);
	bool set = zmc.pivot_set;
	int other = zmc.pivot_page;
	double next_dx = zmc.pivot_next_dx;
	zmc_list_lock(true);
	static __typeof__(vl) vl_kept;
	double window_kept = vl_window;
	vl_kept = vl;
	vl_begin(scroll > 0 ? scroll : 0);
	cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
		zmc.width * scale, zmc.height * scale);
	cairo_t *cr = cairo_create(surface);
	cairo_scale(cr, scale, scale);
	if (scroll != 0) {
		cairo_save(cr);
		double top = HEADER_H + (scroll < 0 ? -scroll : 0);
		cairo_rectangle(cr, 0, top, zmc.width, zmc.height - top);
		cairo_clip(cr);
		dm_wrap_origin_y = scroll * scale;
		cairo_translate(cr, 0, -scroll);
		zmc.app->render(cr, page);
		dm_wrap_origin_y = 0;
		cairo_restore(cr);
		cairo_rectangle(cr, 0, 0, zmc.width, HEADER_H);
		cairo_clip(cr);
		vl_skip = true;
	}
	zmc.n_hits = 0;
	zmc.app->render(cr, page);
	vl_skip = false;
	cairo_destroy(cr);
	collect_rows(rows, scroll, -1, false);
	*its_next_dx = zmc.pivot_next_dx;
	vl = vl_kept;
	vl_window = window_kept;
	zmc_list_lock(false);
	memcpy(zmc.hits, saved, sizeof(saved[0]) * (size_t)n);
	zmc.n_hits = n;
	zmc.pivot_set = set;
	zmc.pivot_page = other;
	zmc.pivot_next_dx = next_dx;
	return surface;
}

/* An app with more than two tabs: the tab just left is not the next one. Called
 * from arrived(); the next tab's picture is drawn again when idle. */
void zmc_pivot_changed(void) {
	if (zmc.piv_other) {
		cairo_surface_destroy(zmc.piv_other);
		zmc.piv_other = NULL;
	}
	zmc.piv_ready = false;
}

static void pivot_forget(void) {
	if (zmc.piv_cur) {
		cairo_surface_destroy(zmc.piv_cur);
	}
	if (zmc.piv_other) {
		cairo_surface_destroy(zmc.piv_other);
	}
	zmc.piv_cur = zmc.piv_other = NULL;
	zmc.piv_ready = false;
}

/* Both tabs, ready to move. Done while the app is idle (see zmc_run), so that
 * a swipe starts without a pause; at a swipe's start only what has changed. */
static void pivot_prepare(void) {
	if (!zmc.pivot_set) {
		return;
	}
	if (zmc.piv_ready && zmc.piv_scroll == zmc.scroll) {
		return;
	}
	if (zmc.piv_cur) {
		cairo_surface_destroy(zmc.piv_cur);
	}
	zmc.piv_cur = cache_snapshot(ANIM_SCALE);	/* from what is on the screen */
	zmc.piv_cur_rows.n = 0;
	zmc.piv_scroll = zmc.scroll;
	if (!zmc.piv_other) {
		zmc.piv_other = pivot_snapshot(zmc.pivot_page, 0, ANIM_SCALE, &zmc.piv_other_rows,
			&zmc.piv_other_next_dx);
	}
	zmc.piv_ready = true;
	zmg_prepare(zmc.piv_cur, 0);
	zmg_prepare(zmc.piv_other, 0);
}

static bool pivot_wants_prepare(void) {
	return zmc.pivot_set && zmc.configured && !zmc.touching && !zmc.anim_active && !zmc.fling &&
		!zmc.slide_active && !zmc.spring && !zmc.swiping &&
		(!zmc.piv_ready || zmc.piv_scroll != zmc.scroll);
}

/* The page a forward turn left, drawn again while the new page is idle, and
 * its texture uploaded, so that turning back starts at once instead of
 * drawing the page in the middle of the turn. Drawn again whenever the page in
 * front changes anything, since that may show on the page behind it too. */
static cairo_surface_t *back_surface;
static struct zmc_rowset back_rows;
static int back_page = -1;

static void back_forget(void) {
	if (back_surface) {
		cairo_surface_destroy(back_surface);
		back_surface = NULL;
	}
}

static bool back_wants_prepare(void) {
	return back_page >= 0 && !back_surface && zmg_ready() && zmc.configured &&
		zmc.page != back_page && !zmc.touching && !zmc.anim_active && !zmc.fling &&
		!zmc.slide_active && !zmc.spring && !zmc.swiping;
}

static void back_prepare(void) {
	double next_dx;
	back_surface = pivot_snapshot(back_page, back_page < LIST_PAGES ? vl_saved[back_page] : 0, ANIM_SCALE,
		&back_rows, &next_dx);
	for (int i = 0; i < back_rows.n; i++) {
		back_rows.rows[i].order = back_rows.n - 1 - back_rows.rows[i].order;	/* it will turn back */
	}
	zmg_prepare(back_surface, 0);
}

/* A band of `src` (heights y0..y1 on the screen, points), only between
 * x0 and x1, moved across by dx; what is at height y on the screen is at
 * y + src_dy in `src`. */
static void band_x(cairo_t *cr, cairo_surface_t *src, double y0, double y1, double x0, double x1,
		double dx, double src_dy, double alpha, int scale) {
	if (y1 <= y0 || x1 <= x0 || alpha <= 0.01) {
		return;
	}
	if (!cr) {
		double s = (double)cairo_image_surface_get_width(src) / zmc.width;
		gpu_surface_rect(src, (x0-dx)*s, (y0+src_dy)*s, (x1-dx)*s, (y1+src_dy)*s,
			x0, y0, x1, y1, alpha);
		return;
	}
	cairo_save(cr);
	cairo_rectangle(cr, lround(x0 * scale), y0 * scale, lround(x1 * scale) - lround(x0 * scale),
		(y1 - y0) * scale);
	cairo_clip(cr);
	cairo_set_source_surface(cr, src, lround(dx * scale), -lround(src_dy * scale));
	if (alpha >= 1) {
		cairo_paint(cr);
	} else {
		cairo_paint_with_alpha(cr, alpha);
	}
	cairo_restore(cr);
}

static void band(cairo_t *cr, cairo_surface_t *src, double y0, double y1, double dx,
		double src_dy, double alpha, int scale) {
	band_x(cr, src, y0, y1, 0, zmc.width, dx, src_dy, alpha, scale);
}

/* Let the tabs go: from where they are, at `v` points per ms, to `target`
 * (0: back; minus the screen's width: the next tab; plus: the one before). */
static void pivot_go(double target, double v) {
	pivot_prepare();
	zmc.swiping = false;
	zmc.spring = false;
	zmc.slide_active = true;
	zmc.slide_target = target;
	zmc.slide_v = v;
	zmc.slide_dir = target < 0 ? 1 : target > 0 ? -1 : zmc.swipe_dx < 0 ? 1 : -1;
	zmc.slide_start = zmc.slide_last = now_ms();
	present();
}

static int pivot_frames;
static uint32_t pivot_last, pivot_worst;


/* The slide is over (or cut short): the other tab is the page in front. */
static void pivot_done(void) {
	zmg_report(zmc.app->app_id);
	uint32_t ms = now_ms() - zmc.slide_start;
	fprintf(stderr, "%s: tab slide, %d frames in %u ms (%.1f ms each, worst %u)\n", zmc.app->app_id,
		pivot_frames, ms, pivot_frames > 1 ? (double)ms / pivot_frames : 0.0, pivot_worst);
	pivot_frames = 0;
	pivot_worst = 0;
	zmc.slide_active = false;
	/* the two tabs change places: what was the other is in front, and the
	 * one left is now the other, ready for the next swipe straight away */
	int left = zmc.page;
	zmc.page = zmc.pivot_page;
	zmc.pivot_page = left;
	double next_dx = zmc.pivot_next_dx;
	zmc.pivot_next_dx = zmc.piv_other_next_dx;
	zmc.piv_other_next_dx = next_dx;
	cairo_surface_t *surface = zmc.piv_cur;
	zmc.piv_cur = zmc.piv_other;
	zmc.piv_other = surface;
	struct zmc_rowset rows = zmc.piv_cur_rows;
	zmc.piv_cur_rows = zmc.piv_other_rows;
	zmc.piv_other_rows = rows;
	if (zmc.piv_scroll != 0 && zmc.piv_other) {
		cairo_surface_destroy(zmc.piv_other);	/* it was scrolled: drawn again when idle */
		zmc.piv_other = NULL;
	}
	zmc.piv_scroll = 0;
	zmc.piv_ready = zmc.piv_cur && zmc.piv_other;
	zmc.swipe_dx = 0;
	zmc.scroll = 0;
	zmc.vel = 0;
	zmc.fling = false;
	zmc.cache_stale = true;
	if (zmc.app->arrived) {
		zmc.app->arrived(zmc.page);
	}
}

/* Where tab k's title is along the strip: a after this one, b after the
 * other, in turn. */
static double pivot_title_at(long k, double a, double b) {
	long q = k >= 0 ? k / 2 : -((-k + 1) / 2);
	long r = k - 2 * q;
	return q * (a + b) + r * a;
}

/* One frame of the tabs under the finger or let go, at the moving scale.
 * Returns false when there is nothing of the kind to draw. */
static bool draw_pivot(cairo_t *cr, int scale) {
	double w = zmc.width, h = zmc.height;
	if (!zmc.piv_ready || (!zmc.swiping && !zmc.slide_active)) {
		return false;
	}
	if (zmc.slide_active) {
		uint32_t now = now_ms();
		if (pivot_frames++ > 0 && now - pivot_last > pivot_worst) {
			pivot_worst = now - pivot_last;
		}
		pivot_last = now;
		/* a critically damped spring, by the clock, in small steps */
		double dt = now - zmc.slide_last;
		zmc.slide_last = now;
		dt = dt > 50 ? 50 : dt;
		double x = zmc.swipe_dx, v = zmc.slide_v, T = zmc.slide_target, k = PIVOT_SPRING_W;
		bool arrived = false;
		while (dt > 0 && !arrived) {
			double step = dt > 4 ? 4 : dt;
			dt -= step;
			double before = x - T;
			v += (-k * k * before - 2 * k * v) * step;
			x += v * step;
			if ((x - T) * before < 0 || (fabs(x - T) < 0.4 && fabs(v) < 0.02)) {
				arrived = true;	/* in place, and never past it */
			}
		}
		zmc.swipe_dx = arrived ? T : x;
		zmc.slide_v = v;
		if (arrived) {
			long k = lround(-T / w);
			if (k % 2 != 0) {
				pivot_done();	/* landed on the other tab */
			} else {
				zmc.slide_active = false;	/* on this one again: the same picture */
				zmc.swipe_dx = 0;
			}
			return false;
		}
	}
	/* The tabs as an endless strip, this one, the other, this one again..., a
	 * screen apart, k counting to the right from this one; the titles the same
	 * way, each a title's width after the one before. u is how many tabs the
	 * strip has moved left. */
	if (cr) {
		cairo_save(cr);
		zmc_bg(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		cairo_paint(cr);
		cairo_restore(cr);
	}
	double x = zmc.swipe_dx, u = -x / w;
	double a = zmc.pivot_next_dx, b = zmc.piv_other_next_dx;
	long k0 = (long)floor(u);
	double f = u - k0;
	double strip = pivot_title_at(k0, a, b) + f * (pivot_title_at(k0 + 1, a, b) - pivot_title_at(k0, a, b));
	band(cr, zmc.piv_cur, 0, CAPS_H, 0, 0, 1, scale);
	for (long k = k0 - 1; k <= k0 + 3; k++) {
		/* each title once, cut from its own header: white for the tab
		 * nearest the middle, grey for the rest, crossing at half way */
		if (zmc.pivot_after && k >= 2) {
			/* more than two tabs: what follows the other tab is in that
			 * tab's own header, already grey, not this tab again */
			double from = pivot_title_at(2, a, b) - strip;
			if (k == 2)
				band_x(cr, zmc.piv_other, CAPS_H, HEADER_H, from, zmc.width, from - b, 0, 1, scale);
			continue;
		}
		cairo_surface_t *src = k % 2 == 0 ? zmc.piv_cur : zmc.piv_other;
		double at = pivot_title_at(k, a, b) - strip, span = k % 2 == 0 ? a : b;
		double light = clamp01((w * 0.5 + 30 - fabs(u - k) * w) / 60);
		band_x(cr, src, CAPS_H, HEADER_H, at, at + span, at, 0, 0.38 + 0.62 * light, scale);
	}
	for (long k = k0; k <= k0 + 1; k++) {
		band(cr, k % 2 == 0 ? zmc.piv_cur : zmc.piv_other, HEADER_H, h, x + k * w, 0, 1, scale);
	}
	return true;
}

/* Put a frame on screen. */
/* The list's surface put away: what follows is drawn the plain way. */
static void list_hide(void) {
	if (list_shown) {
		wl_surface_attach(list_surface, NULL, 0, 0);
		wl_surface_commit(list_surface);
		list_shown = false;
	}
	list_gen = root_gen = 0;
}

/* One frame of a page at rest or scrolling. 1: shown; 0: not now (no buffer
 * free); -1: not this way (the page is too long for one texture). */
static int present_list(int scale) {
	cache_ensure(scale);
	int cache_h = cairo_image_surface_get_height(zmc.cache);
	if (!cache_shm.buffer || cache_h > LIST_MAX_PX || cairo_image_surface_get_width(zmc.cache) != zmc.width * scale) {
		return -1;
	}
	if (root_gen != cache_gen) {
		/* the window itself, once for each drawing of the page: the title,
		 * and black where the list goes or ends */
		struct zmc_buffer *buffer = buffer_get(zmc.width * scale, zmc.height * scale);
		if (!buffer) {
			return 0;
		}
		int head = HEADER_H * scale, stride = buffer->width * 4;
		cairo_surface_flush(zmc.cache);
		memcpy(buffer->data, cairo_image_surface_get_data(zmc.cache), (size_t)stride * head);
		uint32_t back = zmc_bg_color();
		if (!back) {
			memset((char *)buffer->data + (size_t)stride * head, 0, (size_t)stride * (buffer->height - head));
		} else {
			/* (the theme's background, light: past the list's end it shows) */
			uint32_t *px = (uint32_t *)((char *)buffer->data + (size_t)stride * head);
			for (size_t i = 0, n = (size_t)buffer->width * (buffer->height - head); i < n; i++) {
				px[i] = 0xff000000u | back;
			}
		}
		wl_surface_set_buffer_scale(zmc.surface, scale);
		wl_surface_attach(zmc.surface, buffer->wl_buffer, 0, 0);
		wl_surface_damage_buffer(zmc.surface, 0, 0, buffer->width, buffer->height);
		buffer->busy = true;
		root_gen = cache_gen;
	}
	if (list_gen != cache_gen) {
		cairo_surface_flush(zmc.cache);
		wl_surface_set_buffer_scale(list_surface, scale);
		wl_surface_attach(list_surface, cache_shm.buffer, 0, 0);
		wl_surface_damage_buffer(list_surface, 0, 0, zmc.width * scale, cache_h);
		list_gen = cache_gen;
		list_shown = true;
	}
	/* Which part of the page shows under the title. Pulled past the top the
	 * list starts lower; past the end it stops short, and the window's black
	 * is seen: no part outside the page is ever asked for. */
	double off = zmc.scroll, page_h = (double)cache_h / scale;
	double from = HEADER_H + (off > 0 ? off : 0);
	int at = HEADER_H + (off < 0 ? (int)lround(-off) : 0);
	int rows = (int)floor(fmin(zmc.height - at, page_h - from));
	if (rows < 1) {
		rows = 1;
		from = fmax(HEADER_H, page_h - 1);
		at = zmc.height - 1;
	}
	wp_viewport_set_source(list_view, 0, wl_fixed_from_double(from), wl_fixed_from_int(zmc.width),
		wl_fixed_from_int(rows));
	wp_viewport_set_destination(list_view, zmc.width, rows);
	wl_subsurface_set_position(list_sub, 0, at);
	wl_surface_commit(list_surface);
	zmc.dirty = false;
	zmc.frame = wl_surface_frame(zmc.surface);
	wl_callback_add_listener(zmc.frame, &frame_listener, NULL);
	wl_surface_commit(zmc.surface);	/* (the list's place takes effect with its parent) */
	return 1;
}

/* A GPU frame samples cached page textures. Cairo only runs when the app
 * changes a page, never to copy, rotate or scale it on each motion frame. */
static uint32_t gpu_retry_at;
static void present_gpu(uint32_t ms) {
	static int frames;
	if (frames < 3) {
		frames++;
		zmc_trace(frames == 1 ? "first frame" : "frame");
	}
	zmc.dirty = false;
	struct timespec t0, t1, t2;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	zmg_begin(zmc.width, zmc.height, zmc.scale);
	if (zmc.anim_active) {
		zmc.anim_frames++;
		draw_turnstile(NULL, ms);
	} else if (!zmc.quit_after_anim && (zmc.slide_active || zmc.swiping || zmc.spring) &&
			draw_pivot(NULL, zmc.scale)) {
		/* The same spring and title parallax, composed as textured quads. */
	} else if (!zmc.quit_after_anim && zmc.page_solid) {
		/* one colour: a rect, no 15 MB page read by the GPU each frame
		 * (and no page drawn and uploaded for it) */
		zmg_rect(0, 0, zmc.width, zmc.height, ((zmc.page_rgb >> 16) & 255) / 255.0f,
			((zmc.page_rgb >> 8) & 255) / 255.0f, (zmc.page_rgb & 255) / 255.0f);
		if (zmc.app->overlay) {
			zmc.app->overlay(zmc.page);
		}
		if (!zmc.app->overlay_above_header) {
			/* (the title's strip over it, as from the cache: the same colour) */
			zmg_rect(0, 0, zmc.width, HEADER_H, ((zmc.page_rgb >> 16) & 255) / 255.0f,
				((zmc.page_rgb >> 8) & 255) / 255.0f, (zmc.page_rgb & 255) / 255.0f);
		}
	} else if (!zmc.quit_after_anim) {
		cache_ensure(zmc.scale);
		double s = zmc.scale, off = zmc.scroll;
		double top = HEADER_H + (off < 0 ? -off : 0);
		double from = HEADER_H + (off > 0 ? off : 0);
		if (vl.active && vl_frozen) {
			gpu_surface_rect(zmc.cache, 0, HEADER_H*s, zmc.width*s, zmc.height*s,
				0, HEADER_H, zmc.width, zmc.height, 1);
		} else if (vl.active) {
			vl_draw(NULL, zmc.scale);
		} else {
			gpu_surface_rect(zmc.cache, 0, from*s, zmc.width*s, (from+zmc.height-top)*s,
				0, top, zmc.width, zmc.height, 1);
		}
		draw_press(NULL, zmc.scale);
		if (slider_live >= 0 && zmc.sliding) {
			draw_slider_live(s);
		}
		if (zmc.app->overlay_above_header) {
			gpu_surface_rect(zmc.cache, 0, 0, zmc.width*s, HEADER_H*s,
				0, 0, zmc.width, HEADER_H, 1);
		}
		if (zmc.app->overlay && !zmc.slide_active && !zmc.swiping && !zmc.spring) {
			zmc.app->overlay(zmc.page);
		}
		if (!zmc.app->overlay_above_header) {
			/* the title last: an overlay scrolling under it goes under it */
			gpu_surface_rect(zmc.cache, 0, 0, zmc.width*s, HEADER_H*s,
				0, 0, zmc.width, HEADER_H, 1);
		}
	}
	if (!zmc.anim_active) {
		board_draw();
	}
	if (zmc.busy && !zmc.anim_active && dotmatrix()) {
		double pitch = 6, head = busy_head() * (zmc.width + 8 * pitch);
		for (double x = pitch / 2; x < zmc.width; x += pitch) {
			double back = head - x;
			bool lit = back >= 0 && back < 6 * pitch;
			uint32_t c = back < pitch && lit ? zmc.dm_accent : zmc.dm_main;
			double k = lit ? 1.0 - back / (6 * pitch) * 0.7 : 0.18;
			zmg_rect(x - 1.4, 3.1, 2.8, 2.8, ((c >> 16) & 255) / 255.0f * k, ((c >> 8) & 255) / 255.0f * k,
				(c & 255) / 255.0f * k);
		}
	} else if (zmc.busy && !zmc.anim_active) {
		uint32_t t = (now_ms() - zmc.busy_since) % 2600;
		float r = ((zmc.accent >> 16) & 255) / 255.0f;
		float g = ((zmc.accent >> 8) & 255) / 255.0f, b = (zmc.accent & 255) / 255.0f;
		for (int i = 0; i < 5; i++) {
			double p = ((double)t - i * 160) / 1700.0;
			if (p <= 0 || p >= 1) continue;
			double u = 2*p-1, x = zmc.width * (0.5 + 0.5 * (0.25*u + 0.75*u*u*u));
			zmg_rect(x-1.5, 3, 3, 3, r, g, b);
		}
	}
	zmc.frame = wl_surface_frame(zmc.surface);
	wl_callback_add_listener(zmc.frame, &frame_listener, NULL);
	if (board_more) {
		board_more = false;
		zmc.dirty = true;
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	bool ended = zmg_end();
	clock_gettime(CLOCK_MONOTONIC, &t2);
	if (zmc_perflog()) {
		/* where a frame's time goes: building it, and the swap */
		fprintf(stderr, "%s: frame %.1f ms, swap %.1f ms\n", zmc.app->app_id,
			(t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6,
			(t2.tv_sec - t1.tv_sec) * 1e3 + (t2.tv_nsec - t1.tv_nsec) / 1e6);
	}
	if (!ended) {
		wl_callback_destroy(zmc.frame);
		zmc.frame = NULL;
		zmc.dirty = true;
		gpu_retry_at = now_ms() + 100;
	}
}

/* The page a page change is going to, drawn on a thread while the old one's
 * rows turn away, so that the turn does not stop for it at the end (Settings'
 * pages took 120-260 ms, the stutter going into Wi-Fi). While it runs, the
 * main thread only composes the turn: no app timers or sources are run and
 * the page's hits are the thread's (touches are blocked during a turn). */
static struct {
	pthread_t thread;
	bool busy;
	int page, previous, scale;
	cairo_surface_t *surface;
	double content_h;
	uint32_t took;
} bg;

static void *bg_draw(void *unused) {
	(void)unused;
	uint32_t began = now_ms();
	int scale = bg.scale, h = zmc.height * scale;
	cairo_surface_t *surface = NULL;
	for (int pass = 0; pass < 2; pass++) {
		if (surface) cairo_surface_destroy(surface);
		surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, zmc.width * scale, h);
		cairo_t *cr = cairo_create(surface);
		zmc_bg(cr);
		cairo_paint(cr);
		cairo_scale(cr, scale, scale);
		zmc.n_hits = 0;
		zmc.pivot_set = false;
		zmc_list_lock(true);
		vl_begin(-1);
		bg.content_h = zmc.app->render(cr, bg.page);
		zmc_list_lock(false);
		cairo_destroy(cr);
		int need = (int)ceil((bg.content_h > zmc.height && !vl.active ? bg.content_h : zmc.height) * scale);
		if (need <= h) break;
		h = need;
	}
	bg.surface = surface;
	bg.took = now_ms() - began;
	return NULL;
}

static void bg_start(int target) {
	if (bg.busy || list_surface) return;
	bg.page = target;
	bg.previous = zmc.page;
	bg.scale = zmc.scale;
	bg.surface = NULL;
	zmc.page = target;	/* as gpu_prepare_destination had it while drawing */
	if (pthread_create(&bg.thread, NULL, bg_draw, NULL) == 0) {
		bg.busy = true;
	} else {
		zmc.page = bg.previous;
	}
}

/* the page drawn behind the turn, made the cache; false if there was none */
static bool bg_finish(void) {
	if (!bg.busy) return false;
	uint32_t waited = now_ms();
	pthread_join(bg.thread, NULL);
	bg.busy = false;
	waited = now_ms() - waited;
	if (zmc_perflog()) fprintf(stderr, "%s: page %d drawn behind the turn in %u ms (%u ms waited for)\n",
		zmc.app->app_id, bg.page, bg.took, waited);
	if (zmc.anim_from_surface != zmc.cache && zmc.cache) {
		cairo_surface_destroy(zmc.cache);
	}
	zmc.cache = bg.surface;
	zmc.content_h = bg.content_h;
	zmc.cache_stale = false;
	cache_gen++;
	return true;
}

static void gpu_prepare_destination(int target) {
	if (zmc.anim_prepared) {
		zmc.anim_prepared = false;
		zmc.anim_target_pending = false;
		back_page = -1;
		back_forget();
		return;
	}
	int previous = zmc.page;
	if (bg.busy && bg.page == target) {
		previous = bg.previous;
		bg_finish();
		zmc.page = target;
	} else {
		/* An unscrolled outgoing page can keep its texture without a snapshot
		 * copy. Give the destination a separate image before drawing into it. */
		if (zmc.anim_from_surface == zmc.cache) {
			cairo_surface_destroy(zmc.cache);
			zmc.cache = NULL;
		}
		zmc.page = target;
		zmc.cache_stale = true;
		cache_ensure(zmc.scale);
	}
	zmc.anim_to_surface = cairo_surface_reference(zmc.cache);
	collect_rows(&zmc.in_rows, 0, -1, zmc.anim_back);
	zmc.page = previous;
	zmc.anim_cache_ready = true;
	zmc.anim_target_pending = false;
	zmg_prepare(zmc.anim_to_surface, cache_gen);
}

/* The theme changed under the running app (Settings' own switch): the rows a
 * long list keeps as textures, and those drawn ahead on the thread, were drawn
 * in the old one, as were the pictures of the other tab and the page behind.
 * All are drawn again. (The slider's digits and the board's scrim look after
 * themselves; zmc_redraw takes the page.) */
static void theme_check(void) {
	static int seen = -1;
	if (seen == zmc.theme) {
		return;
	}
	bool first = seen < 0;
	seen = zmc.theme;
	if (first) {
		return;
	}
	vl_slots_set = false;	/* (vl_get forgets them, on this thread) */
	pthread_mutex_lock(&vl_q);
	for (int i = 0; i < VL_READY; i++) {
		if (!vl_ready[i].busy) {
			vl_ready[i].row = -1;
		}
	}
	pthread_mutex_unlock(&vl_q);
	back_forget();
	if (!zmc.slide_active && !zmc.swiping && !zmc.spring) {
		pivot_forget();
	}
	zmc.cache_stale = true;
}

static bool resizing;	/* a new size is being taken (zmc_apply_resize) */

static void present(void) {
	if (!zmc.configured) return;
	if (resizing) {
		/* asked for by an app's callback while the new size is taken: the
		 * frame comes once it is all taken, at the new size */
		zmc.dirty = true;
		return;
	}
	theme_check();
	if (zmc.frame) {
		zmc.dirty = true;
		return;
	}
	/* frames that came late while something moved, and what was moving, into
	 * the session log: where any lag comes from */
	static uint32_t last_frame;
	struct timespec t0;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	uint32_t began = now_ms();
	bool moving = zmc.anim_active || zmc.fling || zmc.slide_active || zmc.swiping ||
		(zmc.touching && zmc.moved) || zmc.press_to != press_amount();
	if (moving && last_frame && began - last_frame > 25 && began - last_frame < 1000) {
		if (zmc_perflog()) fprintf(stderr, "%s: slow frame, %u ms since the last (%s%s%s%s%s), cache %s\n", zmc.app->app_id,
			began - last_frame, zmc.anim_active ? "page turn " : "", zmc.fling ? "coasting " : "",
			zmc.slide_active || zmc.swiping ? "tabs " : "", zmc.touching ? "finger " : "",
			zmc.press_to != press_amount() ? "press" : "", zmc.cache_stale ? "stale" : "ready");
	}
	last_frame = began;
	/* an entrance can be set to start a moment from now: black until then */
	int32_t since = (int32_t)(now_ms() - zmc.anim_start);
	uint32_t ms = since > 0 ? (uint32_t)since : 0;
	if (zmc.anim_target_pending) {
		uint32_t out = rows_duration(&zmc.out_rows, ROW_OUT_MS);
		if (ms >= out) {
			gpu_prepare_destination(zmc.anim_to);
			ms = now_ms() - zmc.anim_start;
			/* Expensive page content may exceed the gap. The new page still
			 * gets its complete entrance, starting with its first row. */
			if (ms > out + GAP_MS) {
				zmc.anim_start += ms - (out + GAP_MS);
				ms = out + GAP_MS;
			}
			zmc.anim_total = out + GAP_MS + rows_duration(&zmc.in_rows, ROW_IN_MS);
		}
	}
	if (zmc.anim_active && ms >= zmc.anim_total) {
		zmg_report(zmc.app->app_id);
		zmc.anim_active = false;
		zmc.entrance = false;
		zmc.page = zmc.anim_to;
		if (!zmc.anim_cache_ready) zmc.cache_stale = true;
		zmc.anim_cache_ready = false;
		/* into the session log: how the page change went */
		if (zmc_perflog()) fprintf(stderr, "%s: page change, %d frames in %u ms (%.1f ms each)\n",
			zmc.app->app_id, zmc.anim_frames, ms, zmc.anim_frames > 1 ? (double)ms / zmc.anim_frames : 0.0);
		if (zmc.anim_from_surface) {
			cairo_surface_destroy(zmc.anim_from_surface);
		}
		if (zmc.anim_to_surface) {
			cairo_surface_destroy(zmc.anim_to_surface);
		}
		zmc.anim_from_surface = zmc.anim_to_surface = NULL;
		if (zmc.quit_after_anim) {
			zmc.running = false;	/* closing: the hub has left the screen */
		} else if (zmc.app->arrived) {
			zmc.app->arrived(zmc.page);
		}
	}
	if (zmc.frame) return;	/* arrived() may have committed an updated page */
	/* while pages move they are drawn at half the pixels each way */
	int scale = zmc.anim_active || ((zmc.slide_active || zmc.swiping || zmc.spring) && zmc.piv_ready) ?
		ANIM_SCALE : zmc.scale;
	if (zmg_ready()) {
		present_gpu(ms);
		return;
	}
	/* a page at rest or scrolling, with nothing pressed: the list's own surface */
	if (list_surface && !vl.active && !zmc.anim_active && !zmc.quit_after_anim && !zmc.busy &&
			!zmc.slide_active && !zmc.swiping && !zmc.spring &&
			zmc.press_to <= 0 && press_amount() <= 0.001 && zmc.height > HEADER_H + 8) {
		int shown = present_list(scale);
		if (shown >= 0) {
			if (!shown) {
				zmc.dirty = true;	/* no buffer free yet: at the next frame */
			}
			return;
		}
	}
	list_hide();
	struct zmc_buffer *buffer = buffer_get(zmc.width * scale, zmc.height * scale);
	if (!buffer) {
		zmc.dirty = true;
		return;
	}
	zmc.dirty = false;
	cairo_surface_t *surface = cairo_image_surface_create_for_data(buffer->data,
		CAIRO_FORMAT_RGB24, buffer->width, buffer->height, buffer->width * 4);
	cairo_t *cr = cairo_create(surface);
	/* (each way of drawing clears what it does not cover itself: a frame is
	 * not painted black first and then over, that alone is 15 MB a frame) */

	if (zmc.anim_active) {
		zmc_bg(cr);
		cairo_paint(cr);
		zmc.anim_frames++;
		draw_turnstile(cr, ms);
	} else if (!zmc.quit_after_anim && (zmc.slide_active || zmc.swiping || zmc.spring) &&
			draw_pivot(cr, scale)) {
		/* a pivot moving sideways */
	} else if (!zmc.quit_after_anim) {
		cache_ensure(scale);
		int head = HEADER_H * scale, off = (int)lround(zmc.scroll * scale);
		cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
		cairo_save(cr);
		/* pulled past the top, the list starts lower: not the title again */
		int top = head + (off < 0 ? -off : 0);
		cairo_rectangle(cr, 0, top, buffer->width, buffer->height - top);
		cairo_clip(cr);
		if (vl.active && vl_frozen) {
			cairo_set_source_surface(cr, zmc.cache, 0, 0);
			cairo_paint(cr);
		} else if (vl.active) {
			zmc_bg(cr);
			cairo_paint(cr);
			vl_draw(cr, scale);
		} else {
			cairo_set_source_surface(cr, zmc.cache, 0, -off);
			cairo_paint(cr);	/* past the cache's end it is black (SOURCE, no extend) */
			int end = cairo_image_surface_get_height(zmc.cache) - off;
			if (end < buffer->height && zmc_bg_color()) {
				/* and there the theme's background, in light */
				cairo_rectangle(cr, 0, end, buffer->width, buffer->height - end);
				zmc_bg(cr);
				cairo_fill(cr);
			}
		}
		cairo_restore(cr);
		if (top > head) {
			cairo_save(cr);
			cairo_rectangle(cr, 0, head, buffer->width, top - head);
			zmc_bg(cr);
			cairo_fill(cr);
			cairo_restore(cr);
		}
		cairo_rectangle(cr, 0, 0, buffer->width, head);
		cairo_clip(cr);
		cairo_set_source_surface(cr, zmc.cache, 0, 0);
		cairo_paint(cr);
		draw_press(cr, scale);
	} else {
		zmc_bg(cr);
		cairo_paint(cr);
	}

	if (zmc.busy && !zmc.anim_active) {
		cairo_reset_clip(cr);
		cairo_identity_matrix(cr);
		cairo_scale(cr, scale, scale);
		draw_dots(cr);
	}
	cairo_destroy(cr);
	cairo_surface_destroy(surface);

	{
		struct timespec t1;
		clock_gettime(CLOCK_MONOTONIC, &t1);
		double drew = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
		if (drew > 14) {
			fprintf(stderr, "%s: frame took %.1f ms to draw (scale %d%s)\n", zmc.app->app_id, drew, scale,
				zmc.anim_active ? ", page turn" : "");
		}
	}
	wl_surface_set_buffer_scale(zmc.surface, scale);
	wl_surface_attach(zmc.surface, buffer->wl_buffer, 0, 0);
	wl_surface_damage_buffer(zmc.surface, 0, 0, buffer->width, buffer->height);
	zmc.frame = wl_surface_frame(zmc.surface);
	wl_callback_add_listener(zmc.frame, &frame_listener, NULL);
	wl_surface_commit(zmc.surface);
	buffer->busy = true;
}

/* The rows of the page just drawn into a snapshot, from what a tap would hit:
 * the header, then each entry down to the next. `tapped` is the height of the
 * tap in content coordinates, or negative; that row is made to go last. */
static void collect_rows(struct rowset *set, double scroll, double tapped, bool reverse) {
	double edges[MAX_ROWS];
	if (set == &zmc.out_rows) {
		out_tapped = -1;
	}
	int n = 0;
	for (int i = 0; i < zmc.n_hits && n < MAX_ROWS - 2; i++) {
		struct zmc_hit *h = &zmc.hits[i];
		if (h->action == ZMC_ACT_BACK || h->w < zmc.width * 0.9) {
			continue;	/* the header's own area, or a control inside a row */
		}
		double y = h->y - scroll;
		if (scroll != 0 && y < HEADER_H) {
			if (n == 0) {
				edges[n++] = HEADER_H;	/* under the title: part of a row */
			}
			continue;
		}
		if (y > 0 && y < zmc.height && (n == 0 || y > edges[n - 1] + 8)) {
			edges[n++] = y;
		}
	}
	if (vl.active && !vl_frozen) {
		/* a long list's rows are not among the hits */
		for (int r = (int)floor((scroll + HEADER_H - vl.top) / vl.l.row_h); r < vl.l.count && n < MAX_ROWS - 2; r++) {
			if (r < 0) r = 0;
			double y = vl.top + r * vl.l.row_h - scroll;
			if (y >= zmc.height) break;
			if (y < HEADER_H) {
				if (n == 0) edges[n++] = HEADER_H;
				continue;
			}
			if (y > 0 && (n == 0 || y > edges[n - 1] + 8)) edges[n++] = y;
		}
	}
	set->n = 0;
	double top = 0;
	int tapped_row = -1;
	for (int i = 0; i <= n; i++) {
		double bottom = i < n ? edges[i] : zmc.height;
		if (bottom <= top) {
			continue;
		}
		if (tapped >= 0 && tapped - scroll >= top && tapped - scroll < bottom) {
			tapped_row = set->n;
		}
		set->rows[set->n].y0 = top;
		set->rows[set->n].y1 = bottom;
		set->rows[set->n].order = set->n;
		set->n++;
		top = bottom;
	}
	if (tapped_row >= 0) {
		/* the tapped one goes last; those after it close up */
		for (int i = tapped_row + 1; i < set->n; i++) {
			set->rows[i].order--;
		}
		set->rows[tapped_row].order = set->n - 1;
	}
	if (set == &zmc.out_rows) {
		out_tapped = tapped_row;	/* still pressed when the page sets off */
	}
	if (reverse) {
		/* going back, the page turns from the bottom up */
		for (int i = 0; i < set->n; i++) {
			set->rows[i].order = set->n - 1 - set->rows[i].order;
		}
	}
}

/* Start a page change. Either page may be missing: none to leave when the app
 * starts, none to arrive when it closes. */
static void begin_animation_(bool have_from, bool have_to, int target, double tapped, uint32_t requested_start);
static void begin_animation(bool have_from, bool have_to, int target, double tapped, uint32_t requested_start) {
	board_forget();
	uint32_t t0 = now_ms();
	begin_animation_(have_from, have_to, target, tapped, requested_start);
	uint32_t took = now_ms() - t0;
	if (took >= 16) {
		if (zmc_perflog()) fprintf(stderr, "%s: page change set up in %u ms (scroll %.0f, %s)\n", zmc.app->app_id, took,
			zmc.scroll, zmc.quit_after_anim ? "closing" : "turning");
	}
}

static void begin_animation_(bool have_from, bool have_to, int target, double tapped, uint32_t requested_start) {
	zmc.anim_from = zmc.page;
	zmc.anim_to = target;
	zmc.anim_from_surface = zmc.anim_to_surface = NULL;
	zmc.anim_cache_ready = false;
	zmc.anim_target_pending = false;
	zmc.anim_prepared = false;
	bool back = zmc.anim_dir < 0;
	zmc.anim_back = back || zmc.quit_after_anim;
	zmc.fling = false;
	if (have_from && have_to && !back && !zmc.quit_after_anim) {
		back_forget();
		back_page = zmc.page;	/* drawn again at idle, for the way back */
	}
	if (have_from) {
		/* the page in front is drawn already: shrunk, not drawn again (its
		 * hits, which the rows come from, are the drawing's own) */
		if (have_to && zmc.page >= 0 && zmc.page < LIST_PAGES) {
			if (vl.active) vl_saved[zmc.page] = zmc.scroll > 0 ? zmc.scroll : 0;
		}
		if (zmg_ready() && zmc.scroll == 0 && !(vl.active && vl.cache_rows == 0)) {
			cache_ensure(zmc.scale);
			zmc.anim_from_surface = cairo_surface_reference(zmc.cache);
		} else {
			zmc.anim_from_surface = zmc.cache ? cache_snapshot(ANIM_SCALE) :
				page_snapshot(zmc.page, zmc.scroll, ANIM_SCALE);
		}
		collect_rows(&zmc.out_rows, zmc.scroll, tapped, back);
	}
	if (have_to) {
		/* a long list comes back to where it was left */
		double arrive = target >= 0 && target < LIST_PAGES && zmc.anim_back ? vl_saved[target] : 0;
		zmc.scroll = arrive;
		if (arrive != 0 && !(back_surface && back_page == target) && zmg_ready() && have_from) {
			double next_dx;
			zmc.anim_to_surface = pivot_snapshot(target, arrive, ANIM_SCALE, &zmc.in_rows, &next_dx);
			for (int i = 0; i < zmc.in_rows.n; i++) {
				zmc.in_rows.rows[i].order = zmc.in_rows.n - 1 - zmc.in_rows.rows[i].order;
			}
		} else if (zmg_ready() && have_from && back_surface && back_page == target && zmc.anim_back) {
			/* drawn ahead while the page in front was idle */
			zmc.anim_to_surface = cairo_surface_reference(back_surface);
			zmc.in_rows = back_rows;
			zmc.anim_target_pending = true;
			zmc.anim_prepared = true;
		} else if (zmg_ready() && have_from) {
			zmc.anim_target_pending = true;
			zmc.in_rows.n = 0;
			zmc.n_hits = 0;	/* (first: a quick page has its hits drawn before the uploads below end) */
			bg_start(target);
		} else if (zmg_ready()) {
			gpu_prepare_destination(target);
		} else {
			zmc.anim_to_surface = page_snapshot(target, 0, ANIM_SCALE);
			collect_rows(&zmc.in_rows, 0, -1, back);
		}
	}
	zmg_prepare(zmc.anim_from_surface, 0);
	zmg_prepare(zmc.anim_to_surface, zmc.anim_to_surface == zmc.cache ? cache_gen : 0);
	zmc.anim_total = (have_from ? rows_duration(&zmc.out_rows, ROW_OUT_MS) : 0) +
		(have_from && have_to ? GAP_MS : 0) +
		(have_to ? rows_duration(&zmc.in_rows, ROW_IN_MS) : 0);
	if (zmc.anim_target_pending) zmc.anim_total += MAX_ROWS * ROW_STAGGER_MS + ROW_IN_MS;
	if (zmc.entrance && have_to) {
		int last = 0;
		for (int i = 0; i < zmc.in_rows.n; i++) {
			last = zmc.in_rows.rows[i].order > last ? zmc.in_rows.rows[i].order : last;
		}
		uint32_t in = (uint32_t)ceil((last * ENTER_STAGGER_MS + ENTER_ROW_MS) * zmc.entrance_rate);
		uint32_t title = (uint32_t)ceil(ENTER_TITLE_MS * zmc.entrance_rate);
		zmc.anim_total = (have_from ? rows_duration(&zmc.out_rows, ROW_OUT_MS) + GAP_MS : 0) +
			(in > title ? in : title);
	}
	zmc.anim_frames = 0;
	if (!zmc.anim_cache_ready && !bg.busy) zmc.n_hits = 0;	/* touch_down blocks input during the turn */
	uint32_t now = now_ms();
	/* Fix the clock before present() can submit the first buffer. Rewinding
	 * it afterward can expose an advanced title, then a black first frame. */
	zmc.anim_start = requested_start && (int32_t)(requested_start - now) > 0 &&
		requested_start - now < 6000 ? requested_start : now;
	zmc.anim_active = true;
	zmc.anim_dir = 1;
	if (zmc.anim_cache_ready || zmc.anim_target_pending) {
		pivot_forget();
		present();
	} else {
		zmc_redraw();
	}
}

void zmc_go(int target, int dir) {
	if (zmc.page == target || zmc.anim_active) return;
	zmc.anim_dir = dir;
	begin_animation(true, true, target, dir > 0 ? page_y(zmc.down_y) : -1, 0);
}

/* The same page, its content changed: the rows swivel out as they are, then
 * the page is drawn again, its rows swivel in. The app changes its state
 * after this call (the outgoing rows are the ones on screen now); the new
 * content is drawn when they have turned away. dir < 0 turns back. */
void zmc_turn(int dir) {
	if (zmc.anim_active) return;
	back_forget();			/* a pre-drawn page is this page's old content */
	zmc.anim_dir = dir;
	begin_animation(true, true, zmc.page, dir > 0 ? page_y(zmc.down_y) : -1, 0);
}

static double scroll_max(void) {
	return zmc.content_h > zmc.height ? zmc.content_h - zmc.height : 0;
}

/* Under the finger the list goes where it is taken, and past either end it
 * follows at a fraction of the pull. */
static void set_scroll(double scroll) {
	if (vl_frozen) return;
	double max = scroll_max();
	if (scroll < 0) {
		scroll *= 0.4;
	} else if (scroll > max) {
		scroll = max + (scroll - max) * 0.4;
	}
	if (scroll != zmc.scroll) {
		zmc.scroll = scroll;
		present();
	}
}

/* One frame of the list let go: it coasts and slows, runs a little past an
 * end and is drawn back to it. */
static void fling_step(void) {
	uint32_t now = now_ms();
	double dt = now - zmc.fling_last;
	zmc.fling_last = now;
	if (dt > 50) dt = 50;
	if (vl_frozen) {
		zmc.fling = false;
		return;
	}
	double max = scroll_max();
	zmc.scroll += zmc.vel * dt;
	double bound = zmc.scroll < 0 ? 0 : zmc.scroll > max ? max : zmc.scroll;
	if (bound != zmc.scroll) {
		zmc.vel *= exp(-dt / 35.0);
		zmc.scroll += (bound - zmc.scroll) * (1 - exp(-dt / 110.0));
		if (fabs(zmc.vel) < 0.05 && fabs(bound - zmc.scroll) < 0.5) {
			zmc.scroll = bound;
			zmc.fling = false;
		}
	} else {
		zmc.vel *= exp(-dt / 350.0);
		if (fabs(zmc.vel) < 0.02) {
			zmc.fling = false;
		}
	}
}

static double page_y(double y) {
	return y < HEADER_H ? y : y + zmc.scroll;
}

static int32_t app_touch_id = -1;	/* a finger the app took (zmc_app.touch) */

static void touch_down(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
		struct wl_surface *surface, int32_t id, wl_fixed_t x, wl_fixed_t y) {
	if (board_touch_down(id, wl_fixed_to_double(x), wl_fixed_to_double(y))) {
		return;
	}
	if (zmc.anim_active && zmc.entrance && (int32_t)(now_ms() - zmc.anim_start) > ENTER_HOLD_MS) {
		/* a finger does not wait for the page to finish gliding in */
		zmc.anim_start = now_ms() - zmc.anim_total;
		present();
	}
	/* the app's own territory: it takes the finger whole */
	if (zmc.app->touch && !zmc.anim_active && !zmc.touching && app_touch_id < 0 &&
			zmc.app->touch(0, id, wl_fixed_to_double(x), wl_fixed_to_double(y), time)) {
		app_touch_id = id;
		return;
	}
	bool caught = false;
	if (zmc.slide_active && !zmc.touching && !zmc.anim_active) {
		/* the tabs moving: a finger takes hold of them where they are */
		zmc.slide_active = false;
		caught = true;
	}
	if (zmc.touching || zmc.anim_active) return;
	zmc.touching = true;
	zmc.axis = caught ? 1 : 0;
	zmc.swiping = caught;
	zmc.swipe_grab = zmc.swipe_dx;
	if (!caught) {
		zmc.swipe_dx = 0;
	}
	zmc.vel_x = 0;
	zmc.last_x = wl_fixed_to_double(x);
	zmc.spring = false;
	zmc.moved = zmc.fling || caught;	/* a finger on a moving list stops it, no more */
	zmc.fling = false;
	zmc.vel = 0;
	zmc.touch_id = id;
	zmc.down_x = wl_fixed_to_double(x);
	zmc.down_y = wl_fixed_to_double(y);
	zmc.last_y = zmc.down_y;
	zmc.last_time = time;
	/* so that the pull carries on from where an overscrolled list is */
	double max = scroll_max();
	zmc.down_scroll = zmc.scroll < 0 ? zmc.scroll / 0.4 :
		zmc.scroll > max ? max + (zmc.scroll - max) / 0.4 : zmc.scroll;
	zmc.sliding = false;
	double cy = page_y(zmc.down_y);
	for (int i = 0; i < zmc.n_hits && !zmc.moved; i++) {
		struct zmc_hit *h = &zmc.hits[i];
		if (h->slider && zmc.down_x >= h->x - MARGIN && zmc.down_x < h->x + h->w + MARGIN &&
				cy >= h->y - 12 && cy < h->y + h->h + 16) {
			zmc.sliding = true;
			zmc.slider = *h;
			zmc.last_y = zmc.down_x;
			zmc_haptic("tick");
			slider_set(zmc.down_x, false);
			break;
		}
	}
	if (!zmc.sliding && !zmc.moved && hit_at(zmc.down_x, zmc.down_y, &zmc.pressed) &&
			zmc.pressed.button) {
		zmc.button_down = true;	/* drawn filled: the page is drawn again */
		zmc_redraw();
		if (zmc.app->hold) {
			hold_at = now_ms() + HOLD_MS;
		}
	} else if (!zmc.sliding && !zmc.moved && hit_at(zmc.down_x, zmc.down_y, &zmc.pressed) &&
			zmc.pressed.y >= HEADER_H &&	/* a page's title does not give */
			zmc.pressed.h < zmc.height) {	/* nor does "anywhere else" */
		struct zmc_hit *h = &zmc.pressed;
		zmc.press_fx = clamp01((zmc.down_x - h->x) / h->w);
		zmc.press_fy = clamp01((page_y(zmc.down_y) - h->y) / h->h);
		press_set(1);
		if (zmc.app->hold) {
			hold_at = now_ms() + HOLD_MS;
		}
	}
}

static void touch_up(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time,
		int32_t id) {
	if (board_touch_up(id)) {
		return;
	}
	if (id == app_touch_id) {
		app_touch_id = -1;
		zmc.app->touch(2, id, 0, 0, time);
		return;
	}
	if (!zmc.touching || zmc.touch_id != id) return;
	zmc.touching = false;
	hold_at = 0;
	if (zmc.press_to > 0) {
		press_set(0);
	}
	if (zmc.button_down) {
		zmc.button_down = false;
		zmc_redraw();
	}
	if (held) {
		held = false;	/* the hold did something: this lift is not a tap */
		return;
	}
	if (zmc.sliding) {
		zmc.sliding = false;
		slider_set(zmc.last_y, true);
		return;
	}
	if (zmc.swiping) {
		double vx = time - zmc.last_time > 80 ? 0 : zmc.vel_x, x = zmc.swipe_dx, w = zmc.width;
		double u = -x / w;
		/* thrown: on to the next tab that way; else whichever is nearest */
		double k = vx < -PIVOT_FLICK ? floor(u) + 1 : vx > PIVOT_FLICK ? ceil(u) - 1 : round(u);
		double target = -k * w;
		pivot_go(target, vx);
		return;
	}
	if (zmc.moved && zmc.app->fixed) {
		return;		/* a fixed page: a drag was nothing */
	}
	if (zmc.moved) {
		/* let go: carry on at the speed it had, unless the finger had stopped */
		if (time - zmc.last_time > 80) {
			zmc.vel = 0;
		}
		zmc.fling = true;
		zmc.fling_last = now_ms();
		present();
		return;
	}

	double cx = zmc.down_x;
	double cy = page_y(zmc.down_y);
	for (int i = 0; i < zmc.n_hits; i++) {
		struct zmc_hit *h = &zmc.hits[i];
		if (cx >= h->x && cx < h->x + h->w && cy >= h->y && cy < h->y + h->h) {
			zmc_activate(h);
			return;
		}
	}
	struct zmc_hit row;
	if (vl_hit(cx, zmc.down_y, cy, &row) && row.action) {
		zmc_activate(&row);
	}
}

/* Which way a drag goes, from the line between where the finger touched down
 * and where it is. Scrolling is what a thumb mostly does, and its stroke is
 * an arc that may start at a slant, so only a nearly flat stroke (within 20
 * degrees of the horizontal, over 18 points) is across; anything else is
 * along, decided after 12 points. 0: not yet, 1: across, 2: along. */
static int drag_axis(double dx, double dy) {
	double len = hypot(dx, dy);
	if (len < 12) {
		return 0;
	}
	double deg = atan2(fabs(dy), fabs(dx)) * 180 / M_PI;
	if (deg > 20) {
		return 2;	/* any curve or slant: the list */
	}
	return len < 18 ? 0 : 1;	/* flat, and far enough to be sure: across */
}

static void touch_motion(void *data, struct wl_touch *touch, uint32_t time, int32_t id,
		wl_fixed_t x, wl_fixed_t y) {
	if (board_touch_motion(id, wl_fixed_to_double(x), wl_fixed_to_double(y))) {
		return;
	}
	if (id == app_touch_id) {
		zmc.app->touch(1, id, wl_fixed_to_double(x), wl_fixed_to_double(y), time);
		return;
	}
	if (!zmc.touching || zmc.touch_id != id) return;
	if (zmc.sliding) {
		zmc.last_y = wl_fixed_to_double(x);	/* a slider keeps the x here */
		slider_set(zmc.last_y, false);
		return;
	}
	double now_y = wl_fixed_to_double(y);
	double dx = wl_fixed_to_double(x) - zmc.down_x;
	double dy = now_y - zmc.down_y;
	if (fabs(dx) > SLOP || fabs(dy) > SLOP) {
		zmc.moved = true;
		hold_at = 0;
		if (zmc.button_down) {	/* a scroll that began on a button */
			zmc.button_down = false;
			zmc_redraw();
		}
		if (zmc.press_to > 0) {
			/* it is a scroll, not a press: let go at once (eased out, it
			 * would be drawn the plain way while the list already moves) */
			zmc.press_from = zmc.press_to = 0;
			zmc.press_start = 0;
		}
	}
	double now_x = wl_fixed_to_double(x);
	if (time != zmc.last_time) {
		double v = -(now_y - zmc.last_y) / (double)(time - zmc.last_time);
		zmc.vel = zmc.vel * 0.4 + v * 0.6;
		zmc.vel_x = zmc.vel_x * 0.4 + (now_x - zmc.last_x) / (double)(time - zmc.last_time) * 0.6;
		zmc.last_y = now_y;
		zmc.last_x = now_x;
		zmc.last_time = time;
	}
	if (zmc.moved && zmc.axis == 0) {
		/* across, on a pivot: the tabs; anything else scrolls the list */
		zmc.axis = zmc.pivot_set ? drag_axis(dx, dy) : 2;
		if (zmc.axis == 2 && zmc.pivot_set) {
			/* the list starts from here, not from where the finger was */
			zmc.down_y = now_y;
			zmc.down_scroll = zmc.scroll;
			dy = 0;
		}
		if (zmc.axis == 1) {
			zmc.swiping = true;
			zmc.swipe_grab = 0;
			zmc.down_x = now_x;	/* from here: nothing jumps as it starts */
			dx = 0;
			pivot_prepare();	/* already done, unless the list moved since */
		}
	}
	if (zmc.swiping) {
		zmc.swipe_dx = zmc.swipe_grab + dx;
		present();
	} else if (zmc.moved && zmc.axis == 2 && !zmc.app->fixed) {
		set_scroll(zmc.down_scroll - dy);
	}
}

static void touch_frame(void *data, struct wl_touch *touch) {}
static void touch_cancel(void *data, struct wl_touch *touch) {
	board_touch_cancel();
	if (app_touch_id >= 0) {
		int32_t id = app_touch_id;
		app_touch_id = -1;
		zmc.app->touch(3, id, 0, 0, 0);
	}
	zmc.touching = false;
	if (zmc.press_to > 0) {
		press_set(0);
	}
	if (zmc.button_down) {
		zmc.button_down = false;
		zmc_redraw();
	}
	if (zmc.sliding && slider_live >= 0) {
		slider_live = -1;	/* the page shows where it was left */
		zmc_redraw();
	}
	zmc.sliding = false;
	zmc.fling = true;	/* back inside the ends, if it was past one */
	zmc.vel = 0;
	zmc.fling_last = now_ms();
	present();
}

static const struct wl_touch_listener touch_listener = {
	.down = touch_down,
	.up = touch_up,
	.motion = touch_motion,
	.frame = touch_frame,
	.cancel = touch_cancel,
};

static bool key_shift;
static struct xkb_context *key_context;
static struct xkb_keymap *key_map;
static struct xkb_state *key_state;

/* What a key types, by its code: the shell's keyboard sends real key presses
 * of a US layout, with shift held for capitals and the upper symbols. */
static const char *key_text(uint32_t key, bool shift) {
	static const struct { uint32_t first; const char *plain, *shifted; } rows[] = {
		{ KEY_1, "1234567890-=", "!@#$%^&*()_+" },
		{ KEY_Q, "qwertyuiop[]", "QWERTYUIOP{}" },
		{ KEY_A, "asdfghjkl;'`", "ASDFGHJKL:\"~" },
		{ KEY_BACKSLASH, "\\zxcvbnm,./", "|ZXCVBNM<>?" },
	};
	static char out[2];
	if (key == KEY_SPACE) return " ";
	if (key == KEY_BACKSPACE) return "\b";
	if (key == KEY_ENTER) return "\n";
	for (size_t r = 0; r < sizeof(rows) / sizeof(rows[0]); r++) {
		const char *row = shift ? rows[r].shifted : rows[r].plain;
		if (key >= rows[r].first && key < rows[r].first + strlen(row)) {
			out[0] = row[key - rows[r].first];
			return out;
		}
	}
	return NULL;
}

static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		uint32_t time, uint32_t key, uint32_t state) {
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	if (key == KEY_ESC || key == KEY_BACK) {
		zmc_back();
		return;
	}
	char utf8[64];
    const char *typed = NULL;
    if (zmc.app->text) {
        if (key == KEY_BACKSPACE || key == KEY_ENTER || !key_state) {
            typed = key_text(key, key_shift);
        } else {
            int n = xkb_state_key_get_utf8(key_state, key + 8, utf8, sizeof(utf8));
            if (n > 0 && n < (int)sizeof(utf8)) typed = utf8;
        }
    }
	if (typed) {
		zmc.app->text(typed);
		zmc_redraw();
	}
}

static void keyboard_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format,
		int32_t fd, uint32_t size) {
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !size) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    if (!key_context) key_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *next = key_context ? xkb_keymap_new_from_buffer(key_context,
        map, size - 1, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
    munmap(map, size);
    if (!next) return;
    struct xkb_state *state = xkb_state_new(next);
    if (!state) { xkb_keymap_unref(next); return; }
    xkb_state_unref(key_state);
    xkb_keymap_unref(key_map);
    key_map = next; key_state = state;
}
static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		struct wl_surface *surface, struct wl_array *keys) {}
static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		struct wl_surface *surface) {}
static void keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
		uint32_t mods_depressed, uint32_t mods_latched, uint32_t mods_locked,
		uint32_t group) {
	if (key_state) xkb_state_update_mask(key_state, mods_depressed, mods_latched, mods_locked, 0, 0, group);
	key_shift = ((mods_depressed | mods_latched | mods_locked) & 3) != 0;	/* shift or caps lock */
}
static void keyboard_repeat_info(void *data, struct wl_keyboard *keyboard, int32_t rate,
		int32_t delay) {}

static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = keyboard_keymap,
	.enter = keyboard_enter,
	.leave = keyboard_leave,
	.key = keyboard_key,
	.modifiers = keyboard_modifiers,
	.repeat_info = keyboard_repeat_info,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
	if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !zmc.touch) {
		zmc.touch = wl_seat_get_touch(seat);
		wl_touch_add_listener(zmc.touch, &touch_listener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !zmc.keyboard) {
		zmc.keyboard = wl_seat_get_keyboard(seat);
		wl_keyboard_add_listener(zmc.keyboard, &keyboard_listener, NULL);
	}
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {}

static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_capabilities,
	.name = seat_name,
};

static bool toplevel_active;
static bool toplevel_ever_active;
static bool settle_when_configured;
/* A size the shell asked for, not yet taken (zmc_apply_resize). */
static bool resize_pending;
static int resize_w, resize_h;
/* ZMC_TEST_ROTATE=1: SIGUSR1 turns the app's size a quarter and back, for
 * trying a live resize before the shell can turn the screen. While turned the
 * shell's own sizes are kept aside, not taken: it shows the wider window
 * shrunk to fit, and would answer with a taller one, and so on. */
static volatile sig_atomic_t test_rotate_asked;
static bool test_turned;
static int test_back_w, test_back_h;

static void resize_ask(int width, int height) {
	resize_w = width;
	resize_h = height;
	resize_pending = width != zmc.width || height != zmc.height;
}

static void test_rotate_signal(int signo) {
	(void)signo;
	test_rotate_asked = 1;
}

static void test_rotate(void) {
	test_turned = !test_turned;
	if (test_turned) {
		test_back_w = zmc.width;
		test_back_h = zmc.height;
		resize_ask(zmc.height, zmc.width);
	} else {
		resize_ask(test_back_w, test_back_h);
	}
	fprintf(stderr, "%s: test rotate to %dx%d\n", zmc.app->app_id, resize_w, resize_h);
}

static void xdg_surface_configure(void *data, struct xdg_surface *xdg_surface, uint32_t serial) {
	xdg_surface_ack_configure(xdg_surface, serial);
	if (!zmc.configured) {
		zmc_trace("configured");
		/* Snapshot the first page before the shell uncovers the window. The
		 * shell and client use the same monotonic reveal time. */
		zmc.configured = true;
		int speed = 100;
		const char *speed_env = getenv("ZTMETRO_MENU_SPEED");
		if (speed_env) {
			speed = atoi(speed_env);
		}
		if (speed < 50 || speed > 200) {
			speed = 100;
		}
		zmc.entrance_rate = 100.0 / speed;
		const char *slow = getenv("ZTMETRO_SLOW_MOTION");
		if (slow && atoi(slow) != 0) {
			zmc.entrance_rate *= 5.0;
		}
		/* ZTMETRO_NO_ENTRANCE: the shell brings the window in itself (a
		 * call's Readerboard swivel): the page is drawn settled at once */
		if (getenv("ZTMETRO_NO_ENTRANCE")) {
			zmc.entrance = false;
			zmc_redraw();
			return;
		}
		zmc.entrance = true;
		const char *stamp = getenv("ZTMETRO_ENTER_MS");
		uint32_t at = stamp ? (uint32_t)strtoul(stamp, NULL, 10) : 0;
		begin_animation(false, true, zmc.page, -1, at);
		return;
	}
	if (settle_when_configured) {
		settle_when_configured = false;
		/* Hidden surfaces receive no frame callbacks. Commit one complete
		 * frame now, so returning cannot expose a paused, half-empty page. */
		if (!zmc.quit_after_anim) {
			if (zmc.frame) {
				wl_callback_destroy(zmc.frame);
				zmc.frame = NULL;
			}
			if (zmc.anim_active) {
				if (zmc.anim_target_pending) gpu_prepare_destination(zmc.anim_to);
				zmc.anim_start = now_ms() - zmc.anim_total;
			}
			/* (gpu_prepare_destination has waited for the turn's thread) */
			zmc_apply_resize();
			present();
		}
	}
	/* A new size: taken now, between events, unless the page turn's thread is
	 * drawing; then at the first round of the main loop after it is done. */
	if (resize_pending && zmc_apply_resize()) {
		zmc_redraw();
	}
}

static const struct xdg_surface_listener xdg_surface_listener = {
	.configure = xdg_surface_configure,
};

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *xdg_toplevel,
		int32_t width, int32_t height, struct wl_array *states) {
	bool active = false;
	uint32_t *state;
	wl_array_for_each(state, states) {
		if (*state == XDG_TOPLEVEL_STATE_ACTIVATED) active = true;
	}
	/* Activation must commit a fresh complete buffer as well: the shell
	 * waits for this configure's buffer before revealing resumed Settings. */
	if (zmc.configured && ((active && toplevel_ever_active) || (toplevel_active && !active)))
		settle_when_configured = true;
	if (active) toplevel_ever_active = true;
	toplevel_active = active;
	zmc.active = active;	/* apps pause what they hold when they lose the front */
	if (width > 0 && height > 0) {
		if (!zmc.configured) {
			/* nothing drawn yet: the first page is laid out at this size */
			zmc.width = width;
			zmc.height = height;
			landscape = width > height;
			if (zmg_ready()) {
				zmg_size(width, height, zmc.scale);	/* (before anything is drawn: zmg_size) */
			}
		} else if (!test_turned) {
			/* kept until it can be taken whole (xdg_surface_configure) */
			resize_ask(width, height);
		}
	}
}

static void xdg_toplevel_close(void *data, struct xdg_toplevel *xdg_toplevel) {
	zmc.running = false;
}

static const struct xdg_toplevel_listener xdg_toplevel_listener = {
	.configure = xdg_toplevel_configure,
	.close = xdg_toplevel_close,
};

static void wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
	xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = { .ping = wm_base_ping };

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version) {
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		zmc.compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		zmc.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, wl_subcompositor_interface.name) == 0) {
		subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		zmc.wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(zmc.wm_base, &wm_base_listener, NULL);
	} else if (strcmp(interface, wl_seat_interface.name) == 0) {
		zmc.seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
		wl_seat_add_listener(zmc.seat, &seat_listener, NULL);
	}
}

static void registry_remove(void *data, struct wl_registry *registry, uint32_t name) {}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_remove,
};


/* The slider under the finger follows it; `done` when the finger lifts. */
/*
 * A slider under the finger is drawn on the GPU over the cached page: the
 * track, the thumb and the percentage, from rectangles and a strip of
 * pre-drawn digits. Drawing the whole page again in Cairo for every move
 * kept a core busy (enough to wake the performance daemon's boost) and the
 * thumb trailed the finger. The page is drawn again once, when it lets go.
 */
static cairo_surface_t *digits;		/* "0123456789%" at DIGIT_CELL points apart */
static double digit_w[11];
#define DIGIT_CELL	14
#define DIGIT_SIZE	14
#define DIGIT_H		22

static void digits_ensure(int scale) {
	static int made_at, made_theme;
	if (digits && made_at == scale && made_theme == zmc.theme) {
		return;
	}
	if (digits) {
		zmg_forget(digits);
		cairo_surface_destroy(digits);
	}
	made_at = scale;
	made_theme = zmc.theme;
	digits = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 11 * DIGIT_CELL * scale, DIGIT_H * scale);
	cairo_t *cr = cairo_create(digits);
	cairo_scale(cr, scale, scale);
	/* in the ink zmc_slider writes the percentage in: white on black was
	 * invisible on a light page (DotMatrix keeps its white) */
	if (dotmatrix()) {
		cairo_set_source_rgb(cr, 1, 1, 1);
	} else {
		zmc_fg(cr);
	}
	for (int i = 0; i < 11; i++) {
		char glyph[2] = { i < 10 ? (char)('0' + i) : '%', 0 };
		digit_w[i] = zmc_text_width(glyph, FONT_SEMIBOLD, DIGIT_SIZE);
		zmc_text(cr, glyph, FONT_SEMIBOLD, DIGIT_SIZE, i * DIGIT_CELL, 0, 0);
	}
	cairo_destroy(cr);
	cairo_surface_flush(digits);
}

static void draw_slider_live(double s) {
	struct zmc_hit *h = &zmc.slider;
	double y = h->y - zmc.scroll;	/* page to screen */
	if (y < HEADER_H || y > zmc.height) {
		return;
	}
	float r = ((zmc.accent >> 16) & 255) / 255.0f;
	float g = ((zmc.accent >> 8) & 255) / 255.0f, b = (zmc.accent & 255) / 255.0f;
	double track = y + 24, fill = h->w * slider_live / 100.0;
	zmg_rect_theme(h->x - 6, track - 8, h->w + 12, 20, false);	/* the old thumb and fill */
	zmg_rect(h->x, track, h->w, 4, 0.22f, 0.22f, 0.22f);
	zmg_rect(h->x, track, fill, 4, r, g, b);
	zmg_rect_theme(h->x + fill - 5, track - 7, 10, 18, true);
	/* the percentage, where zmc_slider writes it */
	digits_ensure((int)s);
	double x = h->x + h->w - 42;
	zmg_rect_theme(x - 2, y - 1, 46, DIGIT_H, false);
	char text[8];
	snprintf(text, sizeof(text), "%d%%", slider_live);
	for (const char *c = text; *c; c++) {
		int i = *c == '%' ? 10 : *c - '0';
		struct zmg_vertex q[4] = { {x, y, 0}, {x + DIGIT_CELL, y, 0},
			{x, y + DIGIT_H, 0}, {x + DIGIT_CELL, y + DIGIT_H, 0} };
		zmg_surface(digits, 1, i * DIGIT_CELL * s, 0, (i + 1) * DIGIT_CELL * s, DIGIT_H * s, q, 1);
		x += digit_w[i];
	}
}

static void slider_set(double x, bool done) {
	int value = (int)lround((x - zmc.slider.x) / zmc.slider.w * 100);
	value = value < 0 ? 0 : value > 100 ? 100 : value;
	int fine = (int)lround((x - zmc.slider.x) / zmc.slider.w * 1000);
	zmc.slider_permille = fine < 0 ? 0 : fine > 1000 ? 1000 : fine;
	static int notch = -1;
	if (value / 10 != notch) {
		if (notch >= 0) {
			zmc_haptic("tick slide");	/* a notch every tenth of the way */
		}
		notch = value / 10;
	}
	if (done) {
		notch = -1;
	}
	if (zmc.app->slide) {
		zmc.app->slide(zmc.slider.action, value, done);
	}
	if (!done && zmg_ready()) {
		slider_live = value;	/* drawn over the page, not into it */
		present();
		return;
	}
	slider_live = -1;
	zmc_redraw();
}

static void zmc_activate(struct zmc_hit *hit) {
	zmc_haptic("tap");
	if (hit->action == ZMC_ACT_PIVOT) {
		zmc.pivot_page = hit->arg;
		zmc.swipe_dx = 0;
		pivot_go(-zmc.width, 0);
		return;
	}
	if (hit->action == ZMC_ACT_BACK) {
		if (zmc.app->back) {
			zmc.app->back();	/* the title goes up a page, never out */
		}
		return;
	}
	if (zmc.app->activate) {
		zmc.app->activate(hit->action, hit->arg);
	}
	if (board_keep_page) {
		board_keep_page = false;	/* (the board has asked for its own frames) */
	} else if (zmc.anim_active && (zmc.anim_cache_ready || zmc.anim_target_pending)) {
		present();	/* zmc_go() already prepared the destination */
	} else {
		zmc_redraw();
	}
}

void zmc_quit(void) {
	if (zmc.anim_active || !zmc.configured) {
		zmc.running = false;
		return;
	}
	/* closing: the page's rows leave first, as they were last drawn. Drawn
	 * again first (something had asked for a redraw), Settings' first page
	 * held the exit back 350 ms on the J5 before its first frame */
	if (zmc.cache && cairo_image_surface_get_width(zmc.cache) == zmc.width * zmc.scale) {
		zmc.cache_stale = false;
	}
	zmc.quit_after_anim = true;
	begin_animation(true, false, zmc.page, -1, 0);
}

void zmc_back(void) {
	if (zmc.anim_active) {
		return;
	}
	if (zmc_board_up()) {
		zmc_board_close();
		return;
	}
	if (!zmc.app->back || !zmc.app->back()) {
		zmc_quit();
	}
}

double zmc_switch(cairo_t *cr, double y, const char *title, bool on, int action) {
	zmc_fg(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 21, MARGIN, y, zmc.width - 2 * MARGIN - 64);
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, on ? "On" : "Off", FONT_REGULAR, 13, MARGIN, y + 26, 0);
	zmc_toggle(cr, zmc.width - MARGIN - 54, y + 4, on);
	zmc_add_hit(0, y - 4, zmc.width, 52, action, 0);
	return y + 66;
}

static bool osk_wanted;		/* (see zmc_keyboard) */
static int osk_told = -1;
static void osk_tell(const char *line);

double zmc_textbox(cairo_t *cr, double y, const char *caption, const char *value, bool focused,
		int action, int arg) {
	double w = zmc.width - 2 * MARGIN, h = 38;
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, caption, FONT_REGULAR, 13, MARGIN, y, 0);
	y += 22;
	/* the box: white with black text while it is being typed into */
	if (dotmatrix()) {
		/* lit dots on a dim box: black type on lit dots cannot be read */
		cairo_set_source_rgb(cr, focused ? 0.3 : 0.16, focused ? 0.3 : 0.16, focused ? 0.3 : 0.16);
	} else if (focused) {
		cairo_set_source_rgb(cr, 1, 1, 1);
	} else {
		cairo_set_source_rgb(cr, 0.78, 0.78, 0.78);
	}
	cairo_rectangle(cr, MARGIN, y, w, h);
	cairo_fill(cr);
	if (dotmatrix()) {
		cairo_set_source_rgb(cr, 1, 1, 1);
	} else {
		cairo_set_source_rgb(cr, 0, 0, 0);
	}
	char shown[160];
	snprintf(shown, sizeof(shown), "%s%s", value, focused ? "|" : "");
	zmc_text(cr, shown, FONT_REGULAR, 17, MARGIN + 8, y + 8, 0);
	zmc_add_hit(0, y - 24, zmc.width, h + 30, action, arg);
	if (focused && osk_wanted) {
		/* where this box ends in the window: the shell lifts the app over the keyboard by it */
		int bottom = (int)lround(y + h - zmc.scroll);
		if (bottom != osk_told) {
			char line[48];
			osk_told = bottom;
			snprintf(line, sizeof(line), "osk show %d\n", bottom);
			osk_tell(line);
		}
	}
	return y + h + 16;
}

/* The shell has the keyboard: asked for down its control pipe. */
/* The keyboard: asked of the shell, which lays it over the app and lifts the
 * app if the box being typed into would be under it. Where that box ends is
 * told as it is drawn (zmc_textbox), and again if it is drawn somewhere else. */
static void osk_tell(const char *line) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	char path[300];
	if (!runtime) {
		return;
	}
	snprintf(path, sizeof(path), "%s/ztmetro.ctl", runtime);
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		if (write(fd, line, strlen(line)) < 0) {}
		close(fd);
	}
}

void zmc_keyboard(bool show) {
	osk_wanted = show;
	osk_told = -1;
	osk_tell(show ? "osk show\n" : "osk hide\n");
}

void zmc_osk_box(int bottom) {
	if (!osk_wanted || bottom == osk_told) {
		return;
	}
	char line[48];
	osk_told = bottom;
	snprintf(line, sizeof(line), "osk show %d\n", bottom);
	osk_tell(line);
}

/* ---- a new size ----------------------------------------------------------------
 *
 * The shell may give the window a new size at any moment: the phone turned to
 * landscape and back. The size waits (resize_pending) and is taken here, between
 * events and never while the page turn's thread draws (it reads the size), so
 * that a frame is laid out for one size throughout. Taking it lets go of the
 * finger (what it was on is elsewhere now: a lift must not tap whatever is
 * there instead), lands what was moving, closes a board and a menu, and drops
 * every picture drawn at the old size. The page is drawn again at the next
 * frame. Returns false when there was nothing to take, or not yet. */
static bool zmc_apply_resize(void) {
	if (!resize_pending || bg.busy || resizing) {
		return false;
	}
	resizing = true;	/* (an app's present() from here on waits for the end) */
	resize_pending = false;
	/* the finger, as touch_cancel lets it go but at once: no press easing out
	 * over a row that has moved. A slider keeps the value it was dragged to. */
	hold_at = 0;
	held = false;
	board_touch_cancel();
	if (app_touch_id >= 0) {
		int32_t id = app_touch_id;
		app_touch_id = -1;
		zmc.app->touch(3, id, 0, 0, 0);
	}
	if (zmc.touching && zmc.sliding && zmc.app->slide && zmc.slider.w > 0) {
		int value = (int)lround((zmc.last_y - zmc.slider.x) / zmc.slider.w * 100);
		zmc.app->slide(zmc.slider.action, value < 0 ? 0 : value > 100 ? 100 : value, true);
	}
	zmc.touching = false;
	zmc.sliding = false;
	slider_live = -1;
	zmc.button_down = false;
	zmc.moved = false;
	zmc.axis = 0;
	zmc.press_from = zmc.press_to = 0;
	zmc.press_start = 0;
	zmc.fling = false;
	zmc.vel = 0;
	/* a menu over the page was placed for the old one: closed, as a tap beside
	 * it closes it (zmc_menu's last hit covers everything) */
	for (int i = zmc.n_hits - 1; i >= 0; i--) {
		struct zmc_hit *h = &zmc.hits[i];
		if (h->h >= 100000 && h->x == 0 && h->y == 0) {
			if (h->action && zmc.app->activate) {
				zmc.app->activate(h->action, h->arg);
			}
			break;
		}
	}
	/* the tabs: a slide lands where it was going, measured at the old width
	 * (the next tab, or this one again); a drag under the finger goes back */
	if (zmc.slide_active) {
		long k = lround(-zmc.slide_target / zmc.width);
		zmc.slide_active = false;
		if (k % 2 != 0) {
			pivot_done();
		}
	}
	zmc.swiping = zmc.spring = false;
	zmc.swipe_dx = 0;
	/* a page change or the first page's entrance ends now (present() finishes
	 * it at the next frame, the page drawn at the new size); a destination not
	 * drawn yet is not drawn at the old one */
	if (zmc.anim_active) {
		zmc.anim_target_pending = false;
		zmc.anim_prepared = false;
		zmc.anim_cache_ready = false;
		zmc.anim_start = now_ms() - zmc.anim_total;
	}
	board_drop();
	/* the size itself; the rows' thread reads it while it draws a row */
	zmc_list_lock(true);
	zmc.width = resize_w;
	zmc.height = resize_h;
	landscape = zmc.width > zmc.height;
	zmc_list_lock(false);
	/* what was drawn at the old size: the page (made again at the new size,
	 * not kept at the largest it ever was), the list's rows, those drawn ahead
	 * on the thread, both tabs, the page behind */
	if (zmc.cache) {
		zmg_forget(zmc.cache);
		cairo_surface_destroy(zmc.cache);
		zmc.cache = NULL;
	}
	vl_slots_set = false;	/* (vl_get forgets them, on this thread) */
	pthread_mutex_lock(&vl_q);
	for (int i = 0; i < VL_READY; i++) {
		if (!vl_ready[i].busy) {
			vl_ready[i].row = -1;
		}
	}
	pthread_mutex_unlock(&vl_q);
	pivot_forget();
	back_forget();
	zmc.n_hits = 0;		/* nothing of the old layout to tap until it is drawn again */
	zmc.cache_stale = true;
	resize_clamp = true;
	osk_told = -1;		/* the box being typed into is told again where it ends */
	if (zmc.app->resized) {
		zmc.app->resized();
	}
	resizing = false;
	zmc.dirty = true;
	return true;
}

double zmc_text_width(const char *s, const char *font, double size) {
	if (dotmatrix()) {
		return dm_type_width(s, size);
	}
	cairo_surface_t *scratch = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
	cairo_t *cr = cairo_create(scratch);
	PangoLayout *layout = pango_cairo_create_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(font);
	int w, h;
	pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
	pango_layout_set_font_description(layout, desc);
	pango_layout_set_text(layout, s, -1);
	pango_layout_get_pixel_size(layout, &w, &h);
	pango_font_description_free(desc);
	g_object_unref(layout);
	cairo_destroy(cr);
	cairo_surface_destroy(scratch);
	return w;
}

void zmc_text_centred(cairo_t *cr, const char *s, const char *font, double size, double cx, double y) {
	zmc_text(cr, s, font, size, cx - zmc_text_width(s, font, size) / 2, y, 0);
}

struct wifi_args { double x, y, size; int bars; };
static void wifi_shape(cairo_t *cr, void *data) {
	const struct wifi_args *a = data;
	int saved = zmc.style;
	zmc.style = ZMC_STYLE_METRO;	/* the shape itself, to be dotted */
	zmc_wifi_glyph(cr, a->x, a->y, a->size, a->bars);
	zmc.style = saved;
}

void zmc_wifi_glyph(cairo_t *cr, double x, double y, double size, int bars) {
	if (dotmatrix()) {
		struct wifi_args a = { x, y, size, bars };
		dm_dotify(cr, x, y, size, size, size / 7, wifi_shape, &a);
		return;
	}
	/* a quarter fan standing on its point at the bottom middle */
	double cx = x + size / 2, cy = y + size * 0.86, r = size * 0.78;
	double red, green, blue, alpha;
	cairo_pattern_get_rgba(cairo_get_source(cr), &red, &green, &blue, &alpha);
	cairo_save(cr);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	cairo_set_line_width(cr, size * 0.1);
	for (int i = 0; i < 3; i++) {
		cairo_set_source_rgba(cr, red, green, blue, bars >= i + 2 ? alpha : alpha * 0.3);
		cairo_new_sub_path(cr);
		cairo_arc(cr, cx, cy, r * (0.45 + 0.275 * i), -M_PI * 0.75, -M_PI * 0.25);
		cairo_stroke(cr);
	}
	cairo_set_source_rgba(cr, red, green, blue, bars >= 1 ? alpha : alpha * 0.3);
	cairo_arc(cr, cx, cy - size * 0.03, size * 0.09, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_restore(cr);
}

/* The glyphs of the round buttons, drawn in a box 20 points across about (0, 0). */
static void round_glyph(cairo_t *cr, const char *g) {
	cairo_set_line_width(cr, 2);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (!strcmp(g, "call")) {
		/* a handset: two ends and the arc between them */
		cairo_save(cr);
		cairo_rotate(cr, -M_PI / 4);
		cairo_set_line_width(cr, 2.2);
		cairo_arc(cr, 0, 9, 13, -M_PI * 0.72, -M_PI * 0.28);
		cairo_stroke(cr);
		cairo_rectangle(cr, -10.5, -3.6, 5.5, 5);
		cairo_rectangle(cr, 5, -3.6, 5.5, 5);
		cairo_fill(cr);
		cairo_restore(cr);
	} else if (!strcmp(g, "message")) {
		cairo_move_to(cr, -9, -7);
		cairo_line_to(cr, 9, -7);
		cairo_line_to(cr, 9, 4);
		cairo_line_to(cr, -2, 4);
		cairo_line_to(cr, -7, 9);
		cairo_line_to(cr, -7, 4);
		cairo_line_to(cr, -9, 4);
		cairo_close_path(cr);
		cairo_stroke(cr);
	} else if (!strcmp(g, "search")) {
		cairo_new_path(cr);
		cairo_arc(cr, -2.5, -2.5, 7, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, 2.6, 2.6);
		cairo_line_to(cr, 10, 10);
		cairo_stroke(cr);
	} else if (!strcmp(g, "add")) {
		cairo_move_to(cr, -8, 0);
		cairo_line_to(cr, 8, 0);
		cairo_move_to(cr, 0, -8);
		cairo_line_to(cr, 0, 8);
		cairo_stroke(cr);
	} else if (!strcmp(g, "save")) {
		cairo_rectangle(cr, -8, -8, 16, 16);
		cairo_stroke(cr);
		cairo_rectangle(cr, -4, -8, 8, 5);
		cairo_fill(cr);
		cairo_rectangle(cr, -4.5, 1, 9, 7);
		cairo_stroke(cr);
	} else if (!strcmp(g, "edit")) {
		cairo_move_to(cr, -8, 8);
		cairo_line_to(cr, -7, 3);
		cairo_line_to(cr, 4, -8);
		cairo_line_to(cr, 8, -4);
		cairo_line_to(cr, -3, 7);
		cairo_close_path(cr);
		cairo_stroke(cr);
	} else if (!strcmp(g, "delete")) {
		cairo_move_to(cr, -8, -5);
		cairo_line_to(cr, 8, -5);
		cairo_move_to(cr, -3, -5);
		cairo_line_to(cr, -3, -8);
		cairo_line_to(cr, 3, -8);
		cairo_line_to(cr, 3, -5);
		cairo_move_to(cr, -6, -5);
		cairo_line_to(cr, -5, 9);
		cairo_line_to(cr, 5, 9);
		cairo_line_to(cr, 6, -5);
		cairo_stroke(cr);
	} else if (!strcmp(g, "send")) {
		cairo_move_to(cr, -9, -8);
		cairo_line_to(cr, 9, 0);
		cairo_line_to(cr, -9, 8);
		cairo_line_to(cr, -6, 0);
		cairo_close_path(cr);
		cairo_stroke(cr);
	} else if (!strcmp(g, "cancel")) {
		cairo_move_to(cr, -7, -7);
		cairo_line_to(cr, 7, 7);
		cairo_move_to(cr, 7, -7);
		cairo_line_to(cr, -7, 7);
		cairo_stroke(cr);
	} else if (!strcmp(g, "back")) {
		cairo_move_to(cr, 8, 0);
		cairo_line_to(cr, -8, 0);
		cairo_move_to(cr, -2, -6);
		cairo_line_to(cr, -8, 0);
		cairo_line_to(cr, -2, 6);
		cairo_stroke(cr);
	} else if (!strcmp(g, "refresh")) {
		cairo_arc(cr, 0, 0, 8, -M_PI * 0.2, M_PI * 1.35);
		cairo_stroke(cr);
		cairo_move_to(cr, 8, -8);
		cairo_line_to(cr, 7, -2.5);
		cairo_line_to(cr, 2, -4.5);
		cairo_stroke(cr);
	} else if (!strcmp(g, "people")) {
		cairo_arc(cr, 0, -4.5, 4, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_arc(cr, 0, 9, 8.5, -M_PI, 0);
		cairo_fill(cr);
	} else if (!strcmp(g, "keypad")) {
		for (int i = 0; i < 9; i++) {
			cairo_arc(cr, (i % 3 - 1) * 7, (i / 3 - 1) * 7, 1.8, 0, 2 * M_PI);
			cairo_fill(cr);
		}
	}
}

void zmc_gpu_quad_region(cairo_surface_t *source, unsigned revision, double x, double y,
		double w, double h, const double c[4][3], double alpha) {
	struct zmg_vertex q[4];
	for (int i = 0; i < 4; i++) {
		q[i] = (struct zmg_vertex){ (float)c[i][0], (float)c[i][1], (float)c[i][2] };
	}
	zmg_surface(source, revision, x, y, x + w, y + h, q, (float)alpha);
}

void zmc_gpu_quad(cairo_surface_t *source, unsigned revision, const double c[4][3], double alpha) {
	zmc_gpu_quad_region(source, revision, 0, 0, cairo_image_surface_get_width(source),
		cairo_image_surface_get_height(source), c, alpha);
}

void *zmc_gpu_dmabuf_import(int w, int h, uint32_t fourcc, uint64_t modifier, int planes,
		const int *fds, const uint32_t *offsets, const uint32_t *strides) {
	return zmg_dmabuf_import(w, h, fourcc, modifier, planes, fds, offsets, strides);
}

void zmc_gpu_dmabuf_free(void *image) {
	zmg_dmabuf_free(image);
}

void zmc_gpu_dmabuf(void *image, const double c[4][3], double alpha) {
	struct zmg_vertex q[4];
	for (int i = 0; i < 4; i++) {
		q[i] = (struct zmg_vertex){ (float)c[i][0], (float)c[i][1], (float)c[i][2] };
	}
	zmg_dmabuf_draw(image, q, (float)alpha);
}

void zmc_gpu_rect(double x, double y, double w, double h, double r, double g, double b) {
	zmg_rect(x, y, w, h, (float)r, (float)g, (float)b);
}

void zmc_present(void) {
	present();
}

/* a picture handed to the GPU ahead of its first use (it is uploaded now, not in a frame) */
void zmc_gpu_prepare(cairo_surface_t *source, unsigned revision) {
	zmg_prepare(source, revision);
}

bool zmc_gpu_ready(void) {
	return zmg_ready();
}

/* ---- named transitions (ztmetro/core; see the Lumia 530 notes) -------------
 *
 * The standard Windows Phone 8.1 transitions, read out of a Lumia 530's
 * compiled Iris markup. Values are the firmware's; the Exp/Log/SCurve curves
 * are rebuilt from the names and weights it stores. zmc_transition() draws one
 * frame on the GPU, for an app's .overlay (see zmc_gpu_quad). */

struct ztanim {
	const char *name;
	int axis;		/* 0 vertical (Y), 1 horizontal (X), 2 in-plane (Z) */
	double from_deg, to_deg, pivot, from_scale, to_scale, from_dy, to_dy;
	double from_alpha, to_alpha, ms, weight;
	char curve;		/* 'e' exp, 'l' log, 's' scurve, 'o' overshoot */
};

static const struct ztanim ztanims[] = {
	{ "turnstile-in",     0, -80, 0, 0.0, 1, 1, 0, 0, 1, 1, 350, 60, 'l' },
	{ "turnstile-out",    0, 0, 50, 0.0, 1, 1, 0, 0, 1, 0, 128, 60, 'e' },
	{ "swivel-in",        1, ZB_SWIVEL_IN_DEG, 0, 0.5, 1, 1, 0, 0, 1, 1, ZB_SWIVEL_IN_MS, ZB_SWIVEL_IN_WEIGHT, 'l' },
	{ "swivel-out",       1, 0, ZB_SWIVEL_OUT_DEG, 0.5, 1, 1, 0, 0, 1, 1, ZB_SWIVEL_OUT_MS, ZB_SWIVEL_OUT_WEIGHT, 'e' },
	{ "continuum-hide",   1, 0, 80, 0.0, 1, 1, 0, 120, 1, 0, 120, 60, 'e' },
	{ "continuum-show",   1, -50, 0, 0.0, 1.5, 1, -60, 0, 0, 1, 350, 60, 'l' },
	/* (only for the motion catalogue, zrndevtest: the board is Swivel) */
	{ "readerboard-in",   1, -45, 0, 0.0, 1, 1, 0, 0, 0, 1, 166, 60, 'l' },
	{ "readerboard-out",  1, 0, 90, 0.0, 1, 1, 0, 0, 1, 0, 166, 60, 'e' },
	{ "slide-up-fade-in", 0, 0, 0, 0.0, 1, 1, 24, 0, 0, 1, 240, 150, 'l' },
	{ "rotate-90",        2, 90, 0, 0.5, 1, 1, 0, 0, 1, 1, 167, 7.5, 's' },
	{ "fade-in",          0, 0, 0, 0.0, 1, 1, 0, 0, 0, 1, 350, 150, 'l' },
	{ "fade-out",         0, 0, 0, 0.0, 1, 1, 0, 0, 1, 0, 150, 150, 'e' },
	{ "tile-flip-notify", 1, -180, 0, 0.5, 1, 1, 0, 0, 1, 1, 520, 0, 'o' },
};
#define N_ZTANIMS (int)(sizeof(ztanims) / sizeof(ztanims[0]))

static double zt_shape(char c, double w, double t) {
	double k = w / 30.0;
	switch (c) {
	case 'e': return (exp(k * t) - 1) / (exp(k) - 1);
	case 'l': return 1 - (exp(k * (1 - t)) - 1) / (exp(k) - 1);
	case 's': { double f0 = 1/(1+exp(w/2)), f1 = 1/(1+exp(-w/2));
		return (1/(1+exp(-w*(t-0.5))) - f0) / (f1 - f0); }
	default: return t;
	}
}

static const struct ztanim *zt_find(const char *name) {
	for (int i = 0; i < N_ZTANIMS; i++) {
		if (strcmp(ztanims[i].name, name) == 0) {
			return &ztanims[i];
		}
	}
	return NULL;
}

double zmc_transition_ms(const char *name) {
	const struct ztanim *A = zt_find(name);
	return A ? A->ms : 0;
}

/* Where a rectangle's corners are at progress t, and how visible it is. */
static double zt_corners(const struct ztanim *A, double t, double x, double y, double w, double h,
		double c[4][3]) {
	if (t < 0) t = 0; else if (t > 1) t = 1;
	double deg, e;
	if (A->curve == 'o') {
		/* the live-tile notify flip: -180 -> 35 (Log 10) -> -6 (SCurve 10) -> 0 */
		if (t < 0.367) deg = -180 + (35 - -180) * zt_shape('l', 10, t / 0.367);
		else if (t < 0.833) deg = 35 + (-6 - 35) * zt_shape('s', 10, (t - 0.367) / (0.833 - 0.367));
		else deg = -6 + (0 - -6) * (t - 0.833) / (1 - 0.833);
		e = 1;
	} else {
		e = zt_shape(A->curve, A->weight, t);
		deg = A->from_deg + (A->to_deg - A->from_deg) * e;
	}
	double scale = A->from_scale + (A->to_scale - A->from_scale) * e;
	double dy = A->from_dy + (A->to_dy - A->from_dy) * e;
	double alpha = A->from_alpha + (A->to_alpha - A->from_alpha) * e;
	double a = deg * M_PI / 180;
	double lx[4] = { 0, w, 0, w }, ly[4] = { 0, 0, h, h };
	for (int i = 0; i < 4; i++) {
		double px = lx[i] - w / 2, py = ly[i] - h / 2, pz = 0;
		if (A->axis == 0) { double u = lx[i] - w * A->pivot; px = w * A->pivot - w/2 + u*cos(a); pz = u*sin(a); }
		else if (A->axis == 1) { double u = ly[i] - h * A->pivot; py = h * A->pivot - h/2 + u*cos(a); pz = u*sin(a); }
		else { double rx = px*cos(a) - py*sin(a), ry = px*sin(a) + py*cos(a); px = rx; py = ry; }
		c[i][0] = x + w/2 + px*scale;
		c[i][1] = y + dy + h/2 + py*scale;
		c[i][2] = pz*scale;
	}
	return alpha;
}

bool zmc_transition(const char *name, double t, double x, double y, double w, double h,
		cairo_surface_t *source, unsigned rev) {
	const struct ztanim *A = zt_find(name);
	if (!A) {
		return false;
	}
	double c[4][3];
	double alpha = zt_corners(A, t, x, y, w, h, c);
	zmc_gpu_quad(source, rev, c, alpha);
	return true;
}

/* ---- the board: Swivel (see zrnmetrocore.h; the numbers are in zrnboard.h) ----
 *
 * One picture holds all the tiles, laid out as on the screen, so it is one upload
 * however many there are. Each tile moves by itself, as a GPU quad of it. */

enum { BOARD_HIDDEN, BOARD_IN, BOARD_SHOWN, BOARD_OUT };
static struct {
	struct zmc_board b;
	int state, rows;
	uint32_t start;
	double came_ms;	/* closing: how far it had got coming in */
	bool clock_waits;	/* the clock starts at the frame that shows it, after any redraw */
	double clock_from;	/* and from here */
	void (*apply)(void);	/* a choice, made once the rows have gone (zmc_board_choose) */
	cairo_surface_t *atlas, *box, *label, *black;
	unsigned revision;
	double label_h;
	int touch;
	bool touched, moved;
	double down_x, down_y;
} bd;

/* /tmp/zmc-framelog exists: the time of each frame of it, to /tmp/zmc-frames.log. */
static FILE *board_log;

static double board_clock(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static int board_scale(void) {
	return zmc.scale > 0 ? zmc.scale : 1;
}

static void board_atlas_draw(void) {
	int s = board_scale();
	double pitch = bd.b.cell_h + bd.b.gap;
	if (!bd.atlas) {
		bd.atlas = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, zmc.width * s,
			(int)ceil(bd.rows * pitch * s));
	}
	cairo_t *cr = cairo_create(bd.atlas);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_scale(cr, s, s);
	for (int i = 0; i < bd.b.count; i++) {
		cairo_save(cr);
		cairo_translate(cr, bd.b.x0 + (i % bd.b.cols) * (bd.b.cell_w + bd.b.gap),
			(i / bd.b.cols) * pitch);
		bd.b.draw_cell(cr, i, bd.b.cell_w, bd.b.cell_h);
		cairo_restore(cr);
	}
	cairo_destroy(cr);
	cairo_surface_flush(bd.atlas);
	bd.revision++;
}

static void board_free(void) {
	cairo_surface_t **all[] = { &bd.atlas, &bd.box, &bd.label };
	for (int i = 0; i < 3; i++) {
		if (*all[i]) {
			zmg_forget(*all[i]);
			cairo_surface_destroy(*all[i]);
			*all[i] = NULL;
		}
	}
}

/* How long before the rows start, coming in. */
static double board_lead_ms(void) {
	return bd.b.picker ? (bd.b.draw_box ? ZB_BOX_MS : 0) + ZB_PAGE_OUT_MS : 0;
}

void zmc_board_open(const struct zmc_board *board) {
	/* (no GPU: no way to show it, and it would take every touch) */
	if (!board || !board->draw_cell || board->count <= 0 || board->cols <= 0 ||
			bd.state != BOARD_HIDDEN || zmc.anim_active || (zmc.configured && !zmg_ready())) {
		return;
	}
	double log0 = board_clock();
	if (!board_log && access("/tmp/zmc-framelog", F_OK) == 0) {
		board_log = fopen("/tmp/zmc-frames.log", "a");
	}
	bd.b = *board;
	board_fit();
	bd.rows = (bd.b.count + bd.b.cols - 1) / bd.b.cols;
	board_atlas_draw();
	int s = board_scale();
	if (board->draw_box && board->box_w > 0 && board->box_h > 0) {
		bd.box = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)ceil(board->box_w * s),
			(int)ceil(board->box_h * s));
		cairo_t *cr = cairo_create(bd.box);
		cairo_scale(cr, s, s);
		board->draw_box(cr, board->box_w, board->box_h);
		cairo_destroy(cr);
		cairo_surface_flush(bd.box);
	}
	if (board->label) {
		bd.label_h = 24;
		bd.label = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, zmc.width * s, (int)ceil(bd.label_h * s));
		cairo_t *cr = cairo_create(bd.label);
		cairo_scale(cr, s, s);
		zmc_fg(cr);
		zmc_text(cr, board->label, FONT_SEMIBOLD, 13.5, board->x0, 2, 0);
		cairo_destroy(cr);
		cairo_surface_flush(bd.label);
	}
	/* the scrim, and the "old page gone" of a picker: the theme's background
	 * (black in dark and DotMatrix, white in light), made again if the theme
	 * has changed since */
	uint32_t scrim = 0xff000000u | (dotmatrix() ? 0 : zmc_bg_color());
	if (bd.black && *(uint32_t *)cairo_image_surface_get_data(bd.black) != scrim) {
		zmg_forget(bd.black);
		cairo_surface_destroy(bd.black);
		bd.black = NULL;
	}
	if (!bd.black) {
		bd.black = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
		*(uint32_t *)cairo_image_surface_get_data(bd.black) = scrim;
		cairo_surface_mark_dirty(bd.black);
	}
	zmc.fling = false;
	zmc.vel = 0;
	bd.state = zmc.configured ? BOARD_IN : BOARD_SHOWN;	/* (a picture of it: at rest) */
	bd.start = zmc_now_ms();
	bd.clock_waits = true;
	bd.clock_from = 0;
	bd.apply = NULL;
	board_keep_page = true;	/* it does not change what is under it */
	if (board_log) {
		fprintf(board_log, "open %.1f %.1f\n", log0, board_clock() - log0);
	}
	present();
}

/* Since it opened or began to close, in the board's time. */
static double board_ms(void) {
	double slow = 1;
#ifdef ZMC_BOARD_TEST
	/* a number in /tmp/zmc-board-slow: that many times slower, to record it */
	static double read;
	if (!read) {
		char e[16];
		zmc_read_file("/tmp/zmc-board-slow", e, sizeof(e));
		read = atof(e) > 0 ? atof(e) : 1;
	}
	slow = read;
#endif
	return (double)(uint32_t)(zmc_now_ms() - bd.start) / slow;
}

void zmc_board_close(void) {
	if (bd.state == BOARD_HIDDEN || bd.state == BOARD_OUT) {
		return;
	}
	/* closed on its way in: each tile goes from the angle it has */
	bd.came_ms = bd.state == BOARD_IN ? board_ms() - board_lead_ms() : HUGE_VAL;
	bd.state = BOARD_OUT;
	bd.start = zmc_now_ms();
	bd.clock_waits = true;
	bd.clock_from = 0;
	present();
}

void zmc_board_choose(void (*apply)(void)) {
	if (bd.state == BOARD_HIDDEN || bd.state == BOARD_OUT) {
		return;
	}
	bd.apply = apply;
	board_keep_page = true;
	zmc_board_close();
}

bool zmc_board_up(void) {
	return bd.state != BOARD_HIDDEN;
}

void zmc_board_redraw(void) {
	if (bd.state != BOARD_HIDDEN) {
		board_atlas_draw();
		present();
	}
}

static void board_forget(void) {
	if (bd.state == BOARD_HIDDEN) {
		return;
	}
	bd.state = BOARD_HIDDEN;
	board_free();
	if (bd.apply) {
		void (*apply)(void) = bd.apply;
		bd.apply = NULL;
		apply();	/* a page change took it: the choice still stands */
		if (bd.b.closed) {
			bd.b.closed();
		}
		zmc.cache_stale = true;
	}
}

/* A new size: the board goes at once, not turning out, its tiles laid out for
 * the old one. A choice made on it still stands; closed() runs either way. */
static void board_drop(void) {
	if (bd.state == BOARD_HIDDEN) {
		return;
	}
	void (*closed)(void) = bd.b.closed;
	bool chosen = bd.apply != NULL;
	board_forget();	/* (runs the choice, and closed() after it) */
	if (closed && !chosen) {
		closed();
	}
	bd.touched = false;
}

/* In landscape a board laid out for portrait runs off the bottom (the letters,
 * four across, would be 150 points each): more columns of smaller cells, as
 * many as make the cells largest with every row on the screen. A cell keeps
 * what it has under its square (cell_h - cell_w). Portrait is left as asked. */
static void board_fit(void) {
	struct zmc_board *b = &bd.b;
	if (!landscape || b->count <= 0 || b->cols <= 0) {
		return;
	}
	int rows = (b->count + b->cols - 1) / b->cols;
	double room_h = zmc.height - b->top - 8;
	if (rows * (b->cell_h + b->gap) - b->gap <= room_h) {
		return;
	}
	double extra = b->cell_h - b->cell_w;
	double right = zmc.width - (b->x0 + b->cols * b->cell_w + (b->cols - 1) * b->gap);
	double room_w = zmc.width - b->x0 - (right > 0 ? right : MARGIN);
	double best = -1;
	int best_cols = b->cols;
	for (int cols = b->cols + 1; cols <= b->count; cols++) {
		int r = (b->count + cols - 1) / cols;
		double side_w = (room_w - (cols - 1) * b->gap) / cols;
		double side_h = (room_h - (r - 1) * b->gap) / r - extra;
		double side = side_w < side_h ? side_w : side_h;
		if (side > best) {
			best = side;
			best_cols = cols;
		}
	}
	if (best > 0) {
		b->cols = best_cols;
		b->cell_w = best;
		b->cell_h = best + extra;
	}
}

static void board_scrim(double alpha) {
	if (alpha <= 0.001 || !bd.black) {
		return;
	}
	if (dotmatrix() && !bd.b.picker) {
		alpha *= 0.97 / ZB_SCRIM;	/* dots are open: what is behind would read through them */
	}
	double c[4][3] = { { 0, 0, 0 }, { zmc.width, 0, 0 }, { 0, zmc.height, 0 }, { zmc.width, zmc.height, 0 } };
	zmc_gpu_quad(bd.black, 1, c, alpha);
}

static double board_run_ms(double turn_ms) {
	return zb_delay(bd.b.count - 1) + turn_ms;
}

/* One tile, `ms` after the first one's start, turning about its own middle or
 * (DotMatrix: dots have no perspective) lighting up or going out dot by dot. */
static void board_tile(int i, double ms, bool in) {
	const double pitch = bd.b.cell_h + bd.b.gap, w = bd.b.cell_w, h = bd.b.cell_h;
	double own = ms - zb_delay(i);
	double x = bd.b.x0 + (i % bd.b.cols) * (w + bd.b.gap), sy = (i / bd.b.cols) * pitch, y = bd.b.top + sy;
	int s = board_scale();
	struct ztanim A = *zt_find(in ? "swivel-in" : "swivel-out");
	double run = in ? ZB_SWIVEL_IN_MS : ZB_SWIVEL_OUT_MS;
	if (!in) {
		/* closed on its way in: not started, nothing to take out; started, from its angle */
		double came = bd.came_ms - zb_delay(i);
		if (came <= 0) {
			return;
		}
		if (came < ZB_SWIVEL_IN_MS) {
			A.from_deg = ZB_SWIVEL_IN_DEG * (1 - zb_swivel_ease(came / ZB_SWIVEL_IN_MS, 1));
		}
	}
	if (in ? own < 0 : own >= run) {
		return;	/* its turn has not come, or it has gone */
	}
	double t = fmax(0, own / run);
	if (dotmatrix()) {
		double e = zb_swivel_ease(t, in), reveal = in ? e : 1 - e;
		if (reveal <= 0.001) return;
		/* dots are open: nothing behind may read through them */
		double back[4][3] = { { x, y, 0 }, { x + w, y, 0 }, { x, y + h, 0 }, { x + w, y + h, 0 } };
		zmc_gpu_quad(bd.black, 1, back, reveal);
		struct zmg_vertex q[4] = { { (float)x, (float)y, 0 }, { (float)(x + w), (float)y, 0 },
			{ (float)x, (float)(y + h), 0 }, { (float)(x + w), (float)(y + h), 0 } };
		zmg_reveal = (float)reveal;
		zmg_surface(bd.atlas, bd.revision, x * s, sy * s, (x + w) * s, (sy + h) * s, q, 1);
		zmg_reveal = 1;
		return;
	}
	double c[4][3];
	double alpha = zt_corners(&A, t, x, y, w, h, c);
	zmc_gpu_quad_region(bd.atlas, bd.revision, x * s, sy * s, w * s, h * s, c, alpha);
}

/* The label over a picker: flat, there with the first tile and gone with it. */
static void board_label(double alpha) {
	if (bd.label && alpha > 0) {
		double y = bd.b.top;
		double c[4][3] = { { 0, y - bd.label_h, 0 }, { zmc.width, y - bd.label_h, 0 },
			{ 0, y, 0 }, { zmc.width, y, 0 } };
		zmc_gpu_quad(bd.label, 1, c, alpha);
	}
}

/* A frame of it, over whatever is in front. */
static void board_draw(void) {
	if (bd.state == BOARD_HIDDEN) {
		return;
	}
	if (board_log) {
		fprintf(board_log, "frame %.1f %d\n", board_clock(), bd.state);
		fflush(board_log);
	}
	if (bd.clock_waits) {
		bd.clock_waits = false;
		bd.start = zmc_now_ms();	/* moving the list can take a frame or more */
	}
	double ms = board_ms() + bd.clock_from;
	if (bd.state == BOARD_OUT) {
		double run = board_run_ms(ZB_SWIVEL_OUT_MS), end = bd.b.picker ? run + ZB_PAGE_IN_MS : run;
		if (bd.apply && ms >= run) {
			/* behind the black now: the page's redraw, the slow part, is not seen */
			void (*apply)(void) = bd.apply;
			bd.apply = NULL;
			apply();
			zmc.cache_stale = true;
			bd.clock_waits = true;
			bd.clock_from = run;
			board_scrim(1);
			board_more = true;
			return;
		}
		if (ms >= end) {
			void (*closed)(void) = bd.b.closed;
			board_forget();
			if (closed) {
				closed();
			}
			board_more = true;
			return;
		}
		board_scrim(bd.b.picker ? 1 - fmax(0, ms - run) / ZB_PAGE_IN_MS : ZB_SCRIM * (1 - ms / run));
		board_label(1 - ms / ZB_SWIVEL_OUT_MS);
		for (int i = 0; i < bd.b.count; i++) {
			board_tile(i, ms, false);
		}
		board_more = true;
		return;
	}
	double lead = board_lead_ms(), turn_ms = ms - lead;
	if (bd.b.picker) {
		double box_end = bd.box ? ZB_BOX_MS : 0;
		if (ms < box_end) {
			double c[4][3] = { { bd.b.box_x, bd.b.box_y, 0 }, { bd.b.box_x + bd.b.box_w, bd.b.box_y, 0 },
				{ bd.b.box_x, bd.b.box_y + bd.b.box_h, 0 }, { bd.b.box_x + bd.b.box_w, bd.b.box_y + bd.b.box_h, 0 } };
			zmc_gpu_quad(bd.box, 1, c, 1);
		} else {
			board_scrim(fmin(1, (ms - box_end) / ZB_PAGE_OUT_MS));
		}
	} else {
		board_scrim(ZB_SCRIM * fmin(1, ms / ZB_SCRIM_IN_MS));
	}
	double run = board_run_ms(ZB_SWIVEL_IN_MS);
	if (bd.state == BOARD_SHOWN) {
		turn_ms = run;
	}
	if (turn_ms >= 0) {
		board_label(1);
		for (int i = 0; i < bd.b.count; i++) {
			board_tile(i, turn_ms, true);
		}
	}
	if (bd.state == BOARD_IN) {
		if (turn_ms >= run) {
			bd.state = BOARD_SHOWN;
		}
		board_more = true;	/* (one more: at rest) */
	}
}

/* The same picture on a Cairo page, for --render: a board at rest. */
static void board_paint(cairo_t *cr) {
	if (bd.state == BOARD_HIDDEN) {
		return;
	}
	cairo_save(cr);
	zmc_theme_rgba(cr, false, bd.b.picker ? 1 : dotmatrix() ? 0.97 : ZB_SCRIM);
	dm_wrap_raw++;
	cairo_paint(cr);
	dm_wrap_raw--;
	cairo_set_source_surface(cr, bd.atlas, 0, bd.b.top * board_scale());
	dm_wrap_raw++;
	cairo_paint(cr);
	if (bd.label) {
		cairo_set_source_surface(cr, bd.label, 0, (bd.b.top - bd.label_h) * board_scale());
		cairo_paint(cr);
	}
	dm_wrap_raw--;
	cairo_restore(cr);
}

static bool board_touch_down(int32_t id, double x, double y) {
	if (bd.state == BOARD_HIDDEN) {
		return false;
	}
	if (!bd.touched) {
		bd.touched = true;
		bd.touch = id;
		bd.moved = false;
		bd.down_x = x;
		bd.down_y = y;
	}
	return true;
}

static bool board_touch_motion(int32_t id, double x, double y) {
	if (!bd.touched || bd.touch != id) {
		return false;
	}
	if (hypot(x - bd.down_x, y - bd.down_y) > 12) {
		bd.moved = true;
	}
	return true;
}

static bool board_touch_up(int32_t id) {
	if (!bd.touched || bd.touch != id) {
		return false;
	}
	bd.touched = false;
	if (bd.moved || bd.state == BOARD_HIDDEN || bd.state == BOARD_OUT) {
		return true;
	}
	double pitch = bd.b.cell_h + bd.b.gap, w = bd.b.cell_w + bd.b.gap;
	double px = bd.down_x - bd.b.x0, py = bd.down_y - bd.b.top;
	if (px < 0 || py < 0) {
		return true;
	}
	int col = (int)(px / w), row = (int)(py / pitch), i = row * bd.b.cols + col;
	if (col >= bd.b.cols || px - col * w >= bd.b.cell_w || py - row * pitch >= bd.b.cell_h ||
			i >= bd.b.count || (bd.b.live && !bd.b.live(i))) {
		return true;	/* a dim letter, or between the tiles: nothing */
	}
	if (bd.state == BOARD_IN && (bd.clock_waits ||
			board_ms() - board_lead_ms() - zb_delay(i) < ZB_TAP_READY_MS)) {
		return true;	/* not where it looks yet: a double tap must not choose */
	}
	struct zmc_hit hit = { .action = bd.b.action, .arg = i };
	zmc_activate(&hit);
	return true;
}

static void board_touch_cancel(void) {
	bd.touched = false;
}

static bool (*letter_has)(int i);

static bool letter_live(int i) {
	return i < 27 && letter_has(i);
}

static void letter_cell(cairo_t *cr, int i, double w, double h) {
	bool has = letter_live(i);
	if (has) {
		zmc_accent(cr);
	} else {
		zmc_set_rgb(cr, ZB_DIM_RGB);
	}
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	if (has) {
		cairo_set_source_rgb(cr, 1, 1, 1);
	} else {
		cairo_set_source_rgb(cr, ZB_DIM_TEXT, ZB_DIM_TEXT, ZB_DIM_TEXT);
	}
	if (i < 27) {
		char text[2] = { zb_letter(i), 0 };
		double y = h - ZB_INSET - ZB_FONT * 1.2;
		zmc_text(cr, text, FONT_SEMILIGHT, ZB_FONT, ZB_INSET, y, 0);
		return;
	}
	/* the globe */
	double r = 11, cx = ZB_INSET + r, cy = h - ZB_INSET - r;
	cairo_set_line_width(cr, 1.5);
	cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
	cairo_stroke(cr);
	cairo_save(cr);
	cairo_translate(cr, cx, cy);
	cairo_scale(cr, 0.45, 1);
	cairo_arc(cr, 0, 0, r, 0, 2 * M_PI);
	cairo_restore(cr);
	cairo_stroke(cr);
	cairo_move_to(cr, cx - r, cy);
	cairo_line_to(cr, cx + r, cy);
	cairo_stroke(cr);
}

void zmc_letter_board(bool (*has)(int i), int action) {
	letter_has = has;
	double side = (zmc.width - 2 * MARGIN - (ZB_COLS - 1) * ZB_GAP) / ZB_COLS;
	struct zmc_board b = { .count = ZB_CELLS, .cols = ZB_COLS, .x0 = MARGIN, .top = ZB_TOP,
		.cell_w = side, .cell_h = side, .gap = ZB_GAP, .draw_cell = letter_cell,
		.live = letter_live, .action = action };
	zmc_board_open(&b);
}


double zmc_button(cairo_t *cr, double x, double y, double w, const char *label, int action, int arg) {
	const double h = 40, line = 2;
	bool down = zmc.button_down && zmc.pressed.action == action && zmc.pressed.arg == arg &&
		zmc.pressed.button;
	cairo_save(cr);
	cairo_new_path(cr);
	if (dotmatrix()) {
		/* a frame of dots with its corners dropped; pressed, it lights up */
		double pitch = 5;
		int nc = (int)(w / pitch), nr = (int)(h / pitch);
		double ox = x + (w - (nc - 1) * pitch) / 2, oy = y + (h - (nr - 1) * pitch) / 2;
		uint32_t col = down ? zmc.dm_accent : zmc.dm_main;
		for (int r = 0; r < nr; r++) {
			for (int c = 0; c < nc; c++) {
				bool edge = r == 0 || r == nr - 1 || c == 0 || c == nc - 1;
				bool corner = (r == 0 || r == nr - 1) && (c == 0 || c == nc - 1);
				if (edge && !corner) {
					dm_cairo_dot(cr, ox + c * pitch, oy + r * pitch, pitch, col, down ? 1 : 0.8, down ? 0.6 : 0);
				}
			}
		}
		zmc_set_rgb(cr, down ? zmc.dm_accent : zmc.dm_main);
		zmc_text_centred(cr, label, FONT_SEMIBOLD, 14.5, x + w / 2, y + 10);
		cairo_restore(cr);
		if (zmc.n_hits < MAX_HITS) {
			zmc.hits[zmc.n_hits++] = (struct zmc_hit){ x, y, w, h, action, arg, false, true };
		}
		return y + h + 12;
	}
	zmc_fg(cr);
	if (down) {
		cairo_rectangle(cr, x, y, w, h);
		cairo_fill(cr);
		zmc_bg(cr);
	} else {
		cairo_set_line_width(cr, line);
		cairo_rectangle(cr, x + line / 2, y + line / 2, w - line, h - line);
		cairo_stroke(cr);
	}
	zmc_text_centred(cr, label, FONT_SEMIBOLD, 14.5, x + w / 2, y + 10);
	cairo_restore(cr);
	if (zmc.n_hits < MAX_HITS) {
		zmc.hits[zmc.n_hits++] = (struct zmc_hit){ x, y, w, h, action, arg, false, true };
	}
	return y + h + 12;
}

struct round_args { double cx, y; const char *glyph; };
static void round_shape(cairo_t *cr, void *data) {
	const struct round_args *a = data;
	const double d = 44;
	cairo_set_line_width(cr, 2.6);
	cairo_new_path(cr);
	cairo_arc(cr, a->cx, a->y + d / 2, d / 2 - 1.3, 0, 2 * M_PI);
	cairo_stroke(cr);
	cairo_save(cr);
	cairo_translate(cr, a->cx, a->y + d / 2);
	round_glyph(cr, a->glyph);
	cairo_restore(cr);
}

void zmc_round_button(cairo_t *cr, double cx, double y, const char *glyph, const char *label,
		int action, int arg) {
	const double d = 44;
	if (dotmatrix()) {
		/* the ring and its glyph as dots */
		struct round_args a = { cx, y, glyph };
		dm_dotify(cr, cx - d / 2 - 2, y - 2, d + 4, d + 4, 2.4, round_shape, &a);
		if (label && label[0]) {
			zmc_text_centred(cr, label, FONT_REGULAR, 11.5, cx, y + d + 3);
		}
		zmc_add_hit(cx - 34, y - 4, 68, d + (label && label[0] ? 26 : 8), action, arg);
		return;
	}
	cairo_save(cr);
	cairo_set_line_width(cr, 2.2);
	cairo_new_path(cr);	/* (text leaves a current point: the ring would be joined to it) */
	cairo_arc(cr, cx, y + d / 2, d / 2 - 1.1, 0, 2 * M_PI);
	cairo_stroke(cr);
	cairo_translate(cr, cx, y + d / 2);
	round_glyph(cr, glyph);
	cairo_restore(cr);
	if (label && label[0]) {
		zmc_text_centred(cr, label, FONT_REGULAR, 11.5, cx, y + d + 3);
	}
	zmc_add_hit(cx - 34, y - 4, 68, d + (label && label[0] ? 26 : 8), action, arg);
}

void zmc_menu(cairo_t *cr, double y, const char *const *items, int count, int action, int cancel_action) {
	double row = 50, size = 24, inset = 8;
	double h = count * row + 16;
	/* everything drawn so far goes dim, and no longer takes a tap */
	cairo_save(cr);
	zmc_theme_rgba(cr, false, 0.72);	/* toward the theme's background */
	cairo_paint(cr);
	cairo_restore(cr);
	zmc.n_hits = 0;
	if (y + h > zmc.scroll + zmc.height - 8) {
		y = zmc.scroll + zmc.height - 8 - h;	/* all of it on the screen */
		double room = zmc.height - 8 - HEADER_H;
		if (landscape && h > room) {
			/* taller than the room under the title (landscape): closer
			 * rows in a smaller face, and never over the title */
			row = fmax(28, fmin(40, (room - 16) / count));
			size = row * 0.48;
			inset = (row - size * 1.33) / 2;
			h = count * row + 16;
			y = zmc.scroll + zmc.height - 8 - h;
			if (y < zmc.scroll + HEADER_H) {
				y = zmc.scroll + HEADER_H;
			}
		}
	}
	/* the menu in the theme's contrast colours, as the phone's: white with
	 * black text in dark, black with white text in light */
	zmc_theme_rgba(cr, true, 1);
	cairo_rectangle(cr, 0, y, zmc.width, h);
	cairo_fill(cr);
	zmc_theme_rgba(cr, false, 1);
	for (int i = 0; i < count; i++) {
		zmc_text(cr, items[i], FONT_SEMILIGHT, size, MARGIN, y + 8 + i * row + inset, zmc.width - 2 * MARGIN);
		zmc_add_hit(0, y + 8 + i * row, zmc.width, row, action, i);
	}
	/* (the first hit under a point is the one taken: the items, then the rest) */
	zmc_add_hit(0, 0, zmc.width, 100000, cancel_action, 0);
}

double zmc_field(cairo_t *cr, double y, const char *caption, const char *value) {
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, caption, FONT_REGULAR, 13, MARGIN, y, 0);
	zmc_fg(cr);
	return y + 20 + zmc_text(cr, value, FONT_REGULAR, 16, MARGIN, y + 18, zmc.width - 2 * MARGIN) + 12;
}

double zmc_choice(cairo_t *cr, double y, const char *title, const char *value, int action) {
	zmc_fg(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 20, MARGIN, y, 0);
	zmc_accent(cr);
	zmc_text(cr, value, FONT_REGULAR, 15, MARGIN, y + 26, 0);
	zmc_add_hit(0, y - 4, zmc.width, 52, action, 0);
	return y + 68;
}

/* A list picker opens in place, as Windows Phone's does: the box grows from
 * the chosen value, the other options sliding out from behind it as the box
 * turns from an outline into the white edit background and the chosen one
 * takes the accent colour; it closes the same way backwards. */
#define PICKER_OPEN_MS	250
#define PICKER_CLOSE_MS	200
double zmc_picker(cairo_t *cr, double y, const char *caption, const char *const *options,
		int count, int selected, bool open, int action) {
	static int moving;		/* the picker that is open, opening or closing */
	static bool opening;
	static uint32_t since;
	const double x = MARGIN, w = zmc.width - 2 * MARGIN, row = 40;
	uint32_t now = now_ms();
	double p = 0;
	if (open) {
		if (moving != action || !opening) {
			moving = action;
			opening = true;
			since = now;
		}
		p = clamp01((double)(now - since) / PICKER_OPEN_MS);
		p = 1 - (1 - p) * (1 - p) * (1 - p);
	} else if (moving == action) {
		if (opening) {
			opening = false;
			since = now;
		}
		p = clamp01((double)(now - since) / PICKER_CLOSE_MS);
		p = (1 - p) * (1 - p) * (1 - p);
		if (p <= 0.001) {
			moving = 0;
			p = 0;
		}
	}
	if (!zmc.configured) {
		p = open ? 1 : 0;	/* drawn into a file: no motion, the end state */
	}
	/* (by the clock, not by p: the first frame is still all shut, or all open,
	 * and one that asked for no other stayed so until something else drew) */
	if (zmc.configured && moving == action && now - since < (opening ? PICKER_OPEN_MS : PICKER_CLOSE_MS)) {
		zmc.picker_until = now + 100;
	}
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
	zmc_text(cr, caption, FONT_REGULAR, 15, x, y, w);
	y += 24;
	double h = row + ((count - 1) * row + 8) * p;
	/* the box: an outline closed, the edit background open */
	cairo_set_source_rgba(cr, 1, 1, 1, p);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
	zmc_theme_rgba(cr, true, 1);	/* the outline in the ink: white on white was no box in light */
	cairo_set_line_width(cr, 2);
	cairo_rectangle(cr, x + 1, y + 1, w - 2, h - 2);
	cairo_stroke(cr);
	cairo_save(cr);
	cairo_rectangle(cr, x, y, w, h);
	cairo_clip(cr);
	for (int i = 0; i < count; i++) {
		/* each option slides from where the chosen one sits to its own place */
		double top = y + 4 * p + i * row * p;
		if (i == selected) {
			/* closed, in the ink (on the page); open, the accent */
			double r, g, b;
			uint32_t f = dotmatrix() ? 0xffffff : zmc_fg_color();
			double fr = ((f >> 16) & 0xff) / 255.0, fg = ((f >> 8) & 0xff) / 255.0, fb = (f & 0xff) / 255.0;
			zmc_accent(cr);
			cairo_pattern_get_rgba(cairo_get_source(cr), &r, &g, &b, NULL);
			cairo_set_source_rgb(cr, fr + (r - fr) * p, fg + (g - fg) * p, fb + (b - fb) * p);
		} else {
			if (p <= 0.001) {
				continue;
			}
			cairo_set_source_rgba(cr, 0, 0, 0, p);
		}
		zmc_text(cr, options[i], FONT_REGULAR, 17, x + 10, top + 9, w - 20);
		if (p >= 0.999) {
			zmc_add_hit(0, top, zmc.width, row, action, i);
		}
	}
	cairo_restore(cr);
	if (p < 0.999) {
		zmc_add_hit(0, y - 28, zmc.width, h + 32, action, -1);
	}
	return y + h + 18;
}

void zmc_watch_fd(int fd, void (*ready)(int fd, void *data), void *data) {
	for (int i = 0; i < MAX_SOURCES; i++) {
		if (sources[i].ready && sources[i].fd == fd) {
			sources[i].ready = ready;
			sources[i].data = data;
			return;
		}
	}
	for (int i = 0; i < MAX_SOURCES && ready; i++) {
		if (!sources[i].ready) {
			sources[i].fd = fd;
			sources[i].ready = ready;
			sources[i].data = data;
			return;
		}
	}
}

void zmc_every(int ms, void (*tick)(void)) {
	if (timer_fd < 0) {
		timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	}
	struct itimerspec spec = {
		.it_interval = { ms / 1000, (ms % 1000) * 1000000L },
		.it_value = { ms / 1000, (ms % 1000) * 1000000L },
	};
	timerfd_settime(timer_fd, 0, &spec, NULL);
	timer_tick = ms > 0 ? tick : NULL;
}

int zmc_render_png(const struct zmc_app *app, int page, int height, const char *path) {
	zmc.app = app;
	zmc.height = height;
	zmc.accent = zmc_config_accent();
	zmc_config_style();
	zmc_config_theme();
	/* (ZMC_RENDER_SCROLL: how a list looks scrolled, for looking at it) */
	const char *scroll = getenv("ZMC_RENDER_SCROLL");
	double next_dx;
	struct zmc_rowset rows;
	cairo_surface_t *surface = scroll ? pivot_snapshot(page, atof(scroll), zmc.scale, &rows, &next_dx) :
		page_snapshot(page, 0, zmc.scale);
	{
		cairo_t *cr = cairo_create(surface);
		board_paint(cr);
		cairo_destroy(cr);
	}
	cairo_status_t status = cairo_surface_write_to_png(surface, path);
	cairo_surface_destroy(surface);
	return status == CAIRO_STATUS_SUCCESS ? 0 : 1;
}

/* ZMC_TRACE=1: how long start-up takes, step by step, on stderr */
static void zmc_trace(const char *what) {
	static struct timespec t0;
	static int on = -1;
	if (on < 0) {
		on = getenv("ZMC_TRACE") != NULL;
		clock_gettime(CLOCK_MONOTONIC, &t0);
	}
	if (on) {
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		fprintf(stderr, "trace %6.1f ms %s\n", (t.tv_sec - t0.tv_sec) * 1e3 + (t.tv_nsec - t0.tv_nsec) / 1e6, what);
	}
}

int zmc_run(const struct zmc_app *app, int first_page) {
	zmc_trace("start");
	/* system() and pclose() have to be able to wait for their children,
	 * whatever the process that started us did with this signal */
	signal(SIGCHLD, SIG_DFL);
	zmc.app = app;
	zmc.page = first_page;
	zmc.accent = zmc_config_accent();
	zmc_config_style();
	zmc_config_theme();
	/* Pixels per point: the shell's scale, rounded up, as it asks of every
	 * surface. 4 was the S9 (1440 px) for every phone: the J5 (720 px, 1.67)
	 * drew Settings 1728 px wide, 5.8 times the pixels its panel shows */
	const char *shell_scale = getenv("ZTMETRO_SCALE");
	if (shell_scale && strtod(shell_scale, NULL) >= 1.0) {
		double s = ceil(strtod(shell_scale, NULL) - 0.01);
		zmc.scale = s > 4 ? 4 : (int)s;
	}
	zmc.display = wl_display_connect(NULL);
	if (!zmc.display) {
		fprintf(stderr, "%s: failed to connect to Wayland display\n", app->app_id);
		return 1;
	}
	struct wl_registry *registry = wl_display_get_registry(zmc.display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(zmc.display);
	zmc_trace("globals");
	if (!zmc.compositor || !zmc.shm || !zmc.wm_base) {
		fprintf(stderr, "%s: compositor missing required interfaces\n", app->app_id);
		return 1;
	}
	zmc.surface = wl_compositor_create_surface(zmc.compositor);
	zmc.xdg_surface = xdg_wm_base_get_xdg_surface(zmc.wm_base, zmc.surface);
	xdg_surface_add_listener(zmc.xdg_surface, &xdg_surface_listener, NULL);
	zmc.toplevel = xdg_surface_get_toplevel(zmc.xdg_surface);
	xdg_toplevel_add_listener(zmc.toplevel, &xdg_toplevel_listener, NULL);
	xdg_toplevel_set_title(zmc.toplevel, app->title);
	xdg_toplevel_set_app_id(zmc.toplevel, app->app_id);
	zmc_trace("toplevel");
	zmg_init(zmc.display, zmc.surface, zmc.width, zmc.height, zmc.scale);
	zmc_trace("gpu ready");
	if (!zmg_ready() && subcompositor && viewporter) {
		/* the list's own surface, over the window, taking no touches itself
		 * (they all go to the window, in its coordinates) */
		list_surface = wl_compositor_create_surface(zmc.compositor);
		list_sub = wl_subcompositor_get_subsurface(subcompositor, list_surface, zmc.surface);
		wl_subsurface_set_desync(list_sub);
		wl_subsurface_place_above(list_sub, zmc.surface);
		list_view = wp_viewporter_get_viewport(viewporter, list_surface);
		struct wl_region *none = wl_compositor_create_region(zmc.compositor);
		wl_surface_set_input_region(list_surface, none);
		wl_region_destroy(none);
	}
	wl_surface_commit(zmc.surface);
	if (getenv("ZMC_TEST_ROTATE")) {
		/* (no SA_RESTART: the signal wakes the poll below) */
		struct sigaction turn = { .sa_handler = test_rotate_signal };
		sigemptyset(&turn.sa_mask);
		sigaction(SIGUSR1, &turn, NULL);
	}

	/* the display, the app's own descriptors and its timer; asleep otherwise */
	while (zmc.running) {
		if (test_rotate_asked) {
			test_rotate_asked = 0;
			test_rotate();
		}
		/* a new size that had to wait for the page turn's thread */
		if (resize_pending && zmc.configured && zmc_apply_resize()) {
			zmc_redraw();
		}
		while (wl_display_prepare_read(zmc.display) != 0) {
			wl_display_dispatch_pending(zmc.display);
		}
		if (!zmc.running) {
			wl_display_cancel_read(zmc.display);
			break;
		}
		wl_display_flush(zmc.display);
		struct pollfd fds[MAX_SOURCES + 2];
		int map[MAX_SOURCES + 2], n = 0;
		fds[n] = (struct pollfd){ wl_display_get_fd(zmc.display), POLLIN, 0 };
		map[n++] = -1;
		if (timer_fd >= 0 && timer_tick && !bg.busy) {
			fds[n] = (struct pollfd){ timer_fd, POLLIN, 0 };
			map[n++] = -2;
		}
		for (int i = 0; i < MAX_SOURCES && !bg.busy; i++) {
			if (sources[i].ready) {
				fds[n] = (struct pollfd){ sources[i].fd, POLLIN, 0 };
				map[n++] = i;
			}
		}
		/* a finger resting on something: a hold, when it has rested long enough */
		int wait = pivot_wants_prepare() || back_wants_prepare() ? 150 : -1;
		if (gpu_retry_at) {
			int32_t left = (int32_t)(gpu_retry_at - now_ms());
			if (left < 0) left = 0;
			if (wait < 0 || left < wait) wait = left;
		}
		if (zmc.entrance && zmc.anim_active && !zmc.frame) {
			int32_t left = (int32_t)(zmc.anim_start - now_ms());
			if (left > 0 && (wait < 0 || left < wait)) {
				wait = left;
			} else if (left <= 0) {
				wait = 0;
			}
		}
		if (hold_at) {
			int32_t left = (int32_t)(hold_at - now_ms());
			if (left <= 0) {
				hold_at = 0;
				if (zmc.touching && !zmc.moved && zmc.app->hold &&
						zmc.app->hold(zmc.pressed.action, zmc.pressed.arg)) {
					held = true;
					zmc_haptic("heavy");
					zmc.press_from = zmc.press_to = 0;
					zmc_redraw();
				}
			} else if (wait < 0 || left < wait) {
				wait = left;
			}
		}
		/* idle for a moment with a pivot in front: draw both tabs ahead */
		int ready = poll(fds, n, wait);
		if (gpu_retry_at && (int32_t)(now_ms() - gpu_retry_at) >= 0) {
			wl_display_cancel_read(zmc.display);
			gpu_retry_at = 0;
			present();
			continue;
		}
		if (ready == 0 && zmc.entrance && zmc.anim_active && !zmc.frame &&
				(int32_t)(now_ms() - zmc.anim_start) >= 0) {
			wl_display_cancel_read(zmc.display);
			present();
			continue;
		}
		if (ready == 0 && hold_at) {
			wl_display_cancel_read(zmc.display);
			continue;	/* the hold's time is up: round again */
		}
		if (ready == 0 && !bg.busy && pivot_wants_prepare()) {
			wl_display_cancel_read(zmc.display);
			pivot_prepare();
			continue;
		}
		if (ready == 0 && !bg.busy && back_wants_prepare()) {
			wl_display_cancel_read(zmc.display);
			back_prepare();
			continue;
		}
		if (ready < 0 && errno != EINTR) {
			wl_display_cancel_read(zmc.display);
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(zmc.display) < 0) {
				break;
			}
		} else {
			wl_display_cancel_read(zmc.display);
			if (fds[0].revents & (POLLERR | POLLHUP)) {
				break;
			}
		}
		if (wl_display_dispatch_pending(zmc.display) < 0) {
			break;
		}
		for (int i = 1; i < n; i++) {
			if (!(fds[i].revents & (POLLIN | POLLHUP))) {
				continue;
			}
			if (map[i] == -2) {
				uint64_t ticks;
				if (read(timer_fd, &ticks, sizeof(ticks)) > 0 && timer_tick) {
					timer_tick();
				}
			} else if (sources[map[i]].ready && sources[map[i]].fd == fds[i].fd) {
				sources[map[i]].ready(fds[i].fd, sources[map[i]].data);
			}
		}
	}
	zmg_fini();
	xkb_state_unref(key_state);
	xkb_keymap_unref(key_map);
	xkb_context_unref(key_context);
	key_state = NULL; key_map = NULL; key_context = NULL;
	wl_display_disconnect(zmc.display);
	return 0;
}
