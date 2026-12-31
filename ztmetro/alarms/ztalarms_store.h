// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Shared alarm data model, atomic JSON persistence, sound catalog, and
 * scheduling math for ztalarms and ztalarmsd.
 */
#ifndef ZTALARMS_STORE_H
#define ZTALARMS_STORE_H

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ZTA_MAX_ALARMS 64
#define ZTA_NAME_MAX   64
#define ZTA_SOUND_MAX  64

#define ZTA_DAY_SUN (1u << 0)
#define ZTA_DAY_MON (1u << 1)
#define ZTA_DAY_TUE (1u << 2)
#define ZTA_DAY_WED (1u << 3)
#define ZTA_DAY_THU (1u << 4)
#define ZTA_DAY_FRI (1u << 5)
#define ZTA_DAY_SAT (1u << 6)
#define ZTA_DAY_ALL 0x7Fu

#define ZTA_SOUNDS_DIR "/usr/local/share/sounds/ztos/alarm"

struct zta_sound {
	const char *id;
	const char *label;
	const char *file;
};

static const struct zta_sound ZTA_SOUNDS[] = {
	{ "alarm 1", "alarm 1", "alarm 1.wav" },
	{ "alarm 2", "alarm 2", "alarm 2.wav" },
	{ "alarm 3", "alarm 3", "alarm 3.wav" },
	{ "alarm 4", "alarm 4", "alarm 4.wav" },
	{ "alarm 5", "alarm 5", "alarm 5.wav" },
	{ "alarm 6", "alarm 6", "alarm 6.wav" },
	{ "Pure",    "Pure",    "Pure.wav" },
	{ "Silk",    "Silk",    "Silk.wav" },
};
#define ZTA_N_SOUNDS ((int)(sizeof(ZTA_SOUNDS) / sizeof(ZTA_SOUNDS[0])))

static const int ZTA_SNOOZE_MINS[] = { 5, 10, 20, 30, 60 };
static const char *const ZTA_SNOOZE_LABELS[] = {
	"5 minutes", "10 minutes", "20 minutes", "30 minutes", "1 hour"
};
#define ZTA_N_SNOOZE ((int)(sizeof(ZTA_SNOOZE_MINS) / sizeof(ZTA_SNOOZE_MINS[0])))

static const char *const ZTA_DAY_NAMES[7] = {
	"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
};
static const char *const ZTA_DAY_ABBR[7] = {
	"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
};

struct zta_alarm {
	uint32_t id;
	int hour;          /* 0..23 */
	int minute;        /* 0..59 */
	uint8_t days;      /* bitmask ZTA_DAY_SUN..ZTA_DAY_SAT; 0 = only once */
	bool enabled;
	int snooze_min;    /* 5, 10, 20, 30, 60 */
	char sound[ZTA_SOUND_MAX]; /* "vibrate" or ZTA_SOUNDS[i].id */
	char name[ZTA_NAME_MAX];
	int64_t snooze_until; /* unix epoch seconds; 0 = not snoozed */
};

struct zta_store {
	struct zta_alarm items[ZTA_MAX_ALARMS];
	int count;
	uint32_t next_id;
};

static inline const char *zta_home_dir(void) {
	const char *h = getenv("HOME");
	if (h && h[0]) return h;
	struct passwd *pw = getpwuid(getuid());
	return (pw && pw->pw_dir && pw->pw_dir[0]) ? pw->pw_dir : "/tmp";
}

static inline const char *zta_runtime_dir(void) {
	static char fallback[64];
	const char *r = getenv("XDG_RUNTIME_DIR");
	if (r && r[0]) return r;
	snprintf(fallback, sizeof(fallback), "/run/user/%u", (unsigned)getuid());
	return fallback;
}

static inline void zta_config_dir(char *out, size_t size) {
	snprintf(out, size, "%s/.config/ztalarms", zta_home_dir());
}

static inline void zta_store_path(char *out, size_t size) {
	snprintf(out, size, "%s/.config/ztalarms/alarms.json", zta_home_dir());
}

