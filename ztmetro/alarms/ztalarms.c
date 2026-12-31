// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztalarms: 1:1 Windows Phone 8.1 Alarms application for ztOS.
 * Built directly on ZrnMetroCore (Wayland/EGL/GLESv2 + Cairo/Pango) with
 * locked 60 FPS GPU-accelerated Turnstile transitions, looping Time Picker
 * wheels, expandable Bottom Application Bar with accent press states, inline
 * Snooze ListPicker, drag-tracking WP 8.1 Toggle Switches, and live audio
 * preview.
 */
#define _GNU_SOURCE
#include <cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include "zrnmetrocore.h"
#include "zrnmetrogpu.h"
#include "ztalarms_store.h"

/* ---- WP 8.1 Design Tokens ---- */
#define COL_BG           0x000000u
#define COL_SURFACE      0x1F1F1Fu
#define COL_WHITE        0xFFFFFFu
#define COL_MUTED        0x8C8C8Cu
#define COL_LABEL        0x999999u
#define COL_WHEEL_BORDER 0x777777u
#define COL_INPUT_BG     0xCCCCCCu
#define COL_BLACK_TXT    0x000000u

#define MARGIN_X      18.0
#define BAR_REST_H    58.0
#define BAR_EXP_H     84.0
#define BAR_BTN_R     18.0
#define BAR_BTN_GAP   28.0
#define BAR_ANIM_MS       160.0
#define BAR_SWAP_OUT_MS   100.0
#define BAR_SWAP_GAP_MS    35.0
#define BAR_SWAP_IN_MS    330.0
#define SLIDE_IN_MS       220.0
#define SLIDE_OUT_MS      200.0
#define BAND_COUNT          5
#define BAND_STAGGER_MS    35.0
#define BAND_DUR_MS       135.0
#define BAND_TOTAL_MS     ((BAND_COUNT - 1) * BAND_STAGGER_MS + BAND_DUR_MS)
#define BAND_IN_STAGGER_MS (BAND_STAGGER_MS * 0.72)
#define BAND_IN_DUR_MS     (BAND_DUR_MS * 0.72)
#define BAND_IN_TOTAL_MS   ((BAND_COUNT - 1) * BAND_IN_STAGGER_MS + BAND_IN_DUR_MS)
#define PICKER_MS         200.0
#define WHEEL_SETTLE_MS   160.0
#define WHEEL_FADE_IN_MS  180.0
#define WHEEL_FADE_OUT_MS 280.0
#define TOGGLE_MS         115.0
#define FORM_PRESS_MS      90.0

enum trans_kind {
	TRAN_NONE = 0,
	TRAN_SLIDE_UP,
	TRAN_SLIDE_DOWN,
	TRAN_BANDS_IN,
	TRAN_BANDS_OUT,
};

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

enum page_id {
	PAGE_HOME = 0,
	PAGE_FORM = 1,
	PAGE_TIME = 2,
	PAGE_REPEATS = 3,
	PAGE_SOUND = 4,
};

enum btn_id {
	BTN_ADD = 1,
	BTN_SAVE,
	BTN_DELETE,
	BTN_DONE,
	BTN_CANCEL,
};

struct bar_btn {
	enum btn_id id;
	const char *label;
	double cx, cy;
};

struct wheel_col {
	int count;          /* 12, 60, 2 */
	bool loop;          /* true for hour/min, false for AM/PM */
	int value;          /* 0-based index (hour: 0->1..11->12; min: 0..59; ampm: 0->AM,1->PM) */
	double offset;      /* continuous scroll offset in item units */
	double vel;         /* items/sec during fling */
	bool flinging;
	bool active;        /* expanded full-height strip (neighbors visible) */
	bool center_solid;  /* true when selected center tile renders solid accent fill */
	double nbr_alpha;   /* 0..1 opacity of non-selected neighbor tiles */
	double nbr_from, nbr_to;
	uint32_t nbr_start;
	double nbr_dur;
	double settle_from, settle_to;
	bool settling;
	uint32_t settle_start;
};

struct app_state {
	struct zta_store store;
	uint32_t accent;
	int cfg_inotify_fd;
	int store_inotify_fd;

	int page;
	bool is_new;
	int edit_index;
	struct zta_alarm draft;
	uint8_t temp_days;
	bool name_focused;
	bool name_replace_on_type;

	/* Home list scrolling + toggle drag */
	double home_scroll, home_max_scroll, home_vel;
	bool home_flinging;
	int drag_toggle_idx;
	double drag_toggle_pos;    /* 0 = off, 1 = on */
	double drag_toggle_start_x;
	bool drag_toggle_moved;
	int anim_toggle_idx;
	double anim_toggle_from, anim_toggle_to;
	uint32_t anim_toggle_start;
	int press_home_idx;        /* pressed alarm row for subtle visual feedback */

	/* Form scrolling + inline Snooze ListPicker */
	double form_scroll;
	double form_scroll_from, form_scroll_to;
	uint32_t form_scroll_start;
	bool form_scrolling_anim;
	bool picker_open;
	bool picker_closing_dark;  /* WP 8.1 flash black+white while collapsing */
	double picker_t;           /* 0 collapsed, 1 expanded */
	double picker_from, picker_to;
	uint32_t picker_start;
	int form_press_idx;        /* -1 none, 0..4 form box pressed (accent + tilt) */
	double form_press_rx;      /* 0..1 horizontal tap pos inside box */
	uint32_t form_press_ms;
	int form_pending_nav;      /* -1 none, 0/1/2/4 navigate after brief press tilt */
	uint32_t form_pending_ms;

	/* Time picker */
	struct wheel_col wheel[3];
	int wheel_active;          /* -1 none, 0 hour, 1 min, 2 ampm */
	double wheel_down_y, wheel_last_y, wheel_down_off;
	uint32_t wheel_last_ms;
	bool wheel_moved;

	/* Sound picker + preview */
	double sound_scroll, sound_max_scroll, sound_vel;
	bool sound_flinging;
	int preview_idx;           /* -1 none, 0..ZTA_N_SOUNDS-1 */
	pid_t preview_pid;

	/* Bottom App Bar */
	bool bar_open;
	double bar_t;              /* 0 resting, 1 expanded */
	double bar_from, bar_to;
	uint32_t bar_start;
	int bar_pressed;           /* enum btn_id or 0 */
	bool bar_dots_pressed;
	int bar_shown_page;        /* page whose icons are currently shown in bar */
	bool bar_shown_is_new;     /* is_new state for bar_shown_page */
	int bar_target_page;
	bool bar_target_is_new;
	int bar_swap_phase;        /* 0 idle, 1 out, 2 gap, 3 in */
	bool bar_first_frame;      /* latch bar_swap_start on first rendered frame */
	double bar_swap_y;         /* 0 resting, 1 slid fully down off-screen */
	uint32_t bar_swap_start;
	double bar_slide_y;        /* 0 visible, 1 whole bar slid down (Sound page) */
	double bar_slide_from, bar_slide_to;
	uint32_t bar_slide_start;

	/* Cached GPU sprites for zero-upload 60 FPS App Bar bounce/swaps */
	cairo_surface_t *bar_btn_surf;
	unsigned bar_btn_rev;
	int bar_btn_page, bar_btn_pressed, bar_btn_scale;
	bool bar_btn_new;
	uint32_t bar_btn_accent;
	cairo_surface_t *bar_dots_surf;
	unsigned bar_dots_rev;
	bool bar_dots_cached_pressed;
	uint32_t bar_dots_accent;
	int bar_dots_scale;

	/* Page transitions (exact WP 8.1 Slide + 5-band X-axis Flip) */
	bool turn_active;
	bool turn_first_frame;
	int turn_kind;             /* enum trans_kind */
	int turn_from_page, turn_to_page;
	double turn_dur;
	uint32_t turn_start;
	bool was_active;
	bool frame_hook_active;
	cairo_surface_t *turn_from_surf, *turn_to_surf;
	unsigned turn_from_rev, turn_to_rev;
	cairo_surface_t *turn_bar_surf;
	unsigned turn_bar_rev;

	/* Retained screen surface for 60 FPS overlay drawing */
	cairo_surface_t *layer_surf;
	unsigned layer_rev;
	int layer_w, layer_h, layer_scale;
	int layer_page;
	bool layer_is_new;
	bool layer_dirty;

	/* Active touch tracking */
	int touch_kind;
	int touch_id;
	double down_x, down_y, last_y;
	uint32_t last_t;
	bool moved;
	int hit_arg;
	uint32_t last_frame_ms;

	/* Cursor blink when editing Name */
	bool caret_on;
	uint32_t caret_ms;

	/* Perf logging */
	bool perf;
	int perf_frames;
	uint32_t perf_t0;
};

static struct app_state g;

enum touch_kind {
	TK_NONE = 0,
	TK_BAR_BTN,
	TK_BAR_DOTS,
	TK_HOME_ROW,
	TK_HOME_TOGGLE,
	TK_HOME_SCROLL,
	TK_FORM_ITEM,
	TK_PICKER_ITEM,
	TK_WHEEL,
	TK_REPEAT_ROW,
	TK_SOUND_PLAY,
	TK_SOUND_ROW,
};

/* ---- helpers ---- */
static void rgb_of(uint32_t col, double *r, double *g_, double *b) {
	*r = ((col >> 16) & 0xFF) / 255.0;
	*g_ = ((col >> 8) & 0xFF) / 255.0;
	*b = (col & 0xFF) / 255.0;
}

static void set_hex(cairo_t *cr, uint32_t col) {
	double r, g_, b;
	rgb_of(col, &r, &g_, &b);
	cairo_set_source_rgb(cr, r, g_, b);
}

static double ease_out_cubic(double t) {
	if (t <= 0.0) return 0.0;
	if (t >= 1.0) return 1.0;
	double u = 1.0 - t;
	return 1.0 - u * u * u;
}

static double ease_out_quad(double t) {
	if (t <= 0.0) return 0.0;
	if (t >= 1.0) return 1.0;
	double u = 1.0 - t;
	return 1.0 - u * u;
}

static double ease_in_quad(double t) {
	if (t <= 0.0) return 0.0;
	if (t >= 1.0) return 1.0;
	return t * t;
}

static double ease_in_cubic(double t) {
	if (t <= 0.0) return 0.0;
	if (t >= 1.0) return 1.0;
	return t * t * t;
}

/* Measured WP 8.1 App Bar button bounce spring (22-31-23.mp4 f=590..618, 22-26-23.mp4 f=62..85):
 * rises fast, overshoots ~18% (-10 px) above resting at t~0.26, settles back down smoothly. */
static double ease_bar_spring(double t) {
	if (t <= 0.0) return 0.0;
	if (t >= 1.0) return 1.0;
	double raw = 1.0 - exp(-6.0 * t) * cos(10.0 * t);
	double end = 1.0 - exp(-6.0) * cos(10.0);
	return raw / end;
}

static double clampd(double v, double lo, double hi) {
	return v < lo ? lo : v > hi ? hi : v;
}

static double mod_wrap(double v, int count) {
	double m = fmod(v, (double)count);
	if (m < 0) m += (double)count;
	return m;
}

static double bar_height_for_page(int page) {
	if (page == PAGE_SOUND) return 0.0;
	return BAR_REST_H + (BAR_EXP_H - BAR_REST_H) * g.bar_t;
}

static int page_bar_buttons_for(int page, bool is_new, struct bar_btn out[2], double w, double h) {
	if (page == PAGE_SOUND) return 0;
	double bh = BAR_REST_H + (BAR_EXP_H - BAR_REST_H) * g.bar_t;
	double bar_y = h - bh;
	double cy = bar_y + BAR_REST_H * 0.5;
	if (page == PAGE_HOME) {
		out[0] = (struct bar_btn){ BTN_ADD, "add", w * 0.5, cy };
		return 1;
	}
	if (page == PAGE_FORM) {
		if (is_new) {
			out[0] = (struct bar_btn){ BTN_SAVE, "save", w * 0.5, cy };
			return 1;
		}
		double dx = BAR_BTN_R + BAR_BTN_GAP * 0.5;
		out[0] = (struct bar_btn){ BTN_SAVE, "save", w * 0.5 - dx, cy };
		out[1] = (struct bar_btn){ BTN_DELETE, "delete", w * 0.5 + dx, cy };
		return 2;
	}
	if (page == PAGE_TIME || page == PAGE_REPEATS) {
		double dx = BAR_BTN_R + BAR_BTN_GAP * 0.5;
		out[0] = (struct bar_btn){ BTN_DONE, "done", w * 0.5 - dx, cy };
		out[1] = (struct bar_btn){ BTN_CANCEL, "cancel", w * 0.5 + dx, cy };
		return 2;
	}
	return 0;
}

static int page_bar_buttons(int page, struct bar_btn out[2], double w, double h) {
	return page_bar_buttons_for(page, g.is_new, out, w, h);
}

/* ---- Pango text helpers ---- */
static void draw_str(cairo_t *cr, const char *text, const char *font, double size,
		double x, double y, double max_w, uint32_t col, bool ellipsize) {
	if (!text || !text[0]) return;
	PangoLayout *layout = pango_cairo_create_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(font);
	pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
	pango_layout_set_font_description(layout, desc);
	pango_layout_set_text(layout, text, -1);
	if (max_w > 0) {
		pango_layout_set_width(layout, (int)(max_w * PANGO_SCALE));
		if (ellipsize) pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
		pango_layout_set_single_paragraph_mode(layout, TRUE);
	}
	set_hex(cr, col);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, layout);
	pango_font_description_free(desc);
	g_object_unref(layout);
}

static void measure_str(cairo_t *cr, const char *text, const char *font, double size,
		double *out_w, double *out_h) {
	PangoLayout *layout = pango_cairo_create_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(font);
	pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
	pango_layout_set_font_description(layout, desc);
	pango_layout_set_text(layout, text ? text : "", -1);
	int pw = 0, ph = 0;
	pango_layout_get_pixel_size(layout, &pw, &ph);
	if (out_w) *out_w = (double)pw;
	if (out_h) *out_h = (double)ph;
	pango_font_description_free(desc);
	g_object_unref(layout);
}

