/*
 * zrn-touchguard - tell ghost touches from finger touches on a faulty
 * touchscreen, and pass only the fingers.
 *
 * Grabs the touchscreen's evdev node, makes a uinput clone of it and forwards
 * every frame minus the contacts it judges to be ghosts. The panel reports
 * only positions (no size, no pressure), so each contact is judged from what
 * a finger does and a ghost does not:
 *
 *  - a finger is never perfectly still: its coordinates change within a
 *    fraction of a second, by a unit or more. A ghost sits on the exact same
 *    unit for seconds (a frozen contact).
 *  - a finger lands somewhere new each time. Ghosts come back to the same
 *    spot, to within a fraction of a millimetre, again and again.
 *  - a finger moves smoothly. Ghosts blink (one frame, no motion), start in
 *    bursts along one row or column, or jump across the panel.
 *
 * A new contact is held, not dropped: it is forwarded, with its start point,
 * as soon as it is judged a finger (it moves like one, or it outlasts the
 * short hold and nothing marks it a ghost). Ghosts are never forwarded. A
 * held contact that later moves like a finger is let through.
 *
 * --replay FILE runs the same classifier over a raw dump of the device (a
 * byte copy of the evdev node) and prints a verdict per contact. No devices
 * are opened.
 *
 * If the daemon dies, the kernel releases the grab and the raw device works.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_SLOTS 32
#define MAX_SPOTS 32
#define MAX_DOWNS 256
#define NBITS(x) ((((x) - 1) / (8 * sizeof(unsigned long))) + 1)
#define TEST_BIT(b, a) (((a)[(b) / (8 * sizeof(unsigned long))] >> ((b) % (8 * sizeof(unsigned long)))) & 1)

/* ---- configuration ---------------------------------------------------- */

static struct {
	char device[256];
	char replay[512];
	bool dry_run;
	bool verbose;
	double hold_ms;       /* a new contact is held this long at most */
	double move_mm;       /* moving this far from its start is a finger */
	double jump_mm;       /* one frame step longer than this is not a finger */
	double stuck_ms;      /* not one coordinate change this long: stuck, cut */
	double tap_ms;        /* a contact lifted sooner than this without moving is a blink */
	double merge_ms;      /* a blink followed this soon by a contact on its spot is part of it */
	double merge_mm;      /* "on its spot" */
	double repeat_mm;     /* touch-downs this close count as the same spot */
	double window_s;      /* touch-down history */
	int repeat_n;         /* frozen touch-downs at one spot within window_s: a ghost spot */
	double spot_mm;       /* ghost spot radius */
	double spot_hold_s;   /* a ghost spot stays known this long after its last ghost */
	int line_n;           /* this many contacts starting in one frame... */
	double line_mm;       /* ...this close across... */
	double line_gap_mm;   /* ...and this far apart along: a ghost line */
	double release_mm;    /* a suspect contact that moves this far is a finger */
	double edge_mm;       /* a contact starting this close to the border is suspect */
} cfg = {
	.device = "Wacom Multitouch sensor Finger",
	.hold_ms = 50, .move_mm = 0.5, .jump_mm = 40,
	.stuck_ms = 4000, .tap_ms = 25, .merge_ms = 30, .merge_mm = 2.0,
	.repeat_mm = 0.5, .window_s = 60, .repeat_n = 4,
	.spot_mm = 1.5, .spot_hold_s = 300,
	.line_n = 3, .line_mm = 3.0, .line_gap_mm = 8.0,
	.release_mm = 3.0, .edge_mm = 1.5,
};

static volatile sig_atomic_t want_stats, want_quit;