static inline void zta_sock_path(char *out, size_t size) {
	snprintf(out, size, "%s/ztalarmsd.sock", zta_runtime_dir());
}

static inline void zta_ctl_path(char *out, size_t size) {
	snprintf(out, size, "%s/ztmetro.ctl", zta_runtime_dir());
}

static inline void zta_live_path(char *out, size_t size) {
	snprintf(out, size, "%s/ztos-live/ztalarms", zta_runtime_dir());
}

static inline int zta_snooze_index(int mins) {
	for (int i = 0; i < ZTA_N_SNOOZE; i++) {
		if (ZTA_SNOOZE_MINS[i] == mins) return i;
	}
	return 1; /* default 10 minutes */
}

static inline const char *zta_snooze_label(int mins) {
	return ZTA_SNOOZE_LABELS[zta_snooze_index(mins)];
}

static inline int zta_sound_index(const char *id) {
	if (!id || !id[0]) return 0;
	if (!strcmp(id, "vibrate") || !strcasecmp(id, "vibrate only")) return -1;
	for (int i = 0; i < ZTA_N_SOUNDS; i++) {
		if (!strcasecmp(ZTA_SOUNDS[i].id, id)) return i;
	}
	return 0;
}

static inline const char *zta_sound_label(const char *id) {
	if (!id || !id[0]) return ZTA_SOUNDS[0].label;
	if (!strcmp(id, "vibrate") || !strcasecmp(id, "vibrate only")) return "vibrate only";
	int idx = zta_sound_index(id);
	return idx >= 0 ? ZTA_SOUNDS[idx].label : ZTA_SOUNDS[0].label;
}

static inline bool zta_sound_path(const char *id, char *out, size_t size) {
	int idx = zta_sound_index(id);
	if (idx < 0) {
		if (size) out[0] = 0;
		return false;
	}
	snprintf(out, size, "%s/%s", ZTA_SOUNDS_DIR, ZTA_SOUNDS[idx].file);
	return true;
}

static inline void zta_format_time(int hour24, int minute, char *out, size_t size) {
	bool pm = hour24 >= 12;
	int h12 = hour24 % 12;
	if (h12 == 0) h12 = 12;
	snprintf(out, size, "%d:%02d %s", h12, minute, pm ? "PM" : "AM");
}

/* Format repeats strictly per WP 8.1:
 *  - 0 days -> "only once"
 *  - all 7 days -> "every day"
 *  - subset -> comma-separated 3-letter abbreviations in WP 8.1 display order
 *    Wait: reference screenshot shows "Thu, Sun" (for Thu & Sun checked);
 *    we sort Mon..Sun or Sun..Sat? Actually Mon..Sat then Sun puts Thu before Sun! */
static inline void zta_format_repeats(uint8_t days, char *out, size_t size) {
	days &= ZTA_DAY_ALL;
	if (days == 0) {
		snprintf(out, size, "only once");
		return;
	}
	if (days == ZTA_DAY_ALL) {
		snprintf(out, size, "every day");
		return;
	}
	/* WP 8.1 lists Mon, Tue, Wed, Thu, Fri, Sat, Sun in summary line (matching "Thu, Sun") */
	static const int order[7] = { 1, 2, 3, 4, 5, 6, 0 };
	size_t pos = 0;
	out[0] = 0;
	for (int k = 0; k < 7; k++) {
		int d = order[k];
		if (!(days & (1u << d))) continue;
		int n = snprintf(out + pos, size - pos, "%s%s", pos ? ", " : "", ZTA_DAY_ABBR[d]);
		if (n < 0 || (size_t)n >= size - pos) break;
		pos += (size_t)n;
	}
}

static inline void zta_alarm_default(struct zta_alarm *a) {
	memset(a, 0, sizeof(*a));
	a->hour = 7;
	a->minute = 0;
	a->days = 0;
	a->enabled = true;
	a->snooze_min = 10;
	snprintf(a->sound, sizeof(a->sound), "%s", "alarm 1");
	snprintf(a->name, sizeof(a->name), "%s", "Alarm");
	a->snooze_until = 0;
}

