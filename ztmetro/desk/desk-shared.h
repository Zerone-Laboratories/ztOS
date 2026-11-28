/* ztMETRO Desktop Mode: shared declarations (A mode+strip+scroll, B tiling+desktops, C status) */
#ifndef ZT_DESK_SHARED_H
#define ZT_DESK_SHARED_H

#define DESK_MAX_WS		9	/* virtual desktops (niri-style: the used ones + one empty at the bottom) */
#define DESK_MAX_COLS		16	/* app columns per desktop */
#define DESK_COL_DEFAULT	0.5f	/* a new column: half the apps' area */
#define DESK_COL_MIN		0.2f	/* of area_w */
#define DESK_DIV_THIN		3.0f	/* divider at rest, points */
#define DESK_DIV_W		CF_DIVIDER_W	/* hovered or dragged: today's size (11) */
#define DESK_DIV_HIT		10.0f	/* pointer/finger reach either side */
#define DESK_DCLICK_MS		400	/* two clicks on the divider */
#define DESK_SLIDE_MS		350	/* desktop switch */
#define DESK_SCROLL_MS		250	/* column scroll */
#define DESK_STRIP_ICON		28.0f	/* app icons in the right strip (small) */
#define DESK_STRIP_PITCH	40.0f
#define DESK_STRIP_SLANT_DEG	(-RAIL_SLANT_DEG)	/* mirrored: faces the screen's left */
#define DESK_ST_TILT_DEG	35.0f	/* status icons' lean toward the screen's right */
#define DESK_ST_TILT_MS		150
#define ST_CELLS_MAX		6	/* == ST_CELLS (checked there) */

/* the glyphs (Segoe MDL2 / Fluent Icons, same codepoints) */
#define DESK_GLYPH_FONT		"Segoe MDL2 Assets, Segoe Fluent Icons, Segoe UI Symbol"
#define DESK_GLYPH_DESKTOP	u8""	/* TVMonitor: shown while in Tablet Mode (action "DESKTOP MODE") */
#define DESK_GLYPH_TABLET	u8""	/* TabletMode: shown while in Desktop Mode (action "TABLET MODE") */

/* the status entry the shade shows data for; DESK_ENTRY_NONE = the quick actions */
enum desk_entry { DESK_ENTRY_NONE = -1, DESK_ENTRY_SIGNAL, DESK_ENTRY_TECH, DESK_ENTRY_WIFI,
	DESK_ENTRY_BT, DESK_ENTRY_BATTERY, DESK_ENTRY_CLOCK };	/* == ST_* order (7755) */

struct desk_ws {
	struct zt_toplevel *col[DESK_MAX_COLS];	/* left to right; Start is the implicit column after col[n-1] */
	float col_w[DESK_MAX_COLS];		/* fraction of area_w, DESK_COL_MIN..1 */
	float col_w_saved[DESK_MAX_COLS];	/* before a double-click went full width; 0 none */
	int n;
	int focus;				/* 0..n-1 an app column, n = Start */
	float scroll_x, scroll_x_to;		/* points, animated with animate() */
};

#endif