/* ---- Preview audio ---- */
static void stop_preview(void) {
	if (g.preview_pid > 0) {
		kill(g.preview_pid, SIGTERM);
		waitpid(g.preview_pid, NULL, WNOHANG);
		g.preview_pid = -1;
	}
	g.preview_idx = -1;
}

static void toggle_preview(int idx) {
	if (idx < 0 || idx >= ZTA_N_SOUNDS) {
		stop_preview();
		return;
	}
	if (g.preview_idx == idx && g.preview_pid > 0) {
		stop_preview();
		return;
	}
	stop_preview();
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", ZTA_SOUNDS_DIR, ZTA_SOUNDS[idx].file);
	if (access(path, R_OK) != 0) return;
	pid_t pid = fork();
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) { dup2(devnull, 1); dup2(devnull, 2); close(devnull); }
		while (1) {
			pid_t play = fork();
			if (play == 0) {
				prctl(PR_SET_PDEATHSIG, SIGTERM);
				execlp("pw-play", "pw-play", "--media-role=Alarm", "--volume=0.85", path, (char *)NULL);
				execlp("paplay", "paplay", path, (char *)NULL);
				_exit(127);
			}
			if (play > 0) {
				int st = 0;
				waitpid(play, &st, 0);
				if (WIFEXITED(st) && WEXITSTATUS(st) == 127) _exit(1);
			}
			usleep(250000);
		}
	}
	if (pid > 0) {
		g.preview_pid = pid;
		g.preview_idx = idx;
	}
}

/* ---- Config & store live reload ---- */
static void reload_accent(void) {
	uint32_t a = zmc_config_accent();
	if (a != 0) {
		g.accent = a;
		zmc.accent = a;
		g.layer_dirty = true;
	}
}

static void on_cfg_inotify(int fd, void *data) {
	(void)data;
	char buf[1024];
	while (read(fd, buf, sizeof(buf)) > 0) {}
	reload_accent();
	zmc_present();
}

static void on_store_inotify(int fd, void *data) {
	(void)data;
	char buf[1024];
	while (read(fd, buf, sizeof(buf)) > 0) {}
	zta_store_load(&g.store);
	g.layer_dirty = true;
	zmc_present();
}

/* ---- Vector glyphs ---- */
static void draw_glyph_plus(cairo_t *cr, double cx, double cy) {
	cairo_set_line_width(cr, 2.4);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
	cairo_move_to(cr, cx - 8.5, cy);
	cairo_line_to(cr, cx + 8.5, cy);
	cairo_move_to(cr, cx, cy - 8.5);
	cairo_line_to(cr, cx, cy + 8.5);
	cairo_stroke(cr);
}

static void draw_glyph_save(cairo_t *cr, double cx, double cy, uint32_t bg_col) {
	/* WP 8.1 solid floppy disk inside circle */
	double s = 15.0, x0 = cx - s * 0.5, y0 = cy - s * 0.5;
	set_hex(cr, COL_WHITE);
	cairo_move_to(cr, x0, y0);
	cairo_line_to(cr, x0 + s - 3.0, y0);
	cairo_line_to(cr, x0 + s, y0 + 3.0);
	cairo_line_to(cr, x0 + s, y0 + s);
	cairo_line_to(cr, x0, y0 + s);
	cairo_close_path(cr);
	cairo_fill(cr);
	/* shutter cutout */
	set_hex(cr, bg_col);
	cairo_rectangle(cr, x0 + 3.0, y0, s - 7.5, 5.5);
	cairo_fill(cr);
	set_hex(cr, COL_WHITE);
	cairo_rectangle(cr, x0 + s - 7.5, y0 + 1.0, 1.8, 3.5);
	cairo_fill(cr);
	/* label cutout */
	set_hex(cr, bg_col);
	cairo_rectangle(cr, x0 + 2.8, y0 + s - 6.0, s - 5.6, 5.5);
	cairo_fill(cr);
}

static void draw_glyph_delete(cairo_t *cr, double cx, double cy) {
	/* WP 8.1 crisp trash can */
	set_hex(cr, COL_WHITE);
	cairo_set_line_width(cr, 1.7);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
	/* lid + handle */
	cairo_rectangle(cr, cx - 7.5, cy - 6.2, 15.0, 2.0);
	cairo_fill(cr);
	cairo_rectangle(cr, cx - 2.6, cy - 8.5, 5.2, 2.3);
	cairo_fill(cr);
	/* body */
	cairo_move_to(cr, cx - 6.0, cy - 3.0);
	cairo_line_to(cr, cx - 5.0, cy + 8.0);
	cairo_line_to(cr, cx + 5.0, cy + 8.0);
	cairo_line_to(cr, cx + 6.0, cy - 3.0);
	cairo_close_path(cr);
	cairo_stroke(cr);
	/* vertical ribs */
	cairo_set_line_width(cr, 1.3);
	cairo_move_to(cr, cx - 2.1, cy - 1.0);
	cairo_line_to(cr, cx - 1.8, cy + 5.8);
	cairo_move_to(cr, cx + 2.1, cy - 1.0);
	cairo_line_to(cr, cx + 1.8, cy + 5.8);
	cairo_stroke(cr);
}

static void draw_glyph_check(cairo_t *cr, double cx, double cy, double scale, double lw) {
	cairo_set_line_width(cr, lw);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
	cairo_move_to(cr, cx - 7.2 * scale, cy + 0.4 * scale);
	cairo_line_to(cr, cx - 2.2 * scale, cy + 5.6 * scale);
	cairo_line_to(cr, cx + 7.6 * scale, cy - 5.4 * scale);
	cairo_stroke(cr);
}

static void draw_glyph_cancel(cairo_t *cr, double cx, double cy) {
	cairo_set_line_width(cr, 2.3);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_SQUARE);
	cairo_move_to(cr, cx - 6.5, cy - 6.5);
	cairo_line_to(cr, cx + 6.5, cy + 6.5);
	cairo_move_to(cr, cx + 6.5, cy - 6.5);
	cairo_line_to(cr, cx - 6.5, cy + 6.5);
	cairo_stroke(cr);
}

static void draw_glyph_vibrate(cairo_t *cr, double cx, double cy) {
	cairo_set_line_width(cr, 1.8);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	for (int k = -1; k <= 1; k++) {
		double x = cx + k * 5.2;
		cairo_move_to(cr, x - 0.8, cy - 7.5);
		cairo_curve_to(cr, x + 2.2, cy - 3.5, x - 2.6, cy + 1.5, x + 0.6, cy + 7.5);
		cairo_stroke(cr);
	}
}

static void draw_glyph_play(cairo_t *cr, double cx, double cy) {
	cairo_move_to(cr, cx - 4.0, cy - 6.5);
	cairo_line_to(cr, cx + 6.5, cy);
	cairo_line_to(cr, cx - 4.0, cy + 6.5);
	cairo_close_path(cr);
	cairo_fill(cr);
}

static void draw_glyph_stop(cairo_t *cr, double cx, double cy) {
	cairo_rectangle(cr, cx - 4.5, cy - 4.5, 9.0, 9.0);
	cairo_fill(cr);
}

static void draw_bar_button_glyph(cairo_t *cr, const struct bar_btn *btn,
		double cx, double cy, bool pressed) {
	uint32_t bg = pressed ? g.accent : COL_SURFACE;
	if (pressed) {
		/* Solid accent fill, NO white outline */
		set_hex(cr, g.accent);
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, BAR_BTN_R + 1.0, 0, 2 * M_PI);
		cairo_fill(cr);
	} else {
		set_hex(cr, COL_WHITE);
		cairo_set_line_width(cr, 2.0);
		cairo_new_path(cr);
		cairo_arc(cr, cx, cy, BAR_BTN_R, 0, 2 * M_PI);
		cairo_stroke(cr);
	}
	set_hex(cr, COL_WHITE);
	switch (btn->id) {
	case BTN_ADD:    draw_glyph_plus(cr, cx, cy); break;
	case BTN_SAVE:   draw_glyph_save(cr, cx, cy, bg); break;
	case BTN_DELETE: draw_glyph_delete(cr, cx, cy); break;
	case BTN_DONE:   draw_glyph_check(cr, cx, cy, 1.0, 2.4); break;
	case BTN_CANCEL: draw_glyph_cancel(cr, cx, cy); break;
	}
}

/* ---- Shared WP 8.1 Bottom Application Bar ---- */
static void draw_appbar(cairo_t *cr, int page, double w, double h) {
	if (g.bar_slide_y >= 0.999) return;
	int draw_pg = (g.bar_swap_phase != 0 || g.bar_slide_start != 0) ? g.bar_shown_page : page;
	bool draw_new = (g.bar_swap_phase != 0 || g.bar_slide_start != 0) ? g.bar_shown_is_new : g.is_new;
	if (draw_pg == PAGE_SOUND && page == PAGE_SOUND) return;
	if (draw_pg == PAGE_SOUND) draw_pg = g.bar_target_page;

	struct bar_btn btns[2];
	int n = page_bar_buttons_for(draw_pg, draw_new, btns, w, h);
	double bh = BAR_REST_H + (BAR_EXP_H - BAR_REST_H) * g.bar_t;
	double bar_y = h - bh + g.bar_slide_y * bh;

	/* Solid #1F1F1F surface, sharp 90 deg corners */
	set_hex(cr, COL_SURFACE);
	cairo_rectangle(cr, 0, bar_y, w, bh + 2);
	cairo_fill(cr);

	/* Clip bottom edge cleanly while allowing subtle top overshoot clearance on bounce-in */
	cairo_save(cr);
	double clip_pad = (g.bar_swap_phase == 3 && g.bar_swap_y < 0.0) ? 14.0 : 0.0;
	cairo_rectangle(cr, 0, bar_y - clip_pad, w, bh + clip_pad);
	cairo_clip(cr);

	double btn_dy = (g.bar_swap_phase == 2) ? (bh + 8.0) : (g.bar_swap_y * (BAR_REST_H * 0.95));
	if (g.bar_swap_phase != 2) {
		for (int i = 0; i < n; i++) {
			double cx = btns[i].cx;
			double cy = btns[i].cy + g.bar_slide_y * bh + btn_dy;
			bool pressed = (g.bar_pressed == (int)btns[i].id && g.bar_swap_phase == 0);
			draw_bar_button_glyph(cr, &btns[i], cx, cy, pressed);
			if (g.bar_t > 0.05 && g.bar_swap_phase == 0) {
				double r, g_, b;
				rgb_of(COL_WHITE, &r, &g_, &b);
				PangoLayout *layout = pango_cairo_create_layout(cr);
				PangoFontDescription *desc = pango_font_description_from_string(FONT_REGULAR);
				pango_font_description_set_absolute_size(desc, 11.5 * PANGO_SCALE);
				pango_layout_set_font_description(layout, desc);
				pango_layout_set_text(layout, btns[i].label, -1);
				int tw = 0, th = 0;
				pango_layout_get_pixel_size(layout, &tw, &th);
				cairo_set_source_rgba(cr, r, g_, b, clampd((g.bar_t - 0.15) / 0.85, 0.0, 1.0));
				cairo_move_to(cr, cx - tw * 0.5, cy + BAR_BTN_R + 7.0);
				pango_cairo_show_layout(cr, layout);
				pango_font_description_free(desc);
				g_object_unref(layout);
			}
		}
	}
	cairo_restore(cr);

	/* ••• pinned to top-right corner */
	double dx0 = w - 34.0, dy = bar_y + 13.0;
	set_hex(cr, g.bar_dots_pressed ? g.accent : COL_WHITE);
	for (int k = 0; k < 3; k++) {
		cairo_new_path(cr);
		cairo_arc(cr, dx0 + k * 7.5, dy, 2.0, 0, 2 * M_PI);
		cairo_fill(cr);
	}
}

/* ---- WP 8.1 Toggle Switch ---- */
#define TOGGLE_W 66.0
#define TOGGLE_H 24.0
#define TOGGLE_THUMB_W 13.0
#define TOGGLE_THUMB_H 30.0

static void draw_wp81_toggle(cairo_t *cr, double x, double y, double pos) {
	pos = clampd(pos, 0.0, 1.0);
	/* Black interior behind track */
	set_hex(cr, COL_BG);
	cairo_rectangle(cr, x, y, TOGGLE_W, TOGGLE_H);
	cairo_fill(cr);

	/* Track white border (2px) */
	set_hex(cr, COL_WHITE);
	cairo_set_line_width(cr, 2.0);
	cairo_rectangle(cr, x + 1.0, y + 1.0, TOGGLE_W - 2.0, TOGGLE_H - 2.0);
	cairo_stroke(cr);

	/* Accent fill inside thin black inner gap (width proportional to pos) */
	double gap = 4.0;
	double inner_max_w = TOGGLE_W - TOGGLE_THUMB_W - gap;
	double fill_w = inner_max_w * pos;
	if (fill_w > 0.5) {
		set_hex(cr, g.accent);
		cairo_rectangle(cr, x + gap, y + gap, fill_w, TOGGLE_H - 2.0 * gap);
		cairo_fill(cr);
	}

	/* Sharp white rectangular thumb flush left (0) to right (1) */
	double thumb_x = x + (TOGGLE_W - TOGGLE_THUMB_W) * pos;
	double thumb_y = y - (TOGGLE_THUMB_H - TOGGLE_H) * 0.5;
	set_hex(cr, COL_WHITE);
	cairo_rectangle(cr, thumb_x, thumb_y, TOGGLE_THUMB_W, TOGGLE_THUMB_H);
	cairo_fill(cr);
}

/* ---- Screen A: Alarms Home (`all`) ---- */
#define HOME_TOP_Y 124.0
#define HOME_ROW_H 92.0