/* Compute next unix epoch timestamp >= now (or strictly > now when exclude_now is true).
 * Returns 0 if alarm is disabled. */
static inline int64_t zta_next_trigger(const struct zta_alarm *a, time_t now, bool allow_equal) {
	if (!a->enabled) return 0;
	if (a->snooze_until > 0) {
		if (allow_equal ? (a->snooze_until >= (int64_t)now) : (a->snooze_until > (int64_t)now))
			return a->snooze_until;
		return (int64_t)now;
	}
	struct tm lt;
	localtime_r(&now, &lt);
	for (int d = 0; d <= 7; d++) {
		struct tm cand = lt;
		cand.tm_mday += d;
		cand.tm_hour = a->hour;
		cand.tm_min = a->minute;
		cand.tm_sec = 0;
		cand.tm_isdst = -1;
		time_t t = mktime(&cand);
		if (t == (time_t)-1) continue;
		if (allow_equal ? (t < now) : (t <= now)) continue;
		if (a->days == 0) return (int64_t)t;
		if (a->days & (1u << cand.tm_wday)) return (int64_t)t;
	}
	return 0;
}

/* Compute overall next active alarm.
 * Returns pointer to alarm (or NULL) and writes next epoch timestamp into *out_ts. */
static inline const struct zta_alarm *zta_find_next(const struct zta_store *s, time_t now, int64_t *out_ts) {
	const struct zta_alarm *best = NULL;
	int64_t best_ts = 0;
	for (int i = 0; i < s->count; i++) {
		int64_t ts = zta_next_trigger(&s->items[i], now, true);
		if (ts > 0 && (!best || ts < best_ts)) {
			best = &s->items[i];
			best_ts = ts;
		}
	}
	if (out_ts) *out_ts = best_ts;
	return best;
}

static inline int zta_find_by_id(struct zta_store *s, uint32_t id) {
	for (int i = 0; i < s->count; i++) {
		if (s->items[i].id == id) return i;
	}
	return -1;
}

/* Minimal, strict JSON writer & parser (zero external deps, safe escaping). */
static inline void zta_json_write_str(FILE *f, const char *s) {
	fputc('"', f);
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if (*p == '"' || *p == '\\') {
			fputc('\\', f);
			fputc(*p, f);
		} else if (*p == '\n') {
			fputs("\\n", f);
		} else if (*p == '\r') {
			fputs("\\r", f);
		} else if (*p == '\t') {
			fputs("\\t", f);
		} else if (*p >= 0x20) {
			fputc(*p, f);
		}
	}
	fputc('"', f);
}

static inline const char *zta_ws(const char *p) {
	while (*p && isspace((unsigned char)*p)) p++;
	return p;
}

static inline const char *zta_parse_str(const char *p, char *out, size_t size) {
	p = zta_ws(p);
	if (*p != '"') return NULL;
	p++;
	size_t n = 0;
	while (*p && *p != '"') {
		unsigned char c = (unsigned char)*p++;
		if (c == '\\' && *p) {
			char e = *p++;
			if (e == 'n') c = '\n';
			else if (e == 'r') c = '\r';
			else if (e == 't') c = '\t';
			else c = (unsigned char)e;
		}
		if (size > 0 && n + 1 < size) out[n++] = (char)c;
	}
	if (*p != '"') return NULL;
	if (size > 0) out[n] = 0;
	return p + 1;
}

static inline const char *zta_parse_i64(const char *p, int64_t *out) {
	p = zta_ws(p);
	char *end = NULL;
	long long v = strtoll(p, &end, 10);
	if (end == p) return NULL;
	*out = (int64_t)v;
	return end;
}