static void logf_(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

static double now_s(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* ---- state ------------------------------------------------------------ */

enum verdict { PEND, PASS, BLOCK };

struct slot {
	int tid;              /* input tracking id, -1 = none, -2 = lifting */
	int x, y;             /* current raw position */
	bool fresh;           /* touched down in this frame */
	/* the contact */
	long serial;
	double t0, tchg;      /* touch-down, last coordinate change */
	int x0, y0, lx, ly;   /* start, last */
	int nchg;             /* frames in which it moved */
	double moved, path, step; /* max distance from start, path, longest frame step (mm) */
	double maxgap;        /* longest time without a coordinate change (ms) */
	enum verdict v;
	const char *why;      /* reason for the verdict */
	const char *suspect;  /* what makes it look like a ghost, NULL = nothing */
	double trel;          /* when it was first forwarded, 0 = not */
	bool cut;             /* forwarded, then cut as stuck */
	bool learnt;          /* its spot was learnt */
	int ax, ay;           /* where it was cut */
	/* output */
	int out_tid, ox, oy;
};

struct down { double t; int x, y; bool frozen; };
struct spot { bool used; int x, y; int hits; double last; };

static struct {
	int fd, ufd;
	int nslots, cur;
	int xmax, ymax;
	double ux, uy;        /* units per mm */
	struct slot s[MAX_SLOTS];
	int next_tid;
	struct down downs[MAX_DOWNS];
	int ndown;
	struct spot spots[MAX_SPOTS];
	unsigned long keybits[NBITS(KEY_CNT)];
	int last_count;
	bool replay;
	/* stats */
	long contacts, passed, blocked, cut, spots_learned, lines, merged;
	double lat_sum, lat_max; long lat_n, lat_over;
} d;

static double dist_mm(int x1, int y1, int x2, int y2) {
	double dx = (x1 - x2) / d.ux, dy = (y1 - y2) / d.uy;
	return sqrt(dx * dx + dy * dy);
}

/* ---- ghost memory ----------------------------------------------------- */

static int spot_at(int x, int y, double t) {
	for (int i = 0; i < MAX_SPOTS; i++) {
		struct spot *p = &d.spots[i];
		if (p->used && p->last > t - cfg.spot_hold_s && dist_mm(x, y, p->x, p->y) <= cfg.spot_mm) return i;
	}
	return -1;
}

static void learn_spot(int x, int y, double t, const char *what) {
	int i = spot_at(x, y, t);
	if (i < 0) {
		i = 0;
		for (int j = 0; j < MAX_SPOTS; j++) {
			if (!d.spots[j].used) { i = j; break; }
			if (d.spots[j].last < d.spots[i].last) i = j;
		}
		d.spots[i] = (struct spot){ .used = true, .x = x, .y = y };
		d.spots_learned++;
		logf_("ghost spot at (%.1f,%.1f) mm (%s)", x / d.ux, y / d.uy, what);
	}
	d.spots[i].hits++;
	d.spots[i].last = t;
}

/* frozen touch-downs near (x,y) in the window */
static int frozen_downs_near(int x, int y, double t) {
	int n = 0;
	for (int i = 0; i < d.ndown; i++) {
		struct down *p = &d.downs[i];
		if (p->frozen && p->t >= t - cfg.window_s && dist_mm(x, y, p->x, p->y) <= cfg.repeat_mm) n++;
	}
	return n;
}

static void add_down(struct slot *s, bool frozen) {
	if (d.ndown == MAX_DOWNS) {
		memmove(d.downs, d.downs + 1, sizeof(d.downs[0]) * (MAX_DOWNS - 1));
		d.ndown--;
	}
	d.downs[d.ndown++] = (struct down){ s->t0, s->x0, s->y0, frozen };
}

/* ---- output ----------------------------------------------------------- */

static void emit(int type, int code, int value) {
	struct input_event ev = { .type = type, .code = code, .value = value };
	if (d.ufd >= 0 && write(d.ufd, &ev, sizeof(ev)) < 0) logf_("uinput write: %s", strerror(errno));
}

static bool shown(struct slot *s) { return s->tid >= 0 && s->v == PASS && !s->cut; }

static void sync_out(void) {
	if (d.ufd < 0) return;
	int count = 0, first = -1;
	bool any = false;
	for (int i = 0; i < d.nslots; i++) {
		struct slot *s = &d.s[i];
		bool show = shown(s);
		if (show) { count++; if (first < 0) first = i; }
		if (show && s->out_tid < 0) {
			s->out_tid = d.next_tid++ & 0xffff;
			emit(EV_ABS, ABS_MT_SLOT, i);
			emit(EV_ABS, ABS_MT_TRACKING_ID, s->out_tid);
			emit(EV_ABS, ABS_MT_POSITION_X, s->ox = s->x);
			emit(EV_ABS, ABS_MT_POSITION_Y, s->oy = s->y);
			any = true;
		} else if (!show && s->out_tid >= 0) {
			s->out_tid = -1;
			emit(EV_ABS, ABS_MT_SLOT, i);
			emit(EV_ABS, ABS_MT_TRACKING_ID, -1);
			any = true;
		} else if (show && (s->x != s->ox || s->y != s->oy)) {
			emit(EV_ABS, ABS_MT_SLOT, i);
			if (s->x != s->ox) emit(EV_ABS, ABS_MT_POSITION_X, s->ox = s->x);
			if (s->y != s->oy) emit(EV_ABS, ABS_MT_POSITION_Y, s->oy = s->y);
			any = true;
		}
	}
	if (count != d.last_count) {
		static const int tools[] = { BTN_TOOL_FINGER, BTN_TOOL_DOUBLETAP, BTN_TOOL_TRIPLETAP,
			BTN_TOOL_QUADTAP, BTN_TOOL_QUINTTAP };
		if ((count > 0) != (d.last_count > 0)) emit(EV_KEY, BTN_TOUCH, count > 0);
		for (int k = 0; k < 5; k++) {
			if (!TEST_BIT(tools[k], d.keybits)) continue;
			int was = d.last_count == k + 1 || (k == 4 && d.last_count > 5);
			int is = count == k + 1 || (k == 4 && count > 5);
			if (was != is) emit(EV_KEY, tools[k], is);
		}
		d.last_count = count;
		any = true;
	}
	if (first >= 0) {
		emit(EV_ABS, ABS_X, d.s[first].x);
		emit(EV_ABS, ABS_Y, d.s[first].y);
	}
	if (any || first >= 0) emit(EV_SYN, SYN_REPORT, 0);
}

/* forward a held contact from where it started, then to where it is now */
static void release(struct slot *s, double t, const char *why) {
	s->v = PASS;
	s->why = why;
	s->trel = t;
	d.passed++;
	double lat = (t - s->t0) * 1000;
	d.lat_sum += lat; d.lat_n++;
	if (lat > d.lat_max) d.lat_max = lat;
	if (lat > cfg.hold_ms + 1) d.lat_over++;
	if (d.ufd >= 0 && (s->x != s->x0 || s->y != s->y0)) {
		int x = s->x, y = s->y;
		s->x = s->x0; s->y = s->y0;
		sync_out();
		s->x = x; s->y = y;
	}
	if (cfg.verbose && !d.replay) logf_("finger (%s) at (%.1f,%.1f) mm, %.0f ms late",
		why, s->x0 / d.ux, s->y0 / d.uy, lat);
}

static void block(struct slot *s, const char *why) {
	s->v = BLOCK;
	s->why = why;
}

/* ---- the classifier ----------------------------------------------------- */

/* A motionless contact lifted within tap-ms is often the first half of a
 * finger's touch-down that the panel split in two: the second half lands
 * on the same spot a few ms later. It is kept back for merge-ms; if a
 * contact lands there, it is that finger and the blink is dropped, if not,
 * it was a quick tap and goes out as one. */
#define MAX_BLINKS 4
static struct blink { bool used; struct slot s; double t1; } blinks[MAX_BLINKS];

static void print_contact(struct slot *s, double t, const char *final);

static void contact_begin(struct slot *s, double t) {
	static long serial;
	d.contacts++;
	s->serial = ++serial;
	s->t0 = s->tchg = t;
	s->x0 = s->lx = s->x;
	s->y0 = s->ly = s->y;
	s->nchg = 0;
	s->moved = s->path = s->step = s->maxgap = 0;
	s->v = PEND;
	s->why = NULL;
	s->suspect = NULL;
	s->trel = 0;
	s->cut = false;
	s->learnt = false;
	for (int i = 0; i < MAX_BLINKS; i++) {
		struct blink *b = &blinks[i];
		if (b->used && t - b->t1 <= cfg.merge_ms / 1000 + 1e-5 &&
		    dist_mm(s->x, s->y, b->s.x0, b->s.y0) <= cfg.merge_mm) {
			b->used = false;
			d.merged++;
			b->s.why = "split";
			if (d.replay) print_contact(&b->s, b->t1, "merged");
		}
	}
	if (spot_at(s->x, s->y, t) >= 0) s->suspect = "ghost spot";
	else if (frozen_downs_near(s->x, s->y, t) + 1 >= cfg.repeat_n) s->suspect = "repeat spot";
	else if (s->x < cfg.edge_mm * d.ux || s->y < cfg.edge_mm * d.uy ||
	         s->x > d.xmax - cfg.edge_mm * d.ux || s->y > d.ymax - cfg.edge_mm * d.uy)
		s->suspect = "edge";   /* the panel's stuck ghosts sit on its border; edge swipes move off it */
}

/* three or more contacts touching down in one frame on one row or column:
 * the panel's ghost lines. Two fingers in line are common (a two-finger
 * swipe), so a pair alone is never suspect. */
static void line_burst(const int *fresh, int nf, double t) {
	if (nf < cfg.line_n) return;
	for (int a = 0; a < nf; a++) {
		struct slot *p = &d.s[fresh[a]];
		int ncol = 1, nrow = 1;
		for (int b = 0; b < nf; b++) {
			if (b == a) continue;
			struct slot *q = &d.s[fresh[b]];
			double dx = fabs((p->x - q->x) / d.ux), dy = fabs((p->y - q->y) / d.uy);
			if (dx < cfg.line_mm && dy > cfg.line_gap_mm) ncol++;
			if (dy < cfg.line_mm && dx > cfg.line_gap_mm) nrow++;
		}
		if (ncol >= cfg.line_n || nrow >= cfg.line_n) {
			if (!p->suspect) p->suspect = "ghost line";
			d.lines++;
		}
	}
}

/* a coordinate update within a frame */
static void contact_moved(struct slot *s, double t) {
	if (s->x == s->lx && s->y == s->ly) return;
	double st = dist_mm(s->x, s->y, s->lx, s->ly);
	double gap = (t - s->tchg) * 1000;
	if (gap > s->maxgap) s->maxgap = gap;
	s->nchg++;
	s->path += st;
	if (st > s->step) s->step = st;
	double m = dist_mm(s->x, s->y, s->x0, s->y0);
	if (m > s->moved) s->moved = m;
	s->lx = s->x; s->ly = s->y;
	s->tchg = t;
	if (s->v == PEND && st > cfg.jump_mm) {
		/* a held contact jumping further in one frame than a finger moves */
		block(s, "jump");
		return;
	}
	/* on a ghost spot a finger must move clearly; on the border any move will do */
	const char *w = s->v == PEND ? s->suspect : s->why;
	double need = w && strcmp(w, "edge") ? cfg.release_mm : cfg.move_mm;
	bool live = s->moved >= need || (w && !strcmp(w, "edge") && s->nchg >= 2);
	if (s->v == PEND && live) release(s, t, "moved");
	else if (s->v == BLOCK && strcmp(s->why, "jump") && live) release(s, t, "moved");
	else if (s->cut && dist_mm(s->x, s->y, s->ax, s->ay) >= cfg.release_mm) {
		s->cut = false;   /* a stuck contact that moves off is a finger after all */
		s->why = "moved off";
	}
}

/* time-based decisions; returns the next time this slot needs a look */
static double contact_tick(struct slot *s, double t) {
	if (s->tid < 0) return 1e300;
	/* deadlines are computed from the same times: allow for rounding */
	double age = (t - s->t0) * 1000 + 0.01, still = (t - s->tchg) * 1000 + 0.01;
	if (s->v == PEND) {
		if (age < cfg.hold_ms) return s->t0 + cfg.hold_ms / 1000;
		if (s->suspect) block(s, s->suspect);
		else release(s, s->t0 + cfg.hold_ms / 1000, "lasted");
	}
	if (s->cut || (s->v == BLOCK && s->learnt)) return 1e300;
	if (still < cfg.stuck_ms) return s->tchg + cfg.stuck_ms / 1000;
	/* not one coordinate change in stuck-ms: no finger holds that still */
	learn_spot(s->lx, s->ly, t, "stuck");
	s->learnt = true;
	if (s->v == PASS) {
		s->cut = true;
		s->ax = s->lx; s->ay = s->ly;
		d.cut++;
		s->why = "stuck";
		if (!d.replay) logf_("%scut stuck contact at (%.1f,%.1f) mm after %.1f s still",
			cfg.dry_run ? "[dry-run] " : "", s->lx / d.ux, s->ly / d.uy, still / 1000);
	}
	return 1e300;
}

/* send a quick tap that is already over: down in one frame, up in the next */
static void emit_tap(struct slot *b) {
	if (d.ufd < 0) return;
	for (int i = 0; i < d.nslots; i++) {
		struct slot *s = &d.s[i];
		if (s->tid != -1 || s->out_tid >= 0) continue;
		struct slot keep = *s;
		s->tid = 0; s->v = PASS; s->cut = false;
		s->x = b->x0; s->y = b->y0;
		sync_out();
		s->tid = -1;
		sync_out();
		*s = keep;
		return;
	}
}

static void blink_due(struct blink *b, double t) {
	b->used = false;
	release(&b->s, b->t1 + cfg.merge_ms / 1000, "quick-tap");
	emit_tap(&b->s);
	add_down(&b->s, true);
	if (d.replay) print_contact(&b->s, b->t1, "finger");
}

static void contact_end(struct slot *s, double t) {
	double dur = (t - s->t0) * 1000;
	bool frozen = s->nchg == 0;
	const char *final;
	if (s->v == PEND) {
		/* lifted before it was judged */
		if (s->suspect) { block(s, s->suspect); final = "ghost"; }
		else if (frozen && dur < cfg.tap_ms) {
			for (int i = 0; i < MAX_BLINKS; i++) {
				if (blinks[i].used) continue;
				blinks[i] = (struct blink){ true, *s, t };
				return;
			}
			release(s, t, "tap"); final = "finger";
		} else { release(s, t, "tap"); final = "finger"; }
	} else if (s->v == BLOCK) final = "ghost";
	else final = s->cut ? "cut" : "finger";
	if (frozen && s->v != PASS && !s->learnt &&
	    frozen_downs_near(s->x0, s->y0, t) + 1 >= cfg.repeat_n)
		learn_spot(s->x0, s->y0, t, "frozen again and again");
	if (s->v == BLOCK) d.blocked++;
	add_down(s, frozen);
	if (d.replay) print_contact(s, t, final);
	else if (cfg.verbose && strcmp(final, "finger"))
		logf_("%s (%s) at (%.1f,%.1f) mm, %.0f ms, moved %.1f mm",
			final, s->why ? s->why : "-", s->x0 / d.ux, s->y0 / d.uy, dur, s->moved);
}

/* the contact in this slot has lifted (or its slot is reused) */
static void end_slot(struct slot *s, double t) {
	s->tid = 0;
	contact_end(s, t);
	/* a tap judged at its lift: its down goes out now, its lift next */
	if (s->v == PASS && !s->cut && s->out_tid < 0) sync_out();
	s->tid = -1;
	if (s->out_tid >= 0) sync_out();
}

/* ---- event processing (live and replay) ------------------------------- */

static double next_tick = 1e300;

static void tick_all(double t) {
	next_tick = 1e300;
	for (int k = 0; k < d.nslots; k++) {
		double n = contact_tick(&d.s[k], t);
		if (n < next_tick) next_tick = n;
	}
	for (int i = 0; i < MAX_BLINKS; i++) {
		struct blink *b = &blinks[i];
		if (!b->used) continue;
		double due = b->t1 + cfg.merge_ms / 1000;
		if (due <= t + 1e-5) blink_due(b, t);
		else if (due < next_tick) next_tick = due;
	}
	sync_out();
}

static void on_event(const struct input_event *e, double t) {
	if (e->type == EV_ABS) {
		struct slot *s = &d.s[d.cur];
		switch (e->code) {
		case ABS_MT_SLOT:
			d.cur = e->value >= 0 && e->value < d.nslots ? e->value : 0;
			break;
		case ABS_MT_TRACKING_ID:
			if (e->value >= 0) {
				if (s->tid == -2 || s->tid >= 0) end_slot(s, t);
				s->tid = e->value; s->fresh = true;
			} else if (s->tid >= 0) s->tid = -2;
			break;
		case ABS_MT_POSITION_X: s->x = e->value; break;
		case ABS_MT_POSITION_Y: s->y = e->value; break;
		}
	} else if (e->type == EV_KEY && !(e->code == BTN_TOUCH || (e->code >= BTN_TOOL_FINGER &&
		e->code <= BTN_TOOL_QUADTAP) || e->code == BTN_TOOL_QUINTTAP)) {
		emit(EV_KEY, e->code, e->value);
	} else if (e->type == EV_SYN && e->code == SYN_REPORT) {
		int fresh[MAX_SLOTS], nf = 0;
		for (int k = 0; k < d.nslots; k++) {
			struct slot *s = &d.s[k];
			if (s->fresh) { s->fresh = false; contact_begin(s, t); fresh[nf++] = k; }
		}
		line_burst(fresh, nf, t);
		for (int k = 0; k < d.nslots; k++) {
			struct slot *s = &d.s[k];
			if (s->tid >= 0) contact_moved(s, t);
		}
		tick_all(t);
		for (int k = 0; k < d.nslots; k++) {
			struct slot *s = &d.s[k];
			if (s->tid == -2) end_slot(s, t);
		}
		sync_out();
	} else if (e->type == EV_SYN && e->code == SYN_DROPPED) {
		logf_("SYN_DROPPED: lifting all contacts");
		for (int k = 0; k < d.nslots; k++) {
			if (d.s[k].tid >= 0) end_slot(&d.s[k], t);
		}
		sync_out();
	}
}

static void reset_state(void) {
	d.cur = 0;
	for (int i = 0; i < MAX_SLOTS; i++) d.s[i] = (struct slot){ .tid = -1, .out_tid = -1 };
	d.last_count = 0;
	next_tick = 1e300;
}

static void stats(void) {
	logf_("stats: contacts %ld, fingers %ld, ghosts %ld, cut %ld, split blinks merged %ld, ghost spots %ld, ghost lines %ld; "
		"held fingers %.1f ms on average, %.0f ms at most, %ld over %.0f ms",
		d.contacts, d.passed, d.blocked, d.cut, d.merged, d.spots_learned, d.lines,
		d.lat_n ? d.lat_sum / d.lat_n : 0, d.lat_max, d.lat_over, cfg.hold_ms);
}

/* ---- replay ----------------------------------------------------------- */

static void print_contact(struct slot *s, double t, const char *final) {
	double dur = (t - s->t0) * 1000;
	time_t w = (time_t)s->t0;
	struct tm tm;
	localtime_r(&w, &tm);
	char late[16] = "-";
	if (s->trel > 0) snprintf(late, sizeof(late), "%.0f", (s->trel - s->t0) * 1000);
	printf("%02d:%02d:%02d.%03d #%-5ld %-6s %-12s dur %6.0f ms at (%5.1f,%5.1f) mm moved %5.1f path %6.1f "
		"step %4.1f changes %4d maxgap %5.0f late %s\n",
		tm.tm_hour, tm.tm_min, tm.tm_sec, (int)((s->t0 - floor(s->t0)) * 1000), s->serial,
		final, s->why ? s->why : "-", dur, s->x0 / d.ux, s->y0 / d.uy, s->moved, s->path,
		s->step, s->nchg, s->maxgap, late);
}

static int run_replay(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) { fprintf(stderr, "%s: %s\n", path, strerror(errno)); return 1; }
	d.replay = true;
	d.ufd = -1;
	d.nslots = 10;
	d.xmax = 11752; d.ymax = 6608;
	d.ux = 11752 / 294.0; d.uy = 6608 / 165.0;
	reset_state();
	struct { int64_t sec, usec; uint16_t type, code; int32_t value; } raw;
	while (fread(&raw, sizeof(raw), 1, f) == 1) {
		double t = raw.sec + raw.usec / 1e6;
		while (next_tick <= t) tick_all(next_tick);
		struct input_event e = { .type = raw.type, .code = raw.code, .value = raw.value };
		on_event(&e, t);
	}
	fclose(f);
	stats();
	return 0;
}

/* ---- uinput / device -------------------------------------------------- */

static int make_uinput(int fd, const char *name, struct input_id *id) {
	int u = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (u < 0) { logf_("open /dev/uinput: %s", strerror(errno)); return -1; }
	unsigned long ev[NBITS(EV_CNT)] = {0}, bits[NBITS(KEY_CNT)];
	ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev);
	for (int t = 0; t < EV_CNT; t++) {
		if (!TEST_BIT(t, ev) || t == EV_SYN) continue;
		ioctl(u, UI_SET_EVBIT, t);
		int max = t == EV_KEY ? KEY_MAX : t == EV_ABS ? ABS_MAX : t == EV_MSC ? MSC_MAX :
			t == EV_REL ? REL_MAX : t == EV_SW ? SW_MAX : t == EV_LED ? LED_MAX : 0;
		int req = t == EV_KEY ? UI_SET_KEYBIT : t == EV_ABS ? UI_SET_ABSBIT : t == EV_MSC ? UI_SET_MSCBIT :
			t == EV_REL ? UI_SET_RELBIT : t == EV_SW ? UI_SET_SWBIT : t == EV_LED ? UI_SET_LEDBIT : 0;
		if (!req) continue;
		memset(bits, 0, sizeof(bits));
		ioctl(fd, EVIOCGBIT(t, sizeof(bits)), bits);
		for (int c = 0; c <= max; c++) {
			if (!TEST_BIT(c, bits)) continue;
			ioctl(u, req, c);
			if (t == EV_ABS) {
				struct uinput_abs_setup a = { .code = c };
				ioctl(fd, EVIOCGABS(c), &a.absinfo);
				a.absinfo.value = 0;
				ioctl(u, UI_ABS_SETUP, &a);
			}
		}
	}
	unsigned long props[NBITS(INPUT_PROP_CNT)] = {0};
	ioctl(fd, EVIOCGPROP(sizeof(props)), props);
	for (int p = 0; p < INPUT_PROP_CNT; p++) {
		if (TEST_BIT(p, props)) ioctl(u, UI_SET_PROPBIT, p);
	}
	struct uinput_setup us = { .id = *id };
	us.id.bustype = BUS_VIRTUAL;
	snprintf(us.name, sizeof(us.name), "%s (zrn-touchguard)", name);
	if (ioctl(u, UI_DEV_SETUP, &us) < 0 || ioctl(u, UI_DEV_CREATE) < 0) {
		logf_("uinput create: %s", strerror(errno));
		close(u);
		return -1;
	}
	return u;
}