static void draw_home(cairo_t *cr, double w, double h) {
	set_hex(cr, COL_BG);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);

	double bh = bar_height_for_page(PAGE_HOME);
	double list_h = h - bh - HOME_TOP_Y;

	if (g.store.count == 0) {
		g.home_max_scroll = 0;
		draw_str(cr, "No saved alarms", FONT_LIGHT, 24, MARGIN_X, HOME_TOP_Y + 4.0, w - 2 * MARGIN_X, COL_MUTED, false);
	} else {
		double content_h = g.store.count * HOME_ROW_H + 16.0;
		g.home_max_scroll = content_h > list_h ? content_h - list_h : 0.0;
		g.home_scroll = clampd(g.home_scroll, 0.0, g.home_max_scroll);

		cairo_save(cr);
		cairo_rectangle(cr, 0, HOME_TOP_Y, w, list_h);
		cairo_clip(cr);

		for (int i = 0; i < g.store.count; i++) {
			const struct zta_alarm *a = &g.store.items[i];
			double ry = HOME_TOP_Y + i * HOME_ROW_H - g.home_scroll;
			if (ry + HOME_ROW_H < HOME_TOP_Y || ry > h - bh) continue;

			char tstr[32], sline[96], rline[96];
			zta_format_time(a->hour, a->minute, tstr, sizeof(tstr));
			snprintf(sline, sizeof(sline), "%s:  %s", a->enabled ? "On" : "Off", a->name);
			zta_format_repeats(a->days, rline, sizeof(rline));

			double text_max = w - MARGIN_X * 2 - TOGGLE_W - 18.0;
			draw_str(cr, tstr, FONT_LIGHT, 29, MARGIN_X, ry + 4.0, text_max, COL_WHITE, false);
			draw_str(cr, sline, FONT_REGULAR, 14.5, MARGIN_X, ry + 40.0, text_max, COL_WHITE, true);
			draw_str(cr, rline, FONT_REGULAR, 14.5, MARGIN_X, ry + 59.0, text_max, COL_MUTED, true);

			double tpos = a->enabled ? 1.0 : 0.0;
			if (g.drag_toggle_idx == i) {
				tpos = g.drag_toggle_pos;
			} else if (g.anim_toggle_idx == i) {
				double u = ease_out_cubic((double)(zmc_now_ms() - g.anim_toggle_start) / TOGGLE_MS);
				tpos = g.anim_toggle_from + (g.anim_toggle_to - g.anim_toggle_from) * u;
			}
			double tx = w - MARGIN_X - TOGGLE_W;
			double ty = ry + (HOME_ROW_H - TOGGLE_H) * 0.5 - 6.0;
			draw_wp81_toggle(cr, tx, ty, tpos);
		}
		cairo_restore(cr);
	}

	/* Fixed header on top of list */
	set_hex(cr, COL_BG);
	cairo_rectangle(cr, 0, 0, w, HOME_TOP_Y - 2.0);
	cairo_fill(cr);
	draw_str(cr, "ALARMS", FONT_SEMIBOLD, 14, MARGIN_X, 12.0, 0, COL_WHITE, false);
	draw_str(cr, "all", FONT_LIGHT, 56, MARGIN_X - 2.0, 26.0, 0, COL_WHITE, false);
}

/* ---- Screen B: New / Edit Alarm + Screen F: Inline ListPicker ---- */
#define FORM_HEADER_H 118.0
#define FORM_LABEL_H  24.0
#define FORM_BOX_H    42.0
#define FORM_GAP      16.0
#define FORM_EXTRA_GAP 24.0
#define PICKER_ROW_H  46.0

struct form_layout {
	double time_y, repeats_y, sound_y, name_y, snooze_y;
	double picker_box_h;
};

static struct form_layout compute_form_layout(void) {
	struct form_layout fl;
	double y = FORM_HEADER_H + 6.0;
	fl.time_y = y;    y += FORM_LABEL_H + FORM_BOX_H + FORM_GAP;
	fl.repeats_y = y; y += FORM_LABEL_H + FORM_BOX_H + FORM_GAP + FORM_EXTRA_GAP;
	fl.sound_y = y;   y += FORM_LABEL_H + FORM_BOX_H + FORM_GAP;
	fl.name_y = y;    y += FORM_LABEL_H + FORM_BOX_H + FORM_GAP;
	fl.snooze_y = y;
	double exp_h = ZTA_N_SNOOZE * PICKER_ROW_H;
	fl.picker_box_h = FORM_BOX_H + (exp_h - FORM_BOX_H) * g.picker_t;
	return fl;
}

static void draw_picker_box(cairo_t *cr, double x, double y, double w, double h,
		const char *label, const char *value, int form_idx) {
	draw_str(cr, label, FONT_REGULAR, 14, x, y, w, COL_LABEL, false);
	double by = y + FORM_LABEL_H;
	bool pressed = (g.form_press_idx == form_idx);
	cairo_save(cr);
	if (pressed) {
		/* Exact WP 8.1 TiltEffect measured from tilt_box.png:
		 * tapping left drops left edge down ~4px & lifts right edge ~-4px
		 * with subtle depth scale toward pressed side (~0.985). */
		double rx = clampd(g.form_press_rx, 0.0, 1.0);
		double bias = (0.5 - rx) * 2.0; /* +1 left tap, 0 center, -1 right tap */
		double tilt_prog = ease_out_cubic(clampd((double)(zmc_now_ms() - g.form_press_ms) / 70.0, 0.0, 1.0));
		double ang = -bias * 0.021 * tilt_prog; /* ~1.2 deg matches 9px across 437px */
		double cx = x + w * 0.5, cy = by + h * 0.5;
		double sc = 1.0 - 0.015 * tilt_prog * (1.0 - fabs(bias) * 0.5);
		double sy = 1.0 - 0.02 * tilt_prog;
		cairo_translate(cr, cx, cy);
		cairo_rotate(cr, ang);
		cairo_scale(cr, sc, sy);
		cairo_translate(cr, -cx, -cy);
	}
	set_hex(cr, pressed ? g.accent : COL_BG);
	cairo_rectangle(cr, x, by, w, h);
	cairo_fill(cr);
	set_hex(cr, COL_WHITE);
	cairo_set_line_width(cr, 2.5);
	cairo_rectangle(cr, x + 1.25, by + 1.25, w - 2.5, h - 2.5);
	cairo_stroke(cr);
	draw_str(cr, value, FONT_REGULAR, 19, x + 10.0, by + (h - 24.0) * 0.5, w - 20.0, COL_WHITE, true);
	cairo_restore(cr);
}

static void draw_form(cairo_t *cr, double w, double h) {
	set_hex(cr, COL_BG);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);

	double bh = bar_height_for_page(PAGE_FORM);
	double bw = w - 2 * MARGIN_X;
	struct form_layout fl = compute_form_layout();

	cairo_save(cr);
	cairo_rectangle(cr, 0, FORM_HEADER_H - 12.0, w, h - bh - (FORM_HEADER_H - 12.0));
	cairo_clip(cr);
	cairo_translate(cr, 0, -g.form_scroll);

	char tstr[32], rstr[96];
	zta_format_time(g.draft.hour, g.draft.minute, tstr, sizeof(tstr));
	zta_format_repeats(g.draft.days, rstr, sizeof(rstr));

	draw_picker_box(cr, MARGIN_X, fl.time_y, bw, FORM_BOX_H, "Time", tstr, 0);
	draw_picker_box(cr, MARGIN_X, fl.repeats_y, bw, FORM_BOX_H, "Repeats", rstr, 1);
	draw_picker_box(cr, MARGIN_X, fl.sound_y, bw, FORM_BOX_H, "Sound", zta_sound_label(g.draft.sound), 2);

	/* Name field: solid #CCCCCC fill, NO border, #000000 text */
	draw_str(cr, "Name", FONT_REGULAR, 14, MARGIN_X, fl.name_y, bw, COL_LABEL, false);
	double nby = fl.name_y + FORM_LABEL_H;
	set_hex(cr, g.name_focused ? COL_WHITE : COL_INPUT_BG);
	cairo_rectangle(cr, MARGIN_X, nby, bw, FORM_BOX_H);
	cairo_fill(cr);
	if (g.name_focused) {
		set_hex(cr, g.accent);
		cairo_set_line_width(cr, 2.5);
		cairo_rectangle(cr, MARGIN_X + 1.25, nby + 1.25, bw - 2.5, FORM_BOX_H - 2.5);
		cairo_stroke(cr);
	}
	draw_str(cr, g.draft.name, FONT_REGULAR, 19, MARGIN_X + 10.0, nby + 9.0, bw - 20.0, COL_BLACK_TXT, true);
	if (g.name_focused && g.caret_on) {
		double tw = 0, th = 0;
		measure_str(cr, g.draft.name, FONT_REGULAR, 19, &tw, &th);
		double cx = MARGIN_X + 10.0 + clampd(tw, 0, bw - 24.0) + 1.0;
		set_hex(cr, COL_BLACK_TXT);
		cairo_rectangle(cr, cx, nby + 9.0, 2.0, 24.0);
		cairo_fill(cr);
	}

	/* Snooze time field / inline white + accent ListPicker (matches 00:16.200 & 00:17.800) */
	if (g.picker_t <= 0.001) {
		draw_picker_box(cr, MARGIN_X, fl.snooze_y, bw, FORM_BOX_H, "Snooze time",
			zta_snooze_label(g.draft.snooze_min), 4);
	} else {
		draw_str(cr, "Snooze time", FONT_REGULAR, 14, MARGIN_X, fl.snooze_y, bw, COL_LABEL, false);
		double sby = fl.snooze_y + FORM_LABEL_H;
		double exp_h = ZTA_N_SNOOZE * PICKER_ROW_H;
		int sel = zta_snooze_index(g.draft.snooze_min);
		double sel_off = sel * PICKER_ROW_H;
		double max_off = exp_h - fl.picker_box_h;
		/* Anchor viewport smoothly around selected option during expand/collapse */
		double frac = (ZTA_N_SNOOZE > 1) ? ((double)sel / (double)(ZTA_N_SNOOZE - 1)) : 0.0;
		double view_off = clampd(max_off * frac, 0.0, max_off > 0 ? max_off : 0.0);
		(void)sel_off;

		bool dark_flash = g.picker_closing_dark;
		set_hex(cr, dark_flash ? COL_BG : COL_WHITE);
		cairo_rectangle(cr, MARGIN_X, sby, bw, fl.picker_box_h);
		cairo_fill(cr);
		cairo_save(cr);
		cairo_rectangle(cr, MARGIN_X, sby, bw, fl.picker_box_h);
		cairo_clip(cr);
		for (int i = 0; i < ZTA_N_SNOOZE; i++) {
			double iy = sby + i * PICKER_ROW_H - view_off;
			uint32_t col = dark_flash ? COL_WHITE : ((i == sel) ? g.accent : COL_BLACK_TXT);
			draw_str(cr, ZTA_SNOOZE_LABELS[i], FONT_REGULAR, 19,
				MARGIN_X + 12.0, iy + 11.0, bw - 24.0, col, false);
		}
		cairo_restore(cr);
		set_hex(cr, dark_flash ? COL_WHITE : g.accent);
		cairo_set_line_width(cr, 2.5);
		cairo_rectangle(cr, MARGIN_X + 1.25, sby + 1.25, bw - 2.5, fl.picker_box_h - 2.5);
		cairo_stroke(cr);
	}

	cairo_restore(cr);

	/* Fixed header */
	set_hex(cr, COL_BG);
	cairo_rectangle(cr, 0, 0, w, FORM_HEADER_H - 12.0);
	cairo_fill(cr);
	draw_str(cr, "ALARMS", FONT_SEMIBOLD, 14, MARGIN_X, 12.0, 0, COL_WHITE, false);
	draw_str(cr, g.is_new ? "new" : "edit", FONT_LIGHT, 56, MARGIN_X - 2.0, 26.0, 0, COL_WHITE, false);
}

/* ---- Screen C: Time Picker (`TIME`) ---- */
#define WHEEL_GAP 12.0
#define WHEEL_TOP_Y 48.0

static void wheel_geom(double w, double h, double *out_tile, double *out_cy, double *out_x0) {
	double tile = floor((w - 2.0 * MARGIN_X - 2.0 * WHEEL_GAP) / 3.0);
	double bh = BAR_REST_H;
	double cy = WHEEL_TOP_Y + (h - bh - WHEEL_TOP_Y) * 0.48;
	*out_tile = tile;
	*out_cy = cy;
	*out_x0 = MARGIN_X;
}

static void wheel_item_text(int col, int idx, char *out, size_t size) {
	if (col == 0) {
		int h12 = ((idx % 12) + 12) % 12 + 1; /* 1..12 */
		snprintf(out, size, "%d", h12);
	} else if (col == 1) {
		int m = ((idx % 60) + 60) % 60;
		snprintf(out, size, "%02d", m);
	} else {
		snprintf(out, size, "%s", idx == 0 ? "AM" : "PM");
	}
}

static void draw_str_alpha(cairo_t *cr, const char *text, const char *font, double size,
		double x, double y, uint32_t col, double alpha) {
	if (!text || !text[0] || alpha <= 0.005) return;
	double r, g_, b;
	rgb_of(col, &r, &g_, &b);
	PangoLayout *layout = pango_cairo_create_layout(cr);
	PangoFontDescription *desc = pango_font_description_from_string(font);
	pango_font_description_set_absolute_size(desc, size * PANGO_SCALE);
	pango_layout_set_font_description(layout, desc);
	pango_layout_set_text(layout, text, -1);
	cairo_set_source_rgba(cr, r, g_, b, clampd(alpha, 0.0, 1.0));
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, layout);
	pango_font_description_free(desc);
	g_object_unref(layout);
}