static inline bool zta_store_load(struct zta_store *s) {
	memset(s, 0, sizeof(*s));
	s->next_id = 1;
	char path[512];
	zta_store_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (!f) return false;
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return false; }
	long sz = ftell(f);
	if (sz <= 0 || sz > 262144) { fclose(f); return false; }
	rewind(f);
	char *buf = malloc((size_t)sz + 1);
	if (!buf) { fclose(f); return false; }
	size_t got = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	buf[got] = 0;

	const char *p = zta_ws(buf);
	if (*p != '{') { free(buf); return false; }
	p++;
	while ((p = zta_ws(p)) && *p && *p != '}') {
		char key[64];
		p = zta_parse_str(p, key, sizeof(key));
		if (!p) break;
		p = zta_ws(p);
		if (*p != ':') break;
		p = zta_ws(p + 1);
		if (!strcmp(key, "next_id")) {
			int64_t v = 1;
			p = zta_parse_i64(p, &v);
			if (!p) break;
			if (v > 0) s->next_id = (uint32_t)v;
		} else if (!strcmp(key, "alarms") && *p == '[') {
			p++;
			while ((p = zta_ws(p)) && *p && *p != ']') {
				if (*p != '{') break;
				p++;
				struct zta_alarm a;
				zta_alarm_default(&a);
				while ((p = zta_ws(p)) && *p && *p != '}') {
					char ak[64];
					p = zta_parse_str(p, ak, sizeof(ak));
					if (!p) { p = NULL; break; }
					p = zta_ws(p);
					if (*p != ':') { p = NULL; break; }
					p = zta_ws(p + 1);
					if (!strcmp(ak, "id")) {
						int64_t v = 0; p = zta_parse_i64(p, &v); if (p && v > 0) a.id = (uint32_t)v;
					} else if (!strcmp(ak, "hour")) {
						int64_t v = 7; p = zta_parse_i64(p, &v); if (p) a.hour = (int)((v % 24 + 24) % 24);
					} else if (!strcmp(ak, "minute")) {
						int64_t v = 0; p = zta_parse_i64(p, &v); if (p) a.minute = (int)((v % 60 + 60) % 60);
					} else if (!strcmp(ak, "days")) {
						int64_t v = 0; p = zta_parse_i64(p, &v); if (p) a.days = (uint8_t)(v & ZTA_DAY_ALL);
					} else if (!strcmp(ak, "enabled")) {
						if (!strncmp(p, "true", 4)) { a.enabled = true; p += 4; }
						else if (!strncmp(p, "false", 5)) { a.enabled = false; p += 5; }
						else { int64_t v = 0; p = zta_parse_i64(p, &v); if (p) a.enabled = v != 0; }
					} else if (!strcmp(ak, "snooze_min")) {
						int64_t v = 10; p = zta_parse_i64(p, &v);
						if (p) a.snooze_min = ZTA_SNOOZE_MINS[zta_snooze_index((int)v)];
					} else if (!strcmp(ak, "snooze_until")) {
						int64_t v = 0; p = zta_parse_i64(p, &v); if (p) a.snooze_until = v > 0 ? v : 0;
					} else if (!strcmp(ak, "sound")) {
						p = zta_parse_str(p, a.sound, sizeof(a.sound));
					} else if (!strcmp(ak, "name")) {
						p = zta_parse_str(p, a.name, sizeof(a.name));
					} else {
						/* skip unknown scalar */
						if (*p == '"') { char tmp[128]; p = zta_parse_str(p, tmp, sizeof(tmp)); }
						else { while (*p && *p != ',' && *p != '}') p++; }
					}
					if (!p) break;
					p = zta_ws(p);
					if (*p == ',') p++;
				}
				if (!p || *p != '}') break;
				p++;
				if (a.id == 0) a.id = s->next_id++;
				if (a.id >= s->next_id) s->next_id = a.id + 1;
				if (!a.name[0]) snprintf(a.name, sizeof(a.name), "Alarm");
				if (!a.sound[0]) snprintf(a.sound, sizeof(a.sound), "alarm 1");
				if (s->count < ZTA_MAX_ALARMS) s->items[s->count++] = a;
				p = zta_ws(p);
				if (*p == ',') p++;
			}
			if (p && *p == ']') p++;
		}
		if (!p) break;
		p = zta_ws(p);
		if (*p == ',') p++;
	}
	free(buf);
	return true;
}