static int open_device(char *name, size_t nlen) {
	DIR *dir = opendir("/dev/input");
	struct dirent *e;
	int fd = -1;
	while (dir && (e = readdir(dir))) {
		if (strncmp(e->d_name, "event", 5)) continue;
		char p[300];
		snprintf(p, sizeof(p), "/dev/input/%s", e->d_name);
		int f = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (f < 0) continue;
		char n[256] = "";
		ioctl(f, EVIOCGNAME(sizeof(n)), n);
		if (strcmp(n, cfg.device) == 0) {
			fd = f;
			snprintf(name, nlen, "%s", n);
			logf_("found \"%s\" at %s", n, p);
			break;
		}
		close(f);
	}
	if (dir) closedir(dir);
	return fd;
}

static void on_signal(int sig) {
	if (sig == SIGUSR1) want_stats = 1;
	else want_quit = 1;
}

/* one session with the device; returns when it goes away or on quit */
static void run_device(int fd, const char *name) {
	struct input_id id;
	struct input_absinfo ai;
	ioctl(fd, EVIOCGID, &id);
	int clk = CLOCK_MONOTONIC;
	ioctl(fd, EVIOCSCLOCKID, &clk);
	memset(d.keybits, 0, sizeof(d.keybits));
	ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(d.keybits)), d.keybits);
	d.nslots = 1;
	if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &ai) == 0) d.nslots = ai.maximum + 1;
	if (d.nslots > MAX_SLOTS) d.nslots = MAX_SLOTS;
	ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai);
	d.xmax = ai.maximum; d.ux = ai.resolution > 0 ? ai.resolution : 40;
	ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai);
	d.ymax = ai.maximum; d.uy = ai.resolution > 0 ? ai.resolution : 40;
	reset_state();
	d.ufd = -1;

	if (!cfg.dry_run) {
		d.ufd = make_uinput(fd, name, &id);
		if (d.ufd < 0) return;
		if (ioctl(fd, EVIOCGRAB, 1) < 0) {
			logf_("grab: %s", strerror(errno));
			close(d.ufd); d.ufd = -1;
			return;
		}
	}
	logf_("%s: %d slots, %dx%d (%.0fx%.0f mm)%s", name, d.nslots, d.xmax, d.ymax,
		d.xmax / d.ux, d.ymax / d.uy, cfg.dry_run ? ", dry run (not grabbed)" : ", grabbed");

	while (!want_quit) {
		if (want_stats) { want_stats = 0; stats(); }
		struct pollfd pf = { .fd = fd, .events = POLLIN };
		double t = now_s();
		int wait = 1000;
		if (next_tick < 1e299) {
			double ms = (next_tick - t) * 1000;
			wait = ms <= 0 ? 0 : ms < 1000 ? (int)ceil(ms) : 1000;
		}
		int r = poll(&pf, 1, wait);
		if (r < 0 && errno != EINTR) break;
		if (r > 0) {
			if (pf.revents & (POLLERR | POLLHUP | POLLNVAL)) { logf_("device gone"); break; }
			struct input_event ev[64];
			ssize_t n = read(fd, ev, sizeof(ev));
			if (n < 0) {
				if (errno == EAGAIN || errno == EINTR) continue;
				logf_("read: %s", strerror(errno));
				break;
			}
			for (size_t i = 0; i < n / sizeof(ev[0]); i++) {
				double te = ev[i].input_event_sec + ev[i].input_event_usec / 1e6;
				while (next_tick <= te) tick_all(next_tick);
				on_event(&ev[i], te);
			}
		}
		t = now_s();
		if (next_tick <= t) tick_all(t);
	}
	for (int k = 0; k < d.nslots; k++) d.s[k].tid = -1;
	sync_out();
	if (!cfg.dry_run) ioctl(fd, EVIOCGRAB, 0);
	if (d.ufd >= 0) { ioctl(d.ufd, UI_DEV_DESTROY); close(d.ufd); d.ufd = -1; }
}