static void draw_time_picker(cairo_t *cr, double w, double h) {
	set_hex(cr, COL_SURFACE);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);

	double tile, cy, x0;
	wheel_geom(w, h, &tile, &cy, &x0);
	double bh = bar_height_for_page(PAGE_TIME);
	double stride = tile + WHEEL_GAP;
	double rest_y = cy - tile * 0.5;
	double br, bg, bb;
	rgb_of(COL_WHEEL_BORDER, &br, &bg, &bb);

	/* Pass 0: fading/open neighbor strips behind solid center tiles */
	for (int c = 0; c < 3; c++) {
		struct wheel_col *wc = &g.wheel[c];
		if (wc->nbr_alpha <= 0.005) continue;
		double tx = x0 + c * stride;
		cairo_save(cr);
		cairo_rectangle(cr, tx - 1.0, WHEEL_TOP_Y, tile + 2.0, h - bh - WHEEL_TOP_Y);
		cairo_clip(cr);

		double cur_off = wc->offset;
		int center = (int)floor(cur_off + 0.5);
		int span = (int)ceil((h - bh - WHEEL_TOP_Y) / stride) + 1;
		for (int k = -span; k <= span; k++) {
			int raw = center + k;
			if (!wc->loop && (raw < 0 || raw >= wc->count)) continue;
			/* When center tile is drawn solid accent, skip drawing outlined slot directly underneath */
			if (wc->center_solid && raw == center) continue;
			double dy = (raw - cur_off) * stride;
			double iy = rest_y + dy;
			if (iy + tile < WHEEL_TOP_Y - 4.0 || iy > h - bh + 4.0) continue;
			char txt[8];
			wheel_item_text(c, raw, txt, sizeof(txt));
			double alpha = (wc->center_solid || raw != center) ? wc->nbr_alpha : 1.0;
			set_hex(cr, COL_SURFACE);
			cairo_rectangle(cr, tx, iy, tile, tile);
			cairo_fill(cr);
			cairo_set_source_rgba(cr, br, bg, bb, alpha);
			cairo_set_line_width(cr, 2.0);
			cairo_rectangle(cr, tx + 1.0, iy + 1.0, tile - 2.0, tile - 2.0);
			cairo_stroke(cr);
			draw_str_alpha(cr, txt, FONT_REGULAR, 44, tx + 10.0, iy + tile - 58.0, COL_MUTED, alpha);
		}
		cairo_restore(cr);
	}

	/* Pass 1: solid accent center tiles (resting OR settled while neighbors stay visible!) */
	for (int c = 0; c < 3; c++) {
		struct wheel_col *wc = &g.wheel[c];
		if (!wc->center_solid) continue;
		double tx = x0 + c * stride;
		char txt[8];
		wheel_item_text(c, wc->value, txt, sizeof(txt));
		set_hex(cr, g.accent);
		cairo_rectangle(cr, tx, rest_y, tile, tile);
		cairo_fill(cr);
		draw_str(cr, txt, FONT_REGULAR, 44, tx + 10.0, rest_y + tile - 58.0, 0, COL_WHITE, false);
	}

	/* Fixed TIME header */
	set_hex(cr, COL_SURFACE);
	cairo_rectangle(cr, 0, 0, w, WHEEL_TOP_Y);
	cairo_fill(cr);
	draw_str(cr, "TIME", FONT_SEMIBOLD, 14, MARGIN_X, 14.0, 0, COL_WHITE, false);
}

/* ---- Screen D: Alarm Repeats (`ALARM REPEATS ON`) ---- */
#define REPEAT_TOP_Y 62.0
#define REPEAT_ROW_H 58.0

static void draw_repeats(cairo_t *cr, double w, double h) {
	set_hex(cr, COL_SURFACE);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);
	draw_str(cr, "ALARM REPEATS ON", FONT_SEMIBOLD, 14, MARGIN_X, 14.0, 0, COL_WHITE, false);

	for (int d = 0; d < 7; d++) {
		double ry = REPEAT_TOP_Y + d * REPEAT_ROW_H;
		double box = 23.0;
		double bx = MARGIN_X;
		double by = ry + (REPEAT_ROW_H - box) * 0.5;
		bool checked = (g.temp_days & (1u << d)) != 0;

		set_hex(cr, COL_WHITE);
		cairo_set_line_width(cr, 2.2);
		cairo_rectangle(cr, bx + 1.1, by + 1.1, box - 2.2, box - 2.2);
		cairo_stroke(cr);
		if (checked) {
			/* Crisp white checkmark inside transparent square (NO accent fill!) */
			draw_glyph_check(cr, bx + box * 0.5, by + box * 0.5, 0.92, 2.3);
		}
		draw_str(cr, ZTA_DAY_NAMES[d], FONT_LIGHT, 25, bx + box + 16.0, ry + 11.0,
			w - bx - box - 32.0, COL_WHITE, false);
	}
}

/* ---- Screen E: Alarm Sounds (`CHOOSE AN ITEM`) ---- */
#define SOUND_TOP_Y 52.0
#define SOUND_ROW_H 60.0
#define SOUND_GROUP_H 46.0

static void draw_sound_picker(cairo_t *cr, double w, double h) {
	set_hex(cr, COL_SURFACE);
	cairo_rectangle(cr, 0, 0, w, h);
	cairo_fill(cr);

	double list_h = h - SOUND_TOP_Y;
	double content_h = SOUND_ROW_H + SOUND_GROUP_H + ZTA_N_SOUNDS * SOUND_ROW_H + 24.0;
	g.sound_max_scroll = content_h > list_h ? content_h - list_h : 0.0;
	g.sound_scroll = clampd(g.sound_scroll, 0.0, g.sound_max_scroll);

	cairo_save(cr);
	cairo_rectangle(cr, 0, SOUND_TOP_Y, w, list_h);
	cairo_clip(cr);

	double y = SOUND_TOP_Y + 6.0 - g.sound_scroll;
	bool vib_sel = (!strcmp(g.draft.sound, "vibrate") || !strcasecmp(g.draft.sound, "vibrate only"));
	double icx = MARGIN_X + 18.0;

	/* Top option: vibrate only */
	set_hex(cr, COL_WHITE);
	cairo_set_line_width(cr, 2.0);
	cairo_new_path(cr);
	cairo_arc(cr, icx, y + SOUND_ROW_H * 0.5, 17.5, 0, 2 * M_PI);
	cairo_stroke(cr);
	draw_glyph_vibrate(cr, icx, y + SOUND_ROW_H * 0.5);
	draw_str(cr, "vibrate only", FONT_LIGHT, 25, icx + 32.0, y + 12.0,
		w - icx - 46.0, vib_sel ? g.accent : COL_WHITE, false);
	y += SOUND_ROW_H;

	/* Group header: ztOS */
	draw_str(cr, "ztOS", FONT_LIGHT, 22, MARGIN_X, y + 14.0, w - 2 * MARGIN_X, COL_MUTED, false);
	y += SOUND_GROUP_H;

	/* Sound list */
	int cur_idx = vib_sel ? -1 : zta_sound_index(g.draft.sound);
	for (int i = 0; i < ZTA_N_SOUNDS; i++) {
		double cy = y + SOUND_ROW_H * 0.5;
		bool playing = (g.preview_idx == i && g.preview_pid > 0);
		if (playing) {
			set_hex(cr, g.accent);
			cairo_new_path(cr);
			cairo_arc(cr, icx, cy, 18.0, 0, 2 * M_PI);
			cairo_fill(cr);
			set_hex(cr, COL_WHITE);
			draw_glyph_stop(cr, icx, cy);
		} else {
			set_hex(cr, COL_WHITE);
			cairo_set_line_width(cr, 2.0);
			cairo_new_path(cr);
			cairo_arc(cr, icx, cy, 17.5, 0, 2 * M_PI);
			cairo_stroke(cr);
			draw_glyph_play(cr, icx, cy);
		}
		draw_str(cr, ZTA_SOUNDS[i].label, FONT_LIGHT, 25, icx + 32.0, y + 12.0,
			w - icx - 46.0, (i == cur_idx) ? g.accent : COL_WHITE, false);
		y += SOUND_ROW_H;
	}

	cairo_restore(cr);

	/* Fixed header */
	set_hex(cr, COL_SURFACE);
	cairo_rectangle(cr, 0, 0, w, SOUND_TOP_Y);
	cairo_fill(cr);
	draw_str(cr, "CHOOSE AN ITEM", FONT_SEMIBOLD, 14, MARGIN_X, 14.0, 0, COL_WHITE, false);
}

static void render_page_body(cairo_t *cr, int page, double w, double h) {
	switch (page) {
	case PAGE_HOME:    draw_home(cr, w, h); break;
	case PAGE_FORM:    draw_form(cr, w, h); break;
	case PAGE_TIME:    draw_time_picker(cr, w, h); break;
	case PAGE_REPEATS: draw_repeats(cr, w, h); break;
	case PAGE_SOUND:   draw_sound_picker(cr, w, h); break;
	}
}

static void render_page_full(cairo_t *cr, int page, double w, double h) {
	render_page_body(cr, page, w, h);
	draw_appbar(cr, page, w, h);
}

/* ---- Retained GPU surface management ---- */
static cairo_surface_t *make_snapshot_body(int page, unsigned *rev_out) {
	int w = zmc.width > 0 ? zmc.width : 400;
	int h = zmc.height > 0 ? zmc.height : 864;
	int s = zmc.scale > 0 ? zmc.scale : 1;
	cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * s, h * s);
	cairo_t *cr = cairo_create(surf);
	cairo_scale(cr, s, s);
	render_page_body(cr, page, w, h);
	cairo_destroy(cr);
	(*rev_out)++;
	return surf;
}

#define BAR_BTN_SPRITE_W 220.0
#define BAR_DOTS_SPRITE_W 56.0
#define BAR_DOTS_SPRITE_H 28.0

static void draw_bar_gpu(int page, double w, double h, int s) {
	if (g.bar_slide_y >= 0.999) return;
	int draw_pg = (g.bar_swap_phase != 0 || g.bar_slide_start != 0) ? g.bar_shown_page : page;
	bool draw_new = (g.bar_swap_phase != 0 || g.bar_slide_start != 0) ? g.bar_shown_is_new : g.is_new;
	if (draw_pg == PAGE_SOUND && page == PAGE_SOUND) return;
	if (draw_pg == PAGE_SOUND) draw_pg = g.bar_target_page;

	double slide_dy = g.bar_slide_y * BAR_REST_H;
	double bar_y = h - BAR_REST_H + slide_dy;
	double sr = (double)((COL_SURFACE >> 16) & 0xFF) / 255.0;
	double sg = (double)((COL_SURFACE >> 8) & 0xFF) / 255.0;
	double sb = (double)(COL_SURFACE & 0xFF) / 255.0;
	zmc_gpu_rect(0.0, bar_y, w, BAR_REST_H + 1.0, sr, sg, sb);

	if (g.bar_swap_phase != 2) {
		int pressed_id = (g.bar_swap_phase == 0) ? g.bar_pressed : 0;
		if (!g.bar_btn_surf || g.bar_btn_page != draw_pg || g.bar_btn_new != draw_new ||
				g.bar_btn_pressed != pressed_id || g.bar_btn_accent != g.accent ||
				g.bar_btn_scale != s) {
			if (g.bar_btn_surf) {
				zmg_forget(g.bar_btn_surf);
				cairo_surface_destroy(g.bar_btn_surf);
			}
			int bw_px = (int)(BAR_BTN_SPRITE_W * s);
			int bh_px = (int)(BAR_REST_H * s);
			g.bar_btn_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, bw_px, bh_px);
			cairo_t *cr = cairo_create(g.bar_btn_surf);
			cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
			cairo_paint(cr);
			cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
			cairo_scale(cr, s, s);
			struct bar_btn btns[2];
			int n = page_bar_buttons_for(draw_pg, draw_new, btns, w, h);
			double x_off = w * 0.5 - BAR_BTN_SPRITE_W * 0.5;
			for (int i = 0; i < n; i++) {
				bool pressed = (pressed_id == (int)btns[i].id);
				draw_bar_button_glyph(cr, &btns[i], btns[i].cx - x_off, BAR_REST_H * 0.5, pressed);
			}
			cairo_destroy(cr);
			g.bar_btn_rev++;
			g.bar_btn_page = draw_pg;
			g.bar_btn_new = draw_new;
			g.bar_btn_pressed = pressed_id;
			g.bar_btn_accent = g.accent;
			g.bar_btn_scale = s;
		}
		double btn_dy = g.bar_swap_y * (BAR_REST_H * 0.95);
		double x0 = w * 0.5 - BAR_BTN_SPRITE_W * 0.5;
		double y0 = bar_y + btn_dy;
		double c[4][3] = {
			{ x0, y0, 0.0 },
			{ x0 + BAR_BTN_SPRITE_W, y0, 0.0 },
			{ x0, y0 + BAR_REST_H, 0.0 },
			{ x0 + BAR_BTN_SPRITE_W, y0 + BAR_REST_H, 0.0 },
		};
		zmc_gpu_quad(g.bar_btn_surf, g.bar_btn_rev, c, 1.0);
	}

	if (!g.bar_dots_surf || g.bar_dots_cached_pressed != g.bar_dots_pressed ||
			g.bar_dots_accent != g.accent || g.bar_dots_scale != s) {
		if (g.bar_dots_surf) {
			zmg_forget(g.bar_dots_surf);
			cairo_surface_destroy(g.bar_dots_surf);
		}
		g.bar_dots_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
			(int)(BAR_DOTS_SPRITE_W * s), (int)(BAR_DOTS_SPRITE_H * s));
		cairo_t *cr = cairo_create(g.bar_dots_surf);
		cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
		cairo_scale(cr, s, s);
		double dx0 = BAR_DOTS_SPRITE_W - 34.0;
		set_hex(cr, g.bar_dots_pressed ? g.accent : COL_WHITE);
		for (int k = 0; k < 3; k++) {
			cairo_new_path(cr);
			cairo_arc(cr, dx0 + k * 7.5, 13.0, 2.0, 0, 2 * M_PI);
			cairo_fill(cr);
		}
		cairo_destroy(cr);
		g.bar_dots_rev++;
		g.bar_dots_cached_pressed = g.bar_dots_pressed;
		g.bar_dots_accent = g.accent;
		g.bar_dots_scale = s;
	}
	double dx = w - BAR_DOTS_SPRITE_W;
	double dc[4][3] = {
		{ dx, bar_y, 0.0 },
		{ w,  bar_y, 0.0 },
		{ dx, bar_y + BAR_DOTS_SPRITE_H, 0.0 },
		{ w,  bar_y + BAR_DOTS_SPRITE_H, 0.0 },
	};
	zmc_gpu_quad(g.bar_dots_surf, g.bar_dots_rev, dc, 1.0);
}

