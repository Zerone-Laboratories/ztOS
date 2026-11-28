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
/* motion: only the shell's own (the owner, 2026-11-28): the desktops and the
 * columns move as the cover-flow's split does, a hover turns an icon as a
 * pressed tile comes back up (Windows Phone's TiltUp, Log 10) */
#define DESK_SLIDE_MS		CF_SPLIT_MS	/* desktop switch */
#define DESK_SCROLL_MS		CF_SPLIT_MS	/* column scroll */
#define DESK_DIV_MS		CF_MODE_MS	/* the divider growing under the pointer */
#define DESK_TURN_MS		TILT_OUT_MS	/* an icon turning to face forward, or back */
#define DESK_TURN_LOG		10.0f
#define DESK_STRIP_ICON		24.0f	/* app tiles in the right strip (small) */
#define DESK_STRIP_PITCH	40.0f
/* the tunnel: the strip's glyphs and the status icons are walls of a
 * tunnel the screen looks down, each turned DESK_TUNNEL_DEG toward the
 * screen's middle (its inner edge back, its outer edge forward) and seen by
 * an eye DESK_TUNNEL_EYE in front of a point DESK_TUNNEL_VP inside it from
 * the icon's middle: a much nearer eye than the screen's own, so that a
 * small icon's edges run together toward the screen's middle as a
 * tunnel's walls do (with the eye further in, the near edge's growth
 * undoes the turn's narrowing and the icon looks flat) */
#define DESK_TUNNEL_DEG		30.0f	/* gentle (the owner, 2026-11-28: 60 was too much) */
#define DESK_TUNNEL_EYE		56.0f
#define DESK_TUNNEL_VP		4.0f
#define DESK_STRIP_SLANT_DEG	(-DESK_TUNNEL_DEG)	/* the right wall: faces the screen's left */
#define DESK_ST_TILT_DEG	DESK_TUNNEL_DEG	/* status icons: the left wall, facing the screen's right */
#define DESK_ST_TILT_MS		DESK_TURN_MS
#define ST_CELLS_MAX		6
#define DESK_APP_ZOOM		0.75	/* apps drawn this much smaller in Desktop Mode (more room) */
#define DESK_UNITS_MORE		2	/* and Start this many small tiles wider: smaller tiles */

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