/* ---- options ---------------------------------------------------------- */

static struct opt { const char *name; char kind; void *p; const char *help; } opts[] = {
	{ "device", 's', cfg.device, "touchscreen evdev name" },
	{ "replay", 's', cfg.replay, "run the classifier over a raw dump of the device and print verdicts" },
	{ "dry-run", 'b', &cfg.dry_run, "do not grab, only log decisions" },
	{ "verbose", 'b', &cfg.verbose, "log every ghost and release" },
	{ "hold-ms", 'd', &cfg.hold_ms, "a new contact is held this long at most" },
	{ "move-mm", 'd', &cfg.move_mm, "a held contact moving this far is a finger" },
	{ "jump-mm", 'd', &cfg.jump_mm, "a step this long in one frame is a ghost" },
	{ "stuck-ms", 'd', &cfg.stuck_ms, "not one coordinate change this long: stuck, cut, its spot learnt" },
	{ "tap-ms", 'd', &cfg.tap_ms, "a motionless contact shorter than this is a blink" },
	{ "merge-ms", 'd', &cfg.merge_ms, "a blink followed this soon by a contact on its spot is part of it" },
	{ "merge-mm", 'd', &cfg.merge_mm, "how close that contact must land" },
	{ "repeat-mm", 'd', &cfg.repeat_mm, "frozen touch-downs this close are the same spot" },
	{ "window-s", 'd', &cfg.window_s, "touch-down history" },
	{ "repeat-n", 'i', &cfg.repeat_n, "frozen touch-downs at one spot within window-s: a ghost spot" },
	{ "spot-mm", 'd', &cfg.spot_mm, "ghost spot radius" },
	{ "spot-hold-s", 'd', &cfg.spot_hold_s, "a ghost spot is forgotten this long after its last ghost" },
	{ "line-n", 'i', &cfg.line_n, "contacts starting in one frame along a row or column: a ghost line" },
	{ "line-mm", 'd', &cfg.line_mm, "contacts starting together this close across form a ghost line" },
	{ "line-gap-mm", 'd', &cfg.line_gap_mm, "and at least this far apart along it" },
	{ "edge-mm", 'd', &cfg.edge_mm, "a contact starting this close to the border must move to count" },
	{ "release-mm", 'd', &cfg.release_mm, "a suspect contact moving this far is a finger" },
};