static void ensure_layer_surface(void) {
	int w = zmc.width > 0 ? zmc.width : 400;
	int h = zmc.height > 0 ? zmc.height : 864;
	int s = zmc.scale > 0 ? zmc.scale : 1;
	if (!g.layer_surf || g.layer_w != w || g.layer_h != h || g.layer_scale != s) {
		if (g.layer_surf) {
			zmg_forget(g.layer_surf);
			cairo_surface_destroy(g.layer_surf);
		}
		g.layer_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * s, h * s);
		g.layer_w = w; g.layer_h = h; g.layer_scale = s;
		g.layer_dirty = true;
	}
	if (g.layer_dirty) {
		cairo_t *cr = cairo_create(g.layer_surf);
		cairo_scale(cr, s, s);
		/* Always bake resting bar icons into layer_surf so ending a GPU bounce
		 * transitions seamlessly back to static layer_surf with zero re-render. */
		int save_phase = g.bar_swap_phase;
		double save_y = g.bar_swap_y;
		double save_slide = g.bar_slide_y;
		g.bar_swap_phase = 0;
		g.bar_swap_y = 0.0;
		g.bar_slide_y = 0.0;
		render_page_full(cr, g.page, w, h);
		g.bar_swap_phase = save_phase;
		g.bar_swap_y = save_y;
		g.bar_slide_y = save_slide;
		cairo_destroy(cr);
		g.layer_rev++;
		g.layer_page = g.page;
		g.layer_is_new = g.is_new;
		g.layer_dirty = false;
	}
}

/* ---- Animations & navigation ---- */
static bool any_anim_active(void) {
	if (g.turn_active) return true;
	if (g.bar_start != 0) return true;
	if (g.bar_swap_phase != 0) return true;
	if (g.bar_slide_start != 0) return true;
	if (g.picker_start != 0) return true;
	if (g.form_scrolling_anim) return true;
	if (g.form_press_idx >= 0 || g.form_pending_nav >= 0) return true;
	if (g.home_flinging || g.sound_flinging) return true;
	if (g.anim_toggle_idx >= 0) return true;
	for (int c = 0; c < 3; c++) {
		if (g.wheel[c].flinging || g.wheel[c].settling || g.wheel[c].nbr_start != 0) return true;
	}
	return false;
}

static void start_bar_swap(int from_page, bool from_new, int to_page, bool to_new) {
	g.bar_shown_page = from_page;
	g.bar_shown_is_new = from_new;
	g.bar_target_page = to_page;
	g.bar_target_is_new = to_new;
	g.bar_swap_phase = 1; /* slide old buttons straight down */
	g.bar_swap_y = 0.0;
	g.bar_swap_start = zmc_now_ms();
	if (g.bar_swap_start == 0) g.bar_swap_start = 1;
}

static void trigger_bar_entrance(void) {
	if (g.page == PAGE_SOUND) return;
	if (g.bar_swap_phase == 1 || g.bar_swap_phase == 2) return;
	g.bar_shown_page = g.page;
	g.bar_shown_is_new = g.is_new;
	g.bar_target_page = g.page;
	g.bar_target_is_new = g.is_new;
	g.bar_swap_phase = 3;
	g.bar_first_frame = true;
	g.bar_swap_y = 1.0;
	g.bar_swap_start = zmc_now_ms() ? zmc_now_ms() : 1;
}

static void start_bar_slide(bool visible) {
	g.bar_slide_from = g.bar_slide_y;
	g.bar_slide_to = visible ? 0.0 : 1.0;
	g.bar_slide_start = zmc_now_ms();
	if (g.bar_slide_start == 0) g.bar_slide_start = 1;
}

static int classify_transition(int from_page, int to_page, bool forward) {
	if ((from_page == PAGE_HOME && to_page == PAGE_FORM) || (forward && to_page == PAGE_FORM))
		return TRAN_SLIDE_UP;
	if (from_page == PAGE_FORM && to_page == PAGE_HOME)
		return TRAN_SLIDE_DOWN;
	if (from_page == PAGE_FORM && (to_page == PAGE_TIME || to_page == PAGE_REPEATS || to_page == PAGE_SOUND))
		return TRAN_BANDS_IN;
	if ((from_page == PAGE_TIME || from_page == PAGE_REPEATS || from_page == PAGE_SOUND) && to_page == PAGE_FORM)
		return TRAN_BANDS_OUT;
	return forward ? TRAN_SLIDE_UP : TRAN_SLIDE_DOWN;
}

static void navigate_to(int next_page, bool forward) {
	if (next_page == g.page) return;
	int from_page = g.page;
	bool from_new = (from_page == PAGE_FORM) ? g.is_new : g.bar_shown_is_new;
	stop_preview();
	if (g.name_focused) {
		g.name_focused = false;
		zmc_keyboard(false);
		zmc_osk_box(0);
	}
	g.form_press_idx = -1;
	g.form_pending_nav = -1;
	g.bar_open = false;
	g.bar_t = 0.0;
	g.bar_start = 0;
	g.bar_pressed = 0;
	g.bar_dots_pressed = false;
	g.picker_open = false;
	g.picker_closing_dark = false;
	g.picker_t = 0.0;
	g.picker_start = 0;
	g.form_scrolling_anim = false;

	/* Independent Bottom App Bar animations */
	if (next_page == PAGE_SOUND) {
		g.bar_shown_page = from_page;
		g.bar_shown_is_new = from_new;
		g.bar_swap_phase = 0;
		start_bar_slide(false);
	} else if (from_page == PAGE_SOUND) {
		g.bar_shown_page = next_page;
		g.bar_shown_is_new = g.is_new;
		g.bar_swap_phase = 0;
		g.bar_slide_y = 1.0;
		start_bar_slide(true);
	} else {
		g.bar_slide_y = 0.0;
		g.bar_slide_start = 0;
		start_bar_swap(from_page, from_new, next_page, g.is_new);
	}

	if (zmc_gpu_ready()) {
		if (g.turn_from_surf) { zmg_forget(g.turn_from_surf); cairo_surface_destroy(g.turn_from_surf); }
		if (g.turn_to_surf)   { zmg_forget(g.turn_to_surf);   cairo_surface_destroy(g.turn_to_surf); }
		int kind = classify_transition(from_page, next_page, forward);
		g.turn_from_surf = make_snapshot_body(from_page, &g.turn_from_rev);
		g.turn_from_page = from_page;
		g.page = next_page;
		g.turn_to_page = next_page;
		g.turn_to_surf = make_snapshot_body(next_page, &g.turn_to_rev);
		g.turn_kind = kind;
		g.turn_dur = (kind == TRAN_SLIDE_UP) ? SLIDE_IN_MS :
			     (kind == TRAN_SLIDE_DOWN) ? SLIDE_OUT_MS :
			     (kind == TRAN_BANDS_IN) ? BAND_IN_TOTAL_MS : BAND_TOTAL_MS;
		g.turn_active = true;
		g.turn_first_frame = true;
		g.turn_start = zmc_now_ms();
		if (g.turn_start == 0) g.turn_start = 1;
		zmc_present();
	} else {
		g.page = next_page;
		g.layer_dirty = true;
		zmc_redraw();
	}
}

static void open_new_alarm(void) {
	zta_alarm_default(&g.draft);
	g.is_new = true;
	g.edit_index = -1;
	g.form_scroll = 0;
	navigate_to(PAGE_FORM, true);
}

static void open_edit_alarm(int idx) {
	if (idx < 0 || idx >= g.store.count) return;
	g.draft = g.store.items[idx];
	g.is_new = false;
	g.edit_index = idx;
	g.form_scroll = 0;
	navigate_to(PAGE_FORM, true);
}

static void save_draft(void) {
	if (!g.draft.name[0]) snprintf(g.draft.name, sizeof(g.draft.name), "Alarm");
	g.draft.snooze_until = 0;
	if (g.is_new) {
		g.draft.id = g.store.next_id++;
		g.draft.enabled = true;
		if (g.store.count < ZTA_MAX_ALARMS) {
			g.store.items[g.store.count++] = g.draft;
		}
	} else if (g.edit_index >= 0 && g.edit_index < g.store.count) {
		g.draft.enabled = true; /* WP 8.1 re-enables alarm on Save */
		g.store.items[g.edit_index] = g.draft;
	}
	zta_store_save(&g.store);
	zta_daemon_send("reload");
	navigate_to(PAGE_HOME, false);
}

static void delete_draft(void) {
	if (!g.is_new && g.edit_index >= 0 && g.edit_index < g.store.count) {
		memmove(&g.store.items[g.edit_index], &g.store.items[g.edit_index + 1],
			(size_t)(g.store.count - g.edit_index - 1) * sizeof(struct zta_alarm));
		g.store.count--;
		zta_store_save(&g.store);
		zta_daemon_send("reload");
	}
	navigate_to(PAGE_HOME, false);
}

static void set_bar_open(bool open) {
	if (g.bar_open == open) return;
	g.bar_open = open;
	g.bar_from = g.bar_t;
	g.bar_to = open ? 1.0 : 0.0;
	g.bar_start = zmc_now_ms();
	if (g.bar_start == 0) g.bar_start = 1;
	g.layer_dirty = true;
	zmc_present();
}

static void init_time_wheels_from_draft(void) {
	int h12 = g.draft.hour % 12;
	int h_idx = (h12 == 0 ? 12 : h12) - 1;
	int ampm = g.draft.hour >= 12 ? 1 : 0;
	struct wheel_col defs[3] = {
		{ .count = 12, .loop = true,  .value = h_idx,          .offset = h_idx,          .center_solid = true },
		{ .count = 60, .loop = true,  .value = g.draft.minute, .offset = g.draft.minute, .center_solid = true },
		{ .count = 2,  .loop = false, .value = ampm,           .offset = ampm,           .center_solid = true },
	};
	for (int c = 0; c < 3; c++) g.wheel[c] = defs[c];
	g.wheel_active = -1;
}

static void wheel_fade_neighbors(struct wheel_col *wc, double to, double dur_ms, uint32_t now) {
	wc->nbr_from = wc->nbr_alpha;
	wc->nbr_to = to;
	wc->nbr_dur = dur_ms;
	wc->nbr_start = now ? now : 1;
}

static void commit_time_wheels_to_draft(void) {
	int h12 = ((g.wheel[0].value % 12) + 12) % 12 + 1; /* 1..12 */
	int m = ((g.wheel[1].value % 60) + 60) % 60;
	bool pm = (g.wheel[2].value == 1);
	int h24 = (h12 == 12) ? (pm ? 12 : 0) : (h12 + (pm ? 12 : 0));
	g.draft.hour = h24;
	g.draft.minute = m;
}

static void set_picker_open(bool open) {
	if (g.picker_open == open) return;
	g.picker_open = open;
	g.picker_closing_dark = !open; /* exact WP 8.1 black flash on collapse (00:17.800) */
	g.picker_from = g.picker_t;
	g.picker_to = open ? 1.0 : 0.0;
	g.picker_start = zmc_now_ms();
	if (g.picker_start == 0) g.picker_start = 1;

	/* Smoothly scroll form upward so all 5 Snooze options fit cleanly above bottom App Bar */
	struct form_layout fl = compute_form_layout();
	double exp_h = ZTA_N_SNOOZE * PICKER_ROW_H;
	double vis_h = (double)zmc.height - BAR_REST_H;
	double target_scroll = 0.0;
	if (open) {
		double bot = fl.snooze_y + FORM_LABEL_H + exp_h + 18.0;
		target_scroll = bot > vis_h ? bot - vis_h : 0.0;
	}
	g.form_scroll_from = g.form_scroll;
	g.form_scroll_to = target_scroll;
	g.form_scroll_start = g.picker_start;
	g.form_scrolling_anim = true;
	g.layer_dirty = true;
	zmc_present();
}

static void handle_bar_button(enum btn_id id) {
	zmc_haptic("tap");
	g.bar_open = false;
	g.bar_t = 0.0;
	g.bar_start = 0;
	switch (id) {
	case BTN_ADD:
		open_new_alarm();
		break;
	case BTN_SAVE:
		save_draft();
		break;
	case BTN_DELETE:
		delete_draft();
		break;
	case BTN_DONE:
		if (g.page == PAGE_TIME) {
			commit_time_wheels_to_draft();
		} else if (g.page == PAGE_REPEATS) {
			g.draft.days = g.temp_days;
		}
		navigate_to(PAGE_FORM, false);
		break;
	case BTN_CANCEL:
		navigate_to(PAGE_FORM, false);
		break;
	}
}

/* ---- GPU 5-band horizontal X-axis flip helper (exact WP 8.1 PickerPage) ---- */
static void draw_band_quad(cairo_surface_t *surf, unsigned rev,
		double w, double h, int scale, double y0, double y1, double angle_rad) {
	double ym = (y0 + y1) * 0.5;
	double hh = (y1 - y0) * 0.5;
	double ca = cos(angle_rad);
	double sa = sin(angle_rad);
	/* +z toward viewer: when angle_rad > 0, top edge tilts away (z < 0, narrower),
	 * bottom edge tilts toward viewer (z > 0, wider) — matches time_in_3.png & time_in_4.png */
	double c[4][3] = {
		{ 0.0, ym - hh * ca, -hh * sa },
		{ w,   ym - hh * ca, -hh * sa },
		{ 0.0, ym + hh * ca,  hh * sa },
		{ w,   ym + hh * ca,  hh * sa },
	};
	zmc_gpu_quad_region(surf, rev, 0.0, y0 * scale, w * scale, (y1 - y0) * scale, c, 1.0);
}

static void launch_form_pending(void) {
	int idx = g.form_pending_nav;
	g.form_pending_nav = -1;
	g.form_press_idx = -1;
	if (idx == 0) {
		init_time_wheels_from_draft();
		navigate_to(PAGE_TIME, true);
	} else if (idx == 1) {
		g.temp_days = g.draft.days;
		navigate_to(PAGE_REPEATS, true);
	} else if (idx == 2) {
		g.sound_scroll = 0;
		navigate_to(PAGE_SOUND, true);
	} else if (idx == 4) {
		set_picker_open(true);
	}
}