static inline bool zta_store_save(const struct zta_store *s) {
	char dir[512], path[512], tmp[560];
	zta_config_dir(dir, sizeof(dir));
	mkdir(dir, 0700);
	zta_store_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
	FILE *f = fopen(tmp, "w");
	if (!f) return false;
	bool ok = true;
	if (fprintf(f, "{\n  \"next_id\": %u,\n  \"alarms\": [\n", s->next_id) < 0) ok = false;
	for (int i = 0; i < s->count; i++) {
		const struct zta_alarm *a = &s->items[i];
		if (fprintf(f, "    {\"id\": %u, \"hour\": %d, \"minute\": %d, \"days\": %u, "
				"\"enabled\": %s, \"snooze_min\": %d, \"snooze_until\": %lld, \"sound\": ",
				a->id, a->hour, a->minute, (unsigned)a->days,
				a->enabled ? "true" : "false", a->snooze_min,
				(long long)a->snooze_until) < 0) ok = false;
		zta_json_write_str(f, a->sound);
		fputs(", \"name\": ", f);
		zta_json_write_str(f, a->name);
		fprintf(f, "}%s\n", (i + 1 < s->count) ? "," : "");
	}
	if (fputs("  ]\n}\n", f) == EOF) ok = false;
	if (fflush(f) || fsync(fileno(f))) ok = false;
	if (fclose(f)) ok = false;
	if (!ok || rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

/* Notify ztalarmsd (best-effort) */
#include <sys/socket.h>
#include <sys/un.h>

static inline void zta_daemon_send(const char *cmd) {
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) return;
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	zta_sock_path(addr.sun_path, sizeof(addr.sun_path));
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
		size_t len = strlen(cmd);
		(void)write(fd, cmd, len);
		if (len == 0 || cmd[len - 1] != '\n') (void)write(fd, "\n", 1);
	}
	close(fd);
}

/* Send a command line to ztmetro.ctl (best-effort, non-blocking) */
static inline bool zta_ctl_send(const char *cmd) {
	char path[256];
	zta_ctl_path(path, sizeof(path));
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return false;
	char line[512];
	int n = snprintf(line, sizeof(line), "%s\n", cmd);
	bool ok = (n > 0 && write(fd, line, (size_t)n) == n);
	close(fd);
	return ok;
}

/* Resolve ztOS accent name or hex to 0xRRGGBB (matching ztmetro.c palette). */
static inline uint32_t zta_lookup_accent(const char *name) {
	static const struct { const char *name; uint32_t rgb; } pal[] = {
		{ "lime", 0xa4c400 }, { "green", 0x60a917 }, { "emerald", 0x008a00 },
		{ "teal", 0x00aba9 }, { "cyan", 0x1ba1e2 }, { "cobalt", 0x0050ef },
		{ "indigo", 0x6a00ff }, { "violet", 0xaa00ff }, { "pink", 0xf472d0 },
		{ "magenta", 0xd80073 }, { "crimson", 0xa20025 }, { "red", 0xe51400 },
		{ "orange", 0xfa6800 }, { "amber", 0xf0a30a }, { "yellow", 0xe3c800 },
		{ "brown", 0x825a2c }, { "olive", 0x6d8764 }, { "steel", 0x647687 },
		{ "mauve", 0x76608a }, { "taupe", 0x87794e }, { "sienna", 0xa0522d },
	};
	if (name && name[0] == '#') return (uint32_t)strtoul(name + 1, NULL, 16);
	for (size_t i = 0; i < sizeof(pal) / sizeof(pal[0]); i++) {
		if (name && !strcasecmp(name, pal[i].name)) return pal[i].rgb;
	}
	return 0x00aba9; /* teal fallback */
}

#endif