static bool set_opt(const char *k, const char *v) {
	for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); i++) {
		if (strcmp(opts[i].name, k)) continue;
		switch (opts[i].kind) {
		case 's': snprintf(opts[i].p, opts[i].p == cfg.replay ? sizeof(cfg.replay) : sizeof(cfg.device), "%s", v ? v : ""); break;
		case 'b': *(bool *)opts[i].p = !v || !*v || strchr("1yYtT", v[0]); break;
		case 'd': if (!v) return false; *(double *)opts[i].p = atof(v); break;
		case 'i': if (!v) return false; *(int *)opts[i].p = atoi(v); break;
		}
		return true;
	}
	return false;
}

static void load_conf(const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return;
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		char *s = line + strspn(line, " \t");
		s[strcspn(s, "#\n")] = 0;
		if (!*s) continue;
		char *eq = strchr(s, '=');
		if (eq) *eq++ = 0;
		char *end = s + strlen(s);
		while (end > s && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
		if (eq) { eq += strspn(eq, " \t"); end = eq + strlen(eq);
			while (end > eq && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0; }
		if (!set_opt(s, eq)) logf_("%s: unknown option %s", path, s);
	}
	fclose(f);
}

int main(int argc, char **argv) {
	const char *conf = "/etc/zrn-touchguard.conf";
	for (int i = 1; i < argc; i++) {
		if (!strncmp(argv[i], "--config=", 9)) conf = argv[i] + 9;
	}
	load_conf(conf);
	for (int i = 1; i < argc; i++) {
		char *a = argv[i];
		if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			printf("usage: zrn-touchguard [--config=FILE] [--opt[=value]...]\n"
				"SIGUSR1 dumps stats. Options (also key=value in %s):\n", conf);
			for (size_t k = 0; k < sizeof(opts) / sizeof(opts[0]); k++)
				printf("  --%-14s %s\n", opts[k].name, opts[k].help);
			return 0;
		}
		if (!strncmp(a, "--config=", 9)) continue;
		if (strncmp(a, "--", 2)) { fprintf(stderr, "bad argument %s\n", a); return 2; }
		char *k = a + 2, *v = strchr(k, '=');
		if (v) *v++ = 0;
		else if (i + 1 < argc && strncmp(argv[i + 1], "--", 2) &&
			strcmp(k, "dry-run") && strcmp(k, "verbose")) v = argv[++i];
		if (!set_opt(k, v)) { fprintf(stderr, "unknown option --%s\n", k); return 2; }
	}
	if (cfg.replay[0]) return run_replay(cfg.replay);

	struct sigaction sa = { .sa_handler = on_signal };
	sigaction(SIGUSR1, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	bool said = false;
	while (!want_quit) {
		char name[256];
		int fd = open_device(name, sizeof(name));
		if (fd < 0) {
			if (!said) logf_("waiting for \"%s\"", cfg.device);
			said = true;
			sleep(1);
			continue;
		}
		said = false;
		run_device(fd, name);
		close(fd);
		if (!want_quit) sleep(1);
	}
	stats();
	return 0;
}