/* ---- Frame animation stepper ---- */
static void on_frame_step(void) {
	uint32_t now = zmc_now_ms();
	double dt = g.last_frame_ms ? clampd((double)(now - g.last_frame_ms) / 1000.0, 0.001, 0.05) : 0.016;
	g.last_frame_ms = now;
	bool dirty = false;
	bool overlay_only = false;

	if (g.form_press_idx >= 0) {
		/* Keep animating the ~70ms tilt-in while held */
		if (now - g.form_press_ms <= 85) dirty = true;
	}
	if (g.form_pending_nav >= 0) {
		if (now - g.form_pending_ms >= FORM_PRESS_MS) {
			launch_form_pending();
			/* launch_form_pending() may snapshot pages and call zmc_present()
			 * synchronously, advancing *_start timestamps past `now`.
			 * Return so uint32_t (now - *_start) never underflows and kills
			 * the opening transition / bar swap / picker on frame 0. */
			return;
		} else {
			dirty = true;
		}
	}

	if (g.turn_active && !g.turn_first_frame) {
		uint32_t el = (int32_t)(now - g.turn_start) > 0 ? (now - g.turn_start) : 0;
		double t = (double)el / g.turn_dur;
		if (t >= 1.0) {
			g.turn_active = false;
			g.turn_kind = TRAN_NONE;
			if (g.turn_from_surf) { zmg_forget(g.turn_from_surf); cairo_surface_destroy(g.turn_from_surf); g.turn_from_surf = NULL; }
			if (g.turn_to_surf)   { zmg_forget(g.turn_to_surf);   cairo_surface_destroy(g.turn_to_surf);   g.turn_to_surf = NULL; }
			dirty = true;
		} else {
			overlay_only = true;
		}
	} else if (g.turn_active) {
		overlay_only = true;
	}

	if (g.bar_swap_phase != 0) {
		uint32_t el = now - g.bar_swap_start;
		if (g.bar_swap_phase == 1) {
			double t = (double)el / BAR_SWAP_OUT_MS;
			if (t >= 1.0) {
				g.bar_swap_y = 1.0;
				g.bar_swap_phase = 2;
				g.bar_swap_start = now ? now : 1;
			} else {
				g.bar_swap_y = ease_in_cubic(t);
			}
			overlay_only = true;
		} else if (g.bar_swap_phase == 2) {
			if (el >= (uint32_t)BAR_SWAP_GAP_MS) {
				g.bar_shown_page = g.bar_target_page;
				g.bar_shown_is_new = g.bar_target_is_new;
				g.bar_swap_phase = 3;
				g.bar_first_frame = true;
				g.bar_swap_y = 1.0;
				g.bar_swap_start = now ? now : 1;
			}
			overlay_only = true;
		} else if (g.bar_swap_phase == 3) {
			if (!g.bar_first_frame) {
				double t = (double)el / BAR_SWAP_IN_MS;
				if (t >= 1.0) {
					g.bar_swap_y = 0.0;
					g.bar_swap_phase = 0;
					if (g.layer_page != g.page || g.layer_is_new != g.is_new) {
						dirty = true;
					} else {
						overlay_only = true;
					}
				} else {
					g.bar_swap_y = 1.0 - ease_bar_spring(t);
					overlay_only = true;
				}
			} else {
				overlay_only = true;
			}
		}
	}

	if (g.bar_slide_start != 0) {
		double dur = g.bar_slide_to > g.bar_slide_from ? BAR_SWAP_OUT_MS : 160.0;
		double t = (double)(now - g.bar_slide_start) / dur;
		if (t >= 1.0) {
			g.bar_slide_y = g.bar_slide_to;
			g.bar_slide_start = 0;
			if (!g.turn_active) dirty = true;
			else overlay_only = true;
		} else {
			double e = g.bar_slide_to > g.bar_slide_from ? ease_in_cubic(t) : ease_out_cubic(t);
			g.bar_slide_y = g.bar_slide_from + (g.bar_slide_to - g.bar_slide_from) * e;
			overlay_only = true;
		}
	}

	if (g.bar_start != 0) {
		double t = (double)(now - g.bar_start) / BAR_ANIM_MS;
		if (t >= 1.0) {
			g.bar_t = g.bar_to;
			g.bar_start = 0;
		} else {
			g.bar_t = g.bar_from + (g.bar_to - g.bar_from) * ease_out_cubic(t);
		}
		dirty = true;
	}

	if (g.picker_start != 0) {
		double t = (double)(now - g.picker_start) / PICKER_MS;
		if (t >= 1.0) {
			g.picker_t = g.picker_to;
			g.picker_start = 0;
			if (g.picker_t <= 0.001) g.picker_closing_dark = false;
		} else {
			g.picker_t = g.picker_from + (g.picker_to - g.picker_from) * ease_out_cubic(t);
		}
		dirty = true;
	}

	if (g.form_scrolling_anim) {
		double t = (double)(now - g.form_scroll_start) / PICKER_MS;
		if (t >= 1.0) {
			g.form_scroll = g.form_scroll_to;
			g.form_scrolling_anim = false;
		} else {
			g.form_scroll = g.form_scroll_from + (g.form_scroll_to - g.form_scroll_from) * ease_out_cubic(t);
		}
		dirty = true;
	}

	if (g.anim_toggle_idx >= 0) {
		double t = (double)(now - g.anim_toggle_start) / TOGGLE_MS;
		if (t >= 1.0) {
			g.anim_toggle_idx = -1;
		}
		dirty = true;
	}

	if (g.home_flinging) {
		g.home_scroll += g.home_vel * dt;
		g.home_vel *= pow(0.05, dt);
		if (g.home_scroll < 0.0) { g.home_scroll = 0.0; g.home_flinging = false; }
		if (g.home_scroll > g.home_max_scroll) { g.home_scroll = g.home_max_scroll; g.home_flinging = false; }
		if (fabs(g.home_vel) < 12.0) g.home_flinging = false;
		dirty = true;
	}

	if (g.sound_flinging) {
		g.sound_scroll += g.sound_vel * dt;
		g.sound_vel *= pow(0.05, dt);
		if (g.sound_scroll < 0.0) { g.sound_scroll = 0.0; g.sound_flinging = false; }
		if (g.sound_scroll > g.sound_max_scroll) { g.sound_scroll = g.sound_max_scroll; g.sound_flinging = false; }
		if (fabs(g.sound_vel) < 12.0) g.sound_flinging = false;
		dirty = true;
	}

	for (int c = 0; c < 3; c++) {
		struct wheel_col *wc = &g.wheel[c];
		if (wc->nbr_start != 0) {
			double t = (double)(now - wc->nbr_start) / (wc->nbr_dur > 1.0 ? wc->nbr_dur : 180.0);
			if (t >= 1.0) {
				wc->nbr_alpha = wc->nbr_to;
				wc->nbr_start = 0;
				if (wc->nbr_alpha <= 0.005) wc->active = false;
			} else {
				wc->nbr_alpha = wc->nbr_from + (wc->nbr_to - wc->nbr_from) * ease_out_cubic(t);
			}
			dirty = true;
		}
		if (wc->flinging) {
			wc->offset += wc->vel * dt;
			wc->vel *= pow(0.06, dt);
			if (!wc->loop) {
				if (wc->offset < 0.0) { wc->offset = 0.0; wc->vel = 0.0; }
				if (wc->offset > (double)(wc->count - 1)) { wc->offset = (double)(wc->count - 1); wc->vel = 0.0; }
			}
			if (fabs(wc->vel) < 0.85) {
				wc->flinging = false;
				double target = floor(wc->offset + 0.5);
				if (!wc->loop) target = clampd(target, 0.0, (double)(wc->count - 1));
				wc->settle_from = wc->offset;
				wc->settle_to = target;
				wc->settle_start = now ? now : 1;
				wc->settling = true;
			}
			dirty = true;
		}
		if (wc->settling) {
			double t = (double)(now - wc->settle_start) / WHEEL_SETTLE_MS;
			if (t >= 1.0) {
				wc->offset = wc->loop ? mod_wrap(wc->settle_to, wc->count) : clampd(wc->settle_to, 0.0, (double)(wc->count - 1));
				wc->value = (int)floor(wc->offset + 0.5) % wc->count;
				wc->settling = false;
				/* Exact WP 8.1: center tile returns solid accent immediately,
				 * while neighbors STAY visible until another column is tapped! */
				wc->center_solid = true;
				wc->active = true;
				zmc_haptic("tick");
			} else {
				wc->offset = wc->settle_from + (wc->settle_to - wc->settle_from) * ease_out_cubic(t);
			}
			dirty = true;
		}
	}

	if (g.name_focused && now - g.caret_ms >= 530) {
		g.caret_on = !g.caret_on;
		g.caret_ms = now;
		dirty = true;
	}

	if (dirty || overlay_only) {
		if (dirty) g.layer_dirty = true;
		if (g.perf) {
			g.perf_frames++;
			if (now - g.perf_t0 >= 1000) {
				fprintf(stderr, "ztalarms fps=%d\n", g.perf_frames);
				g.perf_frames = 0;
				g.perf_t0 = now;
			}
		}
		if (any_anim_active() || g.name_focused) {
			zmc_present();
		} else {
			g.frame_hook_active = false;
			zmc_on_frame(NULL);
		}
	} else if (!any_anim_active() && !g.name_focused) {
		g.frame_hook_active = false;
		zmc_on_frame(NULL);
	}
}

static void kick_frames(void) {
	g.last_frame_ms = zmc_now_ms();
	if (g.perf && g.perf_t0 == 0) g.perf_t0 = g.last_frame_ms;
	g.frame_hook_active = true;
	zmc_on_frame(on_frame_step);
}

static void on_resume_kick(void) {
	zmc_every(0, NULL);
	if (any_anim_active() || g.name_focused) {
		kick_frames();
	}
}

/* ---- ZrnMetroCore callbacks ---- */
static double app_render(cairo_t *cr, int page) {
	double w = zmc.width > 0 ? zmc.width : 400;
	double h = zmc.height > 0 ? zmc.height : 864;
	render_page_full(cr, page, w, h);
	return h;
}

static void app_overlay(int page) {
	(void)page;
	if (!zmc_gpu_ready()) return;
	double w = zmc.width > 0 ? zmc.width : 400;
	double h = zmc.height > 0 ? zmc.height : 864;
	int s = zmc.scale > 0 ? zmc.scale : 1;

	/* Bounce App Bar button(s) up on both cold launch reveal AND every app resume */
	if (zmc.active && !g.was_active) {
		g.was_active = true;
		if (!g.turn_active) {
			trigger_bar_entrance();
			if (!g.frame_hook_active) {
				/* Never call zmc_on_frame() recursively inside present_gpu() */
				zmc_every(1, on_resume_kick);
			}
		}
	} else if (!zmc.active && g.was_active) {
		g.was_active = false;
	}

	if (g.turn_active && g.turn_from_surf && g.turn_to_surf) {
		if (g.turn_first_frame) {
			/* Pre-upload BOTH snapshots to GPU before t=0 so no upload stall eats bands */
			zmg_prepare(g.turn_from_surf, g.turn_from_rev);
			zmg_prepare(g.turn_to_surf, g.turn_to_rev);
			g.turn_first_frame = false;
			g.turn_start = zmc_now_ms();
			if (g.turn_start == 0) g.turn_start = 1;
			if (g.bar_swap_phase == 1) g.bar_swap_start = g.turn_start;
			if (g.bar_slide_start != 0) g.bar_slide_start = g.turn_start;
		}
		if (g.bar_swap_phase == 3 && g.bar_first_frame) {
			g.bar_first_frame = false;
			g.bar_swap_start = zmc_now_ms();
			if (g.bar_swap_start == 0) g.bar_swap_start = 1;
		}
		uint32_t el = zmc_now_ms() - g.turn_start;
		double t = clampd((double)el / g.turn_dur, 0.0, 1.0);
		double full_c[4][3] = { { 0, 0, 0 }, { w, 0, 0 }, { 0, h, 0 }, { w, h, 0 } };
		if (g.perf && (g.turn_kind == TRAN_BANDS_IN || g.turn_kind == TRAN_BANDS_OUT)) {
			fprintf(stderr, "ztalarms band kind=%s el=%ums\n",
				g.turn_kind == TRAN_BANDS_IN ? "IN" : "OUT", el);
		}

		if (g.turn_kind == TRAN_SLIDE_UP) {
			/* Base page (`all`) stays flat; `new`/`edit` rises from +0.26*h -> 0 */
			zmc_gpu_quad(g.turn_from_surf, g.turn_from_rev, full_c, 1.0);
			double dy = (1.0 - ease_out_cubic(t)) * (h * 0.26);
			double c[4][3] = { { 0, dy, 0 }, { w, dy, 0 }, { 0, h + dy, 0 }, { w, h + dy, 0 } };
			zmc_gpu_quad(g.turn_to_surf, g.turn_to_rev, c, 1.0);
		} else if (g.turn_kind == TRAN_SLIDE_DOWN) {
			/* Base page (`all`) stays flat; `new`/`edit` drops 0 -> +0.26*h */
			zmc_gpu_quad(g.turn_to_surf, g.turn_to_rev, full_c, 1.0);
			double dy = ease_in_cubic(t) * (h * 0.26);
			double c[4][3] = { { 0, dy, 0 }, { w, dy, 0 }, { 0, h + dy, 0 }, { w, h + dy, 0 } };
			zmc_gpu_quad(g.turn_from_surf, g.turn_from_rev, c, 1.0);
		} else if (g.turn_kind == TRAN_BANDS_IN) {
			/* Exact WP 8.1 5-band horizontal X-axis flip IN over flat `new` form */
			zmc_gpu_quad(g.turn_from_surf, g.turn_from_rev, full_c, 1.0);
			double body_h = (g.turn_to_page == PAGE_SOUND) ? h : (h - BAR_REST_H);
			double bh = body_h / (double)BAND_COUNT;
			for (int b = 0; b < BAND_COUNT; b++) {
				double u = ((double)el - b * BAND_IN_STAGGER_MS) / BAND_IN_DUR_MS;
				if (u <= 0.0) continue;
				if (u > 1.0) u = 1.0;
				double ang = (1.0 - ease_out_quad(u)) * (M_PI * 0.5);
				draw_band_quad(g.turn_to_surf, g.turn_to_rev, w, h, s, b * bh, (b + 1) * bh, ang);
			}
		} else if (g.turn_kind == TRAN_BANDS_OUT) {
			/* Exact WP 8.1 5-band horizontal X-axis flip OUT revealing flat `new` form:
			 * mirrors TRAN_BANDS_IN (+90 -> 0) by tilting away (0 -> -90: top +z wide, bottom -z narrow) */
			zmc_gpu_quad(g.turn_to_surf, g.turn_to_rev, full_c, 1.0);
			double body_h = (g.turn_from_page == PAGE_SOUND) ? h : (h - BAR_REST_H);
			double bh = body_h / (double)BAND_COUNT;
			for (int b = 0; b < BAND_COUNT; b++) {
				double u = ((double)el - b * BAND_STAGGER_MS) / BAND_DUR_MS;
				if (u >= 1.0) continue;
				if (u < 0.0) u = 0.0;
				double ang = -ease_in_quad(u) * (M_PI * 0.5);
				draw_band_quad(g.turn_from_surf, g.turn_from_rev, w, h, s, b * bh, (b + 1) * bh, ang);
			}
		}

		/* Keep stationary/swapping Bottom App Bar crisp on top with zero texture uploads */
		draw_bar_gpu(g.page, w, h, s);
		return;
	}

	/* Keep frame updated on GPU cleanly during wheel/bar/picker/toggle/tilt animations */
	ensure_layer_surface();
	if (g.bar_swap_phase == 3 && g.bar_first_frame) {
		/* Upload layer_surf BEFORE starting the bounce clock so cold-start upload never eats frames */
		zmg_prepare(g.layer_surf, g.layer_rev);
		g.bar_first_frame = false;
		g.bar_swap_start = zmc_now_ms();
		if (g.bar_swap_start == 0) g.bar_swap_start = 1;
	}
	double c[4][3] = { { 0, 0, 0 }, { w, 0, 0 }, { 0, h, 0 }, { w, h, 0 } };
	zmc_gpu_quad(g.layer_surf, g.layer_rev, c, 1.0);
	if (g.bar_swap_phase != 0 || g.bar_slide_start != 0) {
		draw_bar_gpu(g.page, w, h, s);
	}
}

static void app_text(const char *typed) {
	if (!g.name_focused || !typed) return;
	size_t len = strlen(g.draft.name);
	if (!strcmp(typed, "\b")) {
		if (g.name_replace_on_type) {
			g.draft.name[0] = 0;
			g.name_replace_on_type = false;
		} else if (len > 0) {
			/* pop last UTF-8 character */
			size_t i = len - 1;
			while (i > 0 && ((unsigned char)g.draft.name[i] & 0xC0) == 0x80) i--;
			g.draft.name[i] = 0;
		}
	} else if (!strcmp(typed, "\n")) {
		g.name_focused = false;
		zmc_keyboard(false);
		zmc_osk_box(0);
	} else if ((unsigned char)typed[0] >= 0x20) {
		if (g.name_replace_on_type) {
			g.draft.name[0] = 0;
			len = 0;
			g.name_replace_on_type = false;
		}
		size_t tl = strlen(typed);
		if (len + tl < sizeof(g.draft.name) - 1) {
			memcpy(g.draft.name + len, typed, tl);
			g.draft.name[len + tl] = 0;
		}
	}
	g.caret_on = true;
	g.caret_ms = zmc_now_ms();
	g.layer_dirty = true;
	zmc_present();
}

static bool app_back(void) {
	if (g.bar_open) {
		set_bar_open(false);
		kick_frames();
		return true;
	}
	if (g.picker_open) {
		set_picker_open(false);
		kick_frames();
		return true;
	}
	if (g.name_focused) {
		g.name_focused = false;
		zmc_keyboard(false);
		zmc_osk_box(0);
		g.layer_dirty = true;
		zmc_present();
		return true;
	}
	if (g.page == PAGE_TIME || g.page == PAGE_REPEATS || g.page == PAGE_SOUND) {
		navigate_to(PAGE_FORM, false);
		kick_frames();
		return true;
	}
	if (g.page == PAGE_FORM) {
		navigate_to(PAGE_HOME, false);
		kick_frames();
		return true;
	}
	return false; /* exit app from Home */
}

static void app_resized(void) {
	g.layer_dirty = true;
	if (g.layer_surf) { cairo_surface_destroy(g.layer_surf); g.layer_surf = NULL; }
	zmc_present();
}

/* ---- Touch hit-testing & 60 FPS gestures ---- */
static bool app_touch(int phase, int id, double x, double y, uint32_t time) {
	double w = zmc.width > 0 ? zmc.width : 400;
	double h = zmc.height > 0 ? zmc.height : 864;

	if (phase == 0) {
		if (g.turn_active) return true;
		reload_accent();
		g.touch_id = id;
		g.down_x = x; g.down_y = y; g.last_y = y; g.last_t = time;
		g.moved = false;
		g.touch_kind = TK_NONE;
		g.hit_arg = -1;

		/* 1. Bottom App Bar hits (except Sound picker which has no bar) */
		if (g.page != PAGE_SOUND) {
			double bh = bar_height_for_page(g.page);
			double bar_y = h - bh;
			if (y >= bar_y) {
				if (x >= w - 58.0 && y <= bar_y + 42.0) {
					g.touch_kind = TK_BAR_DOTS;
					g.bar_dots_pressed = true;
					g.layer_dirty = true;
					zmc_present();
					return true;
				}
				struct bar_btn btns[2];
				int n = page_bar_buttons(g.page, btns, w, h);
				for (int i = 0; i < n; i++) {
					double dx = x - btns[i].cx, dy = y - btns[i].cy;
					if (dx * dx + dy * dy <= (BAR_BTN_R + 12.0) * (BAR_BTN_R + 12.0)) {
						g.touch_kind = TK_BAR_BTN;
						g.bar_pressed = (int)btns[i].id;
						g.hit_arg = (int)btns[i].id;
						g.layer_dirty = true;
						zmc_present();
						return true;
					}
				}
				if (g.bar_open) { set_bar_open(false); kick_frames(); }
				return true;
			}
			/* Tapping outside expanded App Bar collapses it smoothly */
			if (g.bar_open) {
				set_bar_open(false);
				kick_frames();
				return true;
			}
		}

		/* 2. Page-specific hit testing */
		if (g.page == PAGE_HOME) {
			g.home_flinging = false;
			if (y >= HOME_TOP_Y && g.store.count > 0) {
				int idx = (int)((y - HOME_TOP_Y + g.home_scroll) / HOME_ROW_H);
				if (idx >= 0 && idx < g.store.count) {
					double tx = w - MARGIN_X - TOGGLE_W - 14.0;
					if (x >= tx) {
						g.touch_kind = TK_HOME_TOGGLE;
						g.drag_toggle_idx = idx;
						g.drag_toggle_pos = g.store.items[idx].enabled ? 1.0 : 0.0;
						g.drag_toggle_start_x = x;
						g.drag_toggle_moved = false;
					} else {
						g.touch_kind = TK_HOME_ROW;
						g.hit_arg = idx;
						g.press_home_idx = idx;
					}
				}
			}
			return true;
		}

		if (g.page == PAGE_FORM) {
			struct form_layout fl = compute_form_layout();
			double py = y + g.form_scroll;
			if (g.picker_open) {
				double sby = fl.snooze_y + FORM_LABEL_H;
				double exp_h = ZTA_N_SNOOZE * PICKER_ROW_H;
				if (x >= MARGIN_X && x <= w - MARGIN_X && py >= sby && py < sby + exp_h) {
					g.touch_kind = TK_PICKER_ITEM;
					g.hit_arg = (int)((py - sby) / PICKER_ROW_H);
				} else {
					set_picker_open(false);
					kick_frames();
				}
				return true;
			}
			if (g.name_focused) {
				double nby = fl.name_y + FORM_LABEL_H;
				if (!(py >= nby && py <= nby + FORM_BOX_H)) {
					g.name_focused = false;
					zmc_keyboard(false);
					zmc_osk_box(0);
					g.layer_dirty = true;
					zmc_present();
				}
			}
			if (py >= fl.time_y && py <= fl.time_y + FORM_LABEL_H + FORM_BOX_H) {
				g.touch_kind = TK_FORM_ITEM; g.hit_arg = 0;
			} else if (py >= fl.repeats_y && py <= fl.repeats_y + FORM_LABEL_H + FORM_BOX_H) {
				g.touch_kind = TK_FORM_ITEM; g.hit_arg = 1;
			} else if (py >= fl.sound_y && py <= fl.sound_y + FORM_LABEL_H + FORM_BOX_H) {
				g.touch_kind = TK_FORM_ITEM; g.hit_arg = 2;
			} else if (py >= fl.name_y && py <= fl.name_y + FORM_LABEL_H + FORM_BOX_H) {
				g.touch_kind = TK_FORM_ITEM; g.hit_arg = 3;
			} else if (py >= fl.snooze_y && py <= fl.snooze_y + FORM_LABEL_H + FORM_BOX_H) {
				g.touch_kind = TK_FORM_ITEM; g.hit_arg = 4;
			}
			if (g.touch_kind == TK_FORM_ITEM && g.hit_arg != 3) {
				double bw = w - 2.0 * MARGIN_X;
				g.form_press_idx = g.hit_arg;
				g.form_press_rx = clampd((x - MARGIN_X) / (bw > 1.0 ? bw : 1.0), 0.0, 1.0);
				g.form_press_ms = zmc_now_ms();
				g.layer_dirty = true;
				kick_frames();
			}
			return true;
		}

		if (g.page == PAGE_TIME) {
			double tile, cy, x0;
			wheel_geom(w, h, &tile, &cy, &x0);
			double stride = tile + WHEEL_GAP;
			uint32_t now = zmc_now_ms();
			if (y >= WHEEL_TOP_Y && y < h - BAR_REST_H) {
				int col = -1;
				for (int c = 0; c < 3; c++) {
					double tx = x0 + c * stride;
					if (x >= tx - 4.0 && x <= tx + tile + 4.0) { col = c; break; }
				}
				if (col >= 0) {
					/* Smoothly fade out any OTHER open column's neighbors (exact 00:27.133 & 00:32.067) */
					for (int c = 0; c < 3; c++) {
						if (c != col) {
							struct wheel_col *ow = &g.wheel[c];
							ow->flinging = false;
							ow->settling = false;
							ow->value = ((int)floor(ow->offset + 0.5) % ow->count + ow->count) % ow->count;
							ow->offset = ow->value;
							ow->center_solid = true;
							if (ow->nbr_alpha > 0.005) {
								wheel_fade_neighbors(ow, 0.0, WHEEL_FADE_OUT_MS, now);
							}
						}
					}
					struct wheel_col *wc = &g.wheel[col];
					wc->flinging = false;
					wc->settling = false;
					wc->active = true;
					wc->center_solid = false; /* immediately switches to #1F1F1F + #777777 outline */
					if (wc->nbr_alpha < 0.995) {
						wheel_fade_neighbors(wc, 1.0, WHEEL_FADE_IN_MS, now);
					}
					g.wheel_active = col;
					g.wheel_down_y = y;
					g.wheel_last_y = y;
					g.wheel_down_off = wc->offset;
					g.wheel_last_ms = time;
					g.wheel_moved = false;
					g.touch_kind = TK_WHEEL;
					g.layer_dirty = true;
					kick_frames();
				}
			}
			return true;
		}

		if (g.page == PAGE_REPEATS) {
			if (y >= REPEAT_TOP_Y && y < REPEAT_TOP_Y + 7 * REPEAT_ROW_H) {
				g.touch_kind = TK_REPEAT_ROW;
				g.hit_arg = (int)((y - REPEAT_TOP_Y) / REPEAT_ROW_H);
			}
			return true;
		}

		if (g.page == PAGE_SOUND) {
			g.sound_flinging = false;
			if (y >= SOUND_TOP_Y) {
				double sy = y - (SOUND_TOP_Y + 6.0) + g.sound_scroll;
				if (sy >= 0 && sy < SOUND_ROW_H) {
					g.touch_kind = TK_SOUND_ROW;
					g.hit_arg = -1; /* vibrate only */
				} else if (sy >= SOUND_ROW_H + SOUND_GROUP_H) {
					int idx = (int)((sy - SOUND_ROW_H - SOUND_GROUP_H) / SOUND_ROW_H);
					if (idx >= 0 && idx < ZTA_N_SOUNDS) {
						if (x < MARGIN_X + 54.0) {
							g.touch_kind = TK_SOUND_PLAY;
							g.hit_arg = idx;
						} else {
							g.touch_kind = TK_SOUND_ROW;
							g.hit_arg = idx;
						}
					}
				}
			}
			return true;
		}

		return true;
	}

	if (id != g.touch_id) return false;

	if (phase == 1) {
		double dy = y - g.down_y, dx = x - g.down_x;
		if (fabs(dy) > 8.0 || fabs(dx) > 8.0) g.moved = true;

		if (g.touch_kind == TK_HOME_TOGGLE && g.drag_toggle_idx >= 0) {
			if (fabs(x - g.drag_toggle_start_x) > 5.0) {
				g.drag_toggle_moved = true;
				double start_pos = g.store.items[g.drag_toggle_idx].enabled ? 1.0 : 0.0;
				g.drag_toggle_pos = clampd(start_pos + (x - g.drag_toggle_start_x) / (TOGGLE_W - TOGGLE_THUMB_W), 0.0, 1.0);
				g.layer_dirty = true;
				zmc_present();
			}
		} else if (g.touch_kind == TK_HOME_ROW || g.touch_kind == TK_HOME_SCROLL) {
			if (g.moved && g.home_max_scroll > 0.0) {
				g.touch_kind = TK_HOME_SCROLL;
				double ddy = y - g.last_y;
				g.home_scroll = clampd(g.home_scroll - ddy, 0.0, g.home_max_scroll);
				uint32_t dt = time > g.last_t ? time - g.last_t : 16;
				g.home_vel = -ddy / (dt / 1000.0);
				g.layer_dirty = true;
				zmc_present();
			}
		} else if (g.touch_kind == TK_WHEEL && g.wheel_active >= 0) {
			double tile, cy, x0;
			wheel_geom(w, h, &tile, &cy, &x0);
			double stride = tile + WHEEL_GAP;
			struct wheel_col *wc = &g.wheel[g.wheel_active];
			double total_dy = y - g.wheel_down_y;
			if (fabs(total_dy) > 6.0) g.wheel_moved = true;
			double off = g.wheel_down_off - total_dy / stride;
			if (!wc->loop) off = clampd(off, -0.25, (double)(wc->count - 1) + 0.25);
			uint32_t dt = time > g.wheel_last_ms ? time - g.wheel_last_ms : 16;
			double ddy = y - g.wheel_last_y;
			wc->vel = -(ddy / stride) / (dt / 1000.0);
			wc->offset = off;
			g.wheel_last_y = y;
			g.wheel_last_ms = time;
			g.layer_dirty = true;
			zmc_present();
		} else if ((g.touch_kind == TK_SOUND_ROW || g.touch_kind == TK_SOUND_PLAY) && g.moved && g.sound_max_scroll > 0.0) {
			double ddy = y - g.last_y;
			g.sound_scroll = clampd(g.sound_scroll - ddy, 0.0, g.sound_max_scroll);
			uint32_t dt = time > g.last_t ? time - g.last_t : 16;
			g.sound_vel = -ddy / (dt / 1000.0);
			g.layer_dirty = true;
			zmc_present();
		}
		g.last_y = y; g.last_t = time;
		return true;
	}

	if (phase == 2 || phase == 3) {
		bool cancel = (phase == 3);
		int tk = g.touch_kind;
		g.touch_kind = TK_NONE;
		g.touch_id = -1;

		if (tk == TK_BAR_DOTS) {
			g.bar_dots_pressed = false;
			if (!cancel) {
				zmc_haptic("tick");
				set_bar_open(!g.bar_open);
				kick_frames();
			}
			g.layer_dirty = true;
			zmc_present();
			return true;
		}
		if (tk == TK_BAR_BTN) {
			int bid = g.bar_pressed;
			g.bar_pressed = 0;
			g.layer_dirty = true;
			if (!cancel && bid > 0) {
				handle_bar_button((enum btn_id)bid);
				kick_frames();
			} else {
				zmc_present();
			}
			return true;
		}
		if (tk == TK_HOME_TOGGLE && g.drag_toggle_idx >= 0) {
			int idx = g.drag_toggle_idx;
			bool next_on = g.drag_toggle_moved ? (g.drag_toggle_pos >= 0.5) : !g.store.items[idx].enabled;
			double from_pos = g.drag_toggle_moved ? g.drag_toggle_pos : (g.store.items[idx].enabled ? 1.0 : 0.0);
			g.drag_toggle_idx = -1;
			if (!cancel && idx < g.store.count) {
				g.store.items[idx].enabled = next_on;
				g.store.items[idx].snooze_until = 0;
				zta_store_save(&g.store);
				zta_daemon_send("reload");
				g.anim_toggle_idx = idx;
				g.anim_toggle_from = from_pos;
				g.anim_toggle_to = next_on ? 1.0 : 0.0;
				g.anim_toggle_start = zmc_now_ms();
				if (g.anim_toggle_start == 0) g.anim_toggle_start = 1;
				zmc_haptic("click");
				kick_frames();
			}
			g.layer_dirty = true;
			zmc_present();
			return true;
		}
		if (tk == TK_HOME_ROW) {
			g.press_home_idx = -1;
			if (!cancel && !g.moved && g.hit_arg >= 0) {
				zmc_haptic("tap");
				open_edit_alarm(g.hit_arg);
				kick_frames();
			}
			return true;
		}
		if (tk == TK_HOME_SCROLL) {
			if (fabs(g.home_vel) > 40.0) { g.home_flinging = true; kick_frames(); }
			return true;
		}
		if (tk == TK_FORM_ITEM) {
			if (cancel || g.moved) {
				g.form_press_idx = -1;
				g.layer_dirty = true;
				zmc_present();
				return true;
			}
			zmc_haptic("tap");
			if (g.hit_arg == 3) {
				struct form_layout fl = compute_form_layout();
				g.form_press_idx = -1;
				g.name_focused = true;
				g.name_replace_on_type = false;
				g.caret_on = true;
				g.caret_ms = zmc_now_ms();
				zmc_keyboard(true);
				zmc_osk_box((int)(fl.name_y + FORM_LABEL_H + FORM_BOX_H - g.form_scroll + 12.0));
				g.layer_dirty = true;
				kick_frames();
			} else {
				/* Keep WP 8.1 accent+tilt briefly visible if tap was faster than FORM_PRESS_MS */
				uint32_t now = zmc_now_ms();
				g.form_pending_nav = g.hit_arg;
				if (now - g.form_press_ms >= FORM_PRESS_MS) {
					launch_form_pending();
				} else {
					g.form_pending_ms = g.form_press_ms;
				}
				g.layer_dirty = true;
				kick_frames();
			}
			return true;
		}
		if (tk == TK_PICKER_ITEM && !cancel && g.hit_arg >= 0 && g.hit_arg < ZTA_N_SNOOZE) {
			g.draft.snooze_min = ZTA_SNOOZE_MINS[g.hit_arg];
			zmc_haptic("tap");
			set_picker_open(false);
			kick_frames();
			return true;
		}
		if (tk == TK_WHEEL && g.wheel_active >= 0) {
			struct wheel_col *wc = &g.wheel[g.wheel_active];
			double tile, cy, x0;
			wheel_geom(w, h, &tile, &cy, &x0);
			double stride = tile + WHEEL_GAP;
			double rest_y = cy - tile * 0.5;
			if (!g.wheel_moved) {
				/* Tapping a tile in the strip snaps directly to it */
				int delta = (int)round((g.wheel_down_y - (rest_y + tile * 0.5)) / stride);
				double target = floor(wc->offset + 0.5) + delta;
				if (!wc->loop) target = clampd(target, 0.0, (double)(wc->count - 1));
				wc->settle_from = wc->offset;
				wc->settle_to = target;
				wc->settle_start = zmc_now_ms() ? zmc_now_ms() : 1;
				wc->settling = true;
			} else if (fabs(wc->vel) > 1.2) {
				wc->vel = clampd(wc->vel, -18.0, 18.0);
				wc->flinging = true;
			} else {
				double target = floor(wc->offset + 0.5);
				if (!wc->loop) target = clampd(target, 0.0, (double)(wc->count - 1));
				wc->settle_from = wc->offset;
				wc->settle_to = target;
				wc->settle_start = zmc_now_ms() ? zmc_now_ms() : 1;
				wc->settling = true;
			}
			g.wheel_active = -1;
			kick_frames();
			return true;
		}
		if (tk == TK_REPEAT_ROW && !cancel && !g.moved && g.hit_arg >= 0 && g.hit_arg < 7) {
			g.temp_days ^= (uint8_t)(1u << g.hit_arg);
			zmc_haptic("tick");
			g.layer_dirty = true;
			zmc_present();
			return true;
		}
		if (tk == TK_SOUND_PLAY && !cancel && !g.moved) {
			zmc_haptic("tick");
			toggle_preview(g.hit_arg);
			g.layer_dirty = true;
			zmc_present();
			return true;
		}
		if (tk == TK_SOUND_ROW && !cancel && !g.moved) {
			zmc_haptic("tap");
			stop_preview();
			if (g.hit_arg < 0) {
				snprintf(g.draft.sound, sizeof(g.draft.sound), "vibrate");
			} else if (g.hit_arg < ZTA_N_SOUNDS) {
				snprintf(g.draft.sound, sizeof(g.draft.sound), "%s", ZTA_SOUNDS[g.hit_arg].id);
			}
			navigate_to(PAGE_FORM, false);
			kick_frames();
			return true;
		}
		if ((tk == TK_SOUND_ROW || tk == TK_SOUND_PLAY) && g.moved && fabs(g.sound_vel) > 40.0) {
			g.sound_flinging = true;
			kick_frames();
		}
		return true;
	}
	return false;
}

static const struct zmc_app ZTA_APP = {
	.app_id = "ztalarms",
	.title = "Alarms",
	.caps = "ALARMS",
	.render = app_render,
	.back = app_back,
	.text = app_text,
	.overlay = app_overlay,
	.touch = app_touch,
	.resized = app_resized,
	.fixed = true,
	.overlay_above_header = true,
};

static void setup_watchers(void) {
	char cfg_dir[512];
	snprintf(cfg_dir, sizeof(cfg_dir), "%s/.config/ztmetro", zta_home_dir());
	g.cfg_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (g.cfg_inotify_fd >= 0) {
		inotify_add_watch(g.cfg_inotify_fd, cfg_dir, IN_CLOSE_WRITE | IN_MOVED_TO);
		zmc_watch_fd(g.cfg_inotify_fd, on_cfg_inotify, NULL);
	}
	char store_dir[512];
	zta_config_dir(store_dir, sizeof(store_dir));
	mkdir(store_dir, 0700);
	g.store_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (g.store_inotify_fd >= 0) {
		inotify_add_watch(g.store_inotify_fd, store_dir, IN_CLOSE_WRITE | IN_MOVED_TO);
		zmc_watch_fd(g.store_inotify_fd, on_store_inotify, NULL);
	}
}

int main(int argc, char **argv) {
	signal(SIGPIPE, SIG_IGN);
	memset(&g, 0, sizeof(g));
	g.preview_idx = -1;
	g.preview_pid = -1;
	g.drag_toggle_idx = -1;
	g.anim_toggle_idx = -1;
	g.press_home_idx = -1;
	g.form_press_idx = -1;
	g.form_pending_nav = -1;
	g.wheel_active = -1;
	g.touch_id = -1;
	g.bar_shown_page = PAGE_HOME;
	g.bar_target_page = PAGE_HOME;
	g.perf = (getenv("ZTMETRO_PERFLOG") != NULL);
	g.accent = zmc_config_accent();
	if (g.accent == 0) g.accent = 0x00aba9u;

	zta_store_load(&g.store);
	zta_alarm_default(&g.draft);

	/* Headless PNG render mode for visual verification:
	 *   ztalarms --png <page> <out.png> [height] */
	if (argc >= 4 && !strcmp(argv[1], "--png")) {
		int pg = atoi(argv[2]);
		int ht = argc >= 5 ? atoi(argv[4]) : 864;
		if (pg == PAGE_TIME) init_time_wheels_from_draft();
		if (pg == PAGE_REPEATS) g.temp_days = g.draft.days;
		if (pg == PAGE_FORM) g.is_new = true;
		if (argc >= 6 && !strcmp(argv[5], "expanded")) { g.bar_open = true; g.bar_t = 1.0; }
		if (argc >= 6 && !strcmp(argv[5], "picker")) { g.picker_open = true; g.picker_t = 1.0; g.form_scroll = 95.0; }
		if (argc >= 6 && !strcmp(argv[5], "pressed")) { g.bar_pressed = BTN_ADD; }
		if (argc >= 6 && !strcmp(argv[5], "wheel")) {
			init_time_wheels_from_draft();
			g.wheel[1].value = 59; g.wheel[1].offset = 59.0;
			g.wheel[1].active = true; g.wheel[1].center_solid = false; g.wheel[1].nbr_alpha = 1.0;
			g.wheel[0].value = 7;
		}
		if (argc >= 6 && !strcmp(argv[5], "tilt")) {
			g.form_press_idx = 0; g.form_press_rx = 0.2; g.form_press_ms = zmc_now_ms() - 200;
		}
		if (argc >= 6 && !strcmp(argv[5], "checked")) { g.temp_days = ZTA_DAY_SUN | ZTA_DAY_THU; }
		if (argc >= 6 && !strcmp(argv[5], "populated")) {
			g.store.count = 1;
			g.store.items[0].id = 1;
			g.store.items[0].hour = 20;
			g.store.items[0].minute = 59;
			g.store.items[0].days = ZTA_DAY_THU | ZTA_DAY_SUN;
			g.store.items[0].enabled = true;
			g.store.items[0].snooze_min = 5;
			snprintf(g.store.items[0].name, sizeof(g.store.items[0].name), "Alarm");
			snprintf(g.store.items[0].sound, sizeof(g.store.items[0].sound), "alarm 1");
		}
		if (argc >= 6 && !strcmp(argv[5], "edit")) {
			g.is_new = false;
			g.draft.hour = 20; g.draft.minute = 59;
			g.draft.days = ZTA_DAY_THU | ZTA_DAY_SUN;
			g.draft.snooze_min = 5;
			g.bar_open = true; g.bar_t = 1.0;
		}
		return zmc_render_png(&ZTA_APP, pg, ht, argv[3]);
	}

	setup_watchers();
	g.frame_hook_active = true;
	zmc_on_frame(on_frame_step);
	int rc = zmc_run(&ZTA_APP, PAGE_HOME);
	stop_preview();
	if (g.layer_surf) cairo_surface_destroy(g.layer_surf);
	if (g.turn_from_surf) cairo_surface_destroy(g.turn_from_surf);
	if (g.turn_to_surf) cairo_surface_destroy(g.turn_to_surf);
	if (g.turn_bar_surf) cairo_surface_destroy(g.turn_bar_surf);
	if (g.bar_btn_surf) cairo_surface_destroy(g.bar_btn_surf);
	if (g.bar_dots_surf) cairo_surface_destroy(g.bar_dots_surf);
	return rc;
}
