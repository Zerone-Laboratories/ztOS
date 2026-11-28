/* Settings > background > download backgrounds: photos from open collections.
 *
 * Three collections, each openly licensed and fetched without a key or an
 * account, over HTTPS only:
 *   KDE Plasma wallpapers   invent.kde.org/plasma/plasma-workspace-wallpapers
 *                           (each has its author and licence in metadata.json,
 *                           sizes for screens across and, for many, standing)
 *   GNOME backgrounds       gitlab.gnome.org/GNOME/gnome-backgrounds
 *                           (CC BY-SA 3.0, the GNOME design team; square
 *                           pictures, so the same one serves either screen)
 *   Wikimedia Commons       commons.wikimedia.org, featured pictures (each its
 *                           own free licence and author, from the API)
 * The page shows those for desktop screens (across) or mobile ones (standing),
 * starting on the screen's own shape. Each photo carries its source, author and
 * licence under it, as CC BY-SA asks.
 *
 * Nothing touches the network until the page is opened. Two worker threads do
 * all of it, with curl as a subprocess (timeouts, no shell): one the indexes
 * and thumbnails, one the download. They hand finished data to the UI through
 * a queue and wake it with a byte on a pipe (zmc_watch_fd), so the drawing
 * thread never waits on the network or decodes a photo. Indexes are cached for
 * a week and thumbnails for good, under ~/.cache/ztmetro/wallget. A photo
 * downloaded goes to ~/Pictures/Wallpapers, where the picker's "Your photos"
 * finds it, and is set the way a picked one is (config_save).
 *
 * Included by ztsettings.c after the wallpaper picker (thumb_cover, walls_scan,
 * draw_wall_targets) and before the page table.
 */
#include <glib.h>
#include <glib/gstdio.h>
#include "../store/json.h"

#define WG_UA		"ztOS-Settings/1.0 (wallpaper download)"
#define WG_MAX		240
#define WG_TW		320	/* the thumbnail made, a cover crop of what was fetched */
#define WG_TH		320
#define WG_INDEX_TTL	(7 * 24 * 3600)

enum { WG_KDE, WG_GNOME, WG_WIKI, WG_NSRC };
static const char *const wg_src_name[WG_NSRC] = { "KDE Plasma", "GNOME", "Wikimedia Commons" };
static const char *const wg_src_note[WG_NSRC] = {
	"invent.kde.org/plasma/plasma-workspace-wallpapers",
	"gitlab.gnome.org/GNOME/gnome-backgrounds · CC BY-SA 3.0",
	"commons.wikimedia.org · featured pictures",
};

struct wg_item {
	int src;
	char title[96], author[96], licence[48];
	char thumb_url[512];
	char url[2][512];	/* [0] desktop (across), [1] mobile (standing); "" none */
	cairo_surface_t *thumb;
	int thumb_state;	/* 0 not asked, 1 asked, 2 made, 3 failed */
};

static struct wg_item *wg_items;	/* the UI's, once the index is in */
static int wg_n;
static int wg_form = -1;		/* 0 desktop, 1 mobile; -1 the screen's own on opening */
static bool wg_loading, wg_loaded;
static char wg_status[200];		/* a failure, or what was set */
static int wg_dl = -1;			/* the item downloading, -1 none */
static double wg_dl_frac;		/* 0..1, < 0 unknown */
static volatile gint wg_cancel;

/* ---- what the workers send back ---- */
enum { WG_EV_INDEX, WG_EV_THUMB, WG_EV_PROGRESS, WG_EV_DONE, WG_EV_FAILED };
struct wg_event {
	int type, k;
	double frac;
	struct wg_item *items;	/* WG_EV_INDEX */
	int n;
	cairo_surface_t *surface;	/* WG_EV_THUMB */
	char text[400];		/* WG_EV_DONE: the file; WG_EV_FAILED: why */
};
static GAsyncQueue *wg_events, *wg_jobs, *wg_dl_jobs;
static int wg_pipe[2] = { -1, -1 };

static void wg_send(struct wg_event *ev) {
	g_async_queue_push(wg_events, ev);
	char b = 1;
	if (write(wg_pipe[1], &b, 1) < 0) {}
}

static char *wg_cache_dir(const char *sub) {
	char *dir = g_build_filename(g_get_user_cache_dir(), "ztmetro", "wallget", sub, NULL);
	g_mkdir_with_parents(dir, 0700);
	return dir;
}

/* curl to a file, HTTPS only, nothing on stdout; true if it came */
static bool wg_curl(const char *url, const char *out, int max_s) {
	char tmo[16];
	snprintf(tmo, sizeof(tmo), "%d", max_s);
	char *tmp = g_strdup_printf("%s.part", out);
	const char *argv[] = { "curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https",
		"--connect-timeout", "10", "--max-time", tmo, "-A", WG_UA, "-o", tmp, url, NULL };
	int status = 0;
	bool ok = g_spawn_sync(NULL, (char **)argv, NULL,
		G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
		NULL, NULL, NULL, NULL, &status, NULL) && g_spawn_check_wait_status(status, NULL);
	if (ok) ok = rename(tmp, out) == 0;
	else unlink(tmp);
	g_free(tmp);
	return ok;
}

/* a URL's body in memory (cached under index/ when `cache` names it) */
static char *wg_get(const char *url, const char *cache, gsize *len) {
	char *dir = wg_cache_dir("index");
	char *file = g_build_filename(dir, cache, NULL);
	char *body = NULL;
	if (!g_file_get_contents(file, &body, len, NULL) && wg_curl(url, file, 30))
		g_file_get_contents(file, &body, len, NULL);
	g_free(dir); g_free(file);
	return body;
}

static void wg_copy(char *dst, size_t size, const char *s) {
	snprintf(dst, size, "%s", s ? s : "");
}

/* the text of a bit of HTML (Commons' Artist): its tags gone, &amp; and kin */
static void wg_strip_html(char *dst, size_t size, const char *html) {
	size_t o = 0;
	bool tag = false;
	for (const char *p = html ? html : ""; *p && o + 1 < size; p++) {
		if (*p == '<') { tag = true; continue; }
		if (*p == '>') { tag = false; continue; }
		if (tag) continue;
		if (*p == '&') {
			const char *semi = strchr(p, ';');
			if (semi && semi - p < 8) {
				char c = !strncmp(p, "&amp;", 5) ? '&' : !strncmp(p, "&quot;", 6) ? '"' :
					!strncmp(p, "&#39;", 5) ? '\'' : ' ';
				dst[o++] = c;
				p = semi;
				continue;
			}
		}
		if (*p == '\n' || *p == '\t') { if (o && dst[o - 1] != ' ') dst[o++] = ' '; continue; }
		dst[o++] = *p;
	}
	while (o && dst[o - 1] == ' ') o--;
	dst[o] = 0;
}

/* ---- the indexes ---- */

#define KDE_API "https://invent.kde.org/api/v4/projects/plasma%2Fplasma-workspace-wallpapers/repository/tree?recursive=true&per_page=100&page="
#define KDE_RAW "https://invent.kde.org/plasma/plasma-workspace-wallpapers/-/raw/master/"

static void wg_index_kde(struct wg_item *items, int *n) {
	/* every file in the repository, a page of 100 at a time */
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	for (int page = 1; page <= 10; page++) {
		char url[256], cache[32];
		snprintf(url, sizeof(url), "%s%d", KDE_API, page);
		snprintf(cache, sizeof(cache), "kde-tree-%d.json", page);
		gsize len = 0;
		char *body = wg_get(url, cache, &len);
		struct json *j = body ? json_parse(body, len) : NULL;
		g_free(body);
		int got = j && j->type == J_ARR ? j->n : 0;
		for (int i = 0; i < got; i++) {
			const char *p = json_str(j->items[i], "path"), *mode = json_str(j->items[i], "mode");
			/* a symlink's raw file is the name it points at, not a picture */
			if (p && !(mode && !strcmp(mode, "120000"))) g_ptr_array_add(paths, g_strdup(p));
		}
		json_free(j);
		if (got < 100) break;
	}
	/* one wallpaper per top folder: its screenshot, the largest picture across
	 * up to 3840 wide, the largest standing one */
	for (guint i = 0; i < paths->len && *n < WG_MAX; i++) {
		const char *p = paths->pdata[i];
		if (strchr(p, '/')) continue;	/* a top folder */
		struct wg_item it = { .src = WG_KDE };
		int best_w = 0, best_h = 0;
		char pre[200];
		snprintf(pre, sizeof(pre), "%s/contents/", p);
		for (guint m = 0; m < paths->len; m++) {
			const char *q = paths->pdata[m];
			if (strncmp(q, pre, strlen(pre))) continue;
			const char *rest = q + strlen(pre);
			if (!strncmp(rest, "screenshot.", 11)) {
				snprintf(it.thumb_url, sizeof(it.thumb_url), KDE_RAW "%s", q);
			} else if (!strncmp(rest, "images/", 7)) {
				int w = 0, h = 0;
				if (sscanf(rest + 7, "%dx%d", &w, &h) != 2) continue;
				if (w > h) {	/* across: the largest up to 3840, else the smallest above */
					bool better = !best_w || (w <= 3840 && (w > best_w || best_w > 3840)) ||
						(w > 3840 && best_w > 3840 && w < best_w);
					if (better) { best_w = w; snprintf(it.url[0], sizeof(it.url[0]), KDE_RAW "%s", q); }
				} else if (h > best_h) {
					best_h = h;
					snprintf(it.url[1], sizeof(it.url[1]), KDE_RAW "%s", q);
				}
			}
		}
		if (!it.thumb_url[0] || (!it.url[0][0] && !it.url[1][0])) continue;
		wg_copy(it.title, sizeof(it.title), p);
		wg_copy(it.licence, sizeof(it.licence), "see KDE");
		/* its author and licence */
		char url[300], cache[160];
		snprintf(url, sizeof(url), KDE_RAW "%s/metadata.json", p);
		snprintf(cache, sizeof(cache), "kde-meta-%s.json", p);
		gsize len = 0;
		char *body = wg_get(url, cache, &len);
		struct json *meta = body ? json_parse(body, len) : NULL;
		g_free(body);
		struct json *plug = meta ? json_get(meta, "KPlugin") : NULL;
		if (plug) {
			if (json_str(plug, "Name")) wg_copy(it.title, sizeof(it.title), json_str(plug, "Name"));
			if (json_str(plug, "License")) wg_copy(it.licence, sizeof(it.licence), json_str(plug, "License"));
			struct json *authors = json_get(plug, "Authors");
			if (authors && authors->type == J_ARR && authors->n > 0)
				wg_copy(it.author, sizeof(it.author), json_str(authors->items[0], "Name"));
		}
		json_free(meta);
		items[(*n)++] = it;
	}
	g_ptr_array_free(paths, TRUE);
}

#define GNOME_API "https://gitlab.gnome.org/api/v4/projects/GNOME%2Fgnome-backgrounds/repository/tree?path=backgrounds&per_page=100&page="
#define GNOME_RAW "https://gitlab.gnome.org/GNOME/gnome-backgrounds/-/raw/main/backgrounds/"

static void wg_index_gnome(struct wg_item *items, int *n) {
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	for (int page = 1; page <= 5; page++) {
		char url[256], cache[32];
		snprintf(url, sizeof(url), "%s%d", GNOME_API, page);
		snprintf(cache, sizeof(cache), "gnome-tree-%d.json", page);
		gsize len = 0;
		char *body = wg_get(url, cache, &len);
		struct json *j = body ? json_parse(body, len) : NULL;
		g_free(body);
		int got = j && j->type == J_ARR ? j->n : 0;
		for (int i = 0; i < got; i++) {
			const char *s = json_str(j->items[i], "name");
			if (s) g_ptr_array_add(names, g_strdup(s));
		}
		json_free(j);
		if (got < 100) break;
	}
	/* .jxl and .svg are turned into PNG after the download: only offered when
	 * the tool for it is installed */
	char *djxl = g_find_program_in_path("djxl"), *rsvg = g_find_program_in_path("rsvg-convert");
	/* one per thumbnail: NAME-thumbnail.png, its light picture NAME-l.jxl/.svg */
	for (guint i = 0; i < names->len && *n < WG_MAX; i++) {
		const char *s = names->pdata[i];
		const char *suffix = strstr(s, "-thumbnail.png");
		if (!suffix || suffix[14]) continue;
		char base[80];
		snprintf(base, sizeof(base), "%.*s", (int)(suffix - s), s);
		struct wg_item it = { .src = WG_GNOME };
		for (guint m = 0; m < names->len; m++) {
			const char *f = names->pdata[m];
			char want[100];
			snprintf(want, sizeof(want), "%s-l.", base);
			if (!strncmp(f, want, strlen(want)) &&
					((djxl && g_str_has_suffix(f, ".jxl")) || (rsvg && g_str_has_suffix(f, ".svg")) ||
					 g_str_has_suffix(f, ".png") || g_str_has_suffix(f, ".jpg")))
				snprintf(it.url[0], sizeof(it.url[0]), GNOME_RAW "%s", f);
		}
		if (!it.url[0][0]) continue;
		snprintf(it.url[1], sizeof(it.url[1]), "%s", it.url[0]);	/* square: either screen */
		snprintf(it.thumb_url, sizeof(it.thumb_url), GNOME_RAW "%s", s);
		wg_copy(it.title, sizeof(it.title), base);
		it.title[0] = (char)toupper((unsigned char)it.title[0]);
		for (char *c = it.title; *c; c++) if (*c == '-') *c = ' ';
		wg_copy(it.author, sizeof(it.author), "GNOME design team");
		wg_copy(it.licence, sizeof(it.licence), "CC BY-SA 3.0");
		items[(*n)++] = it;
	}
	g_free(djxl);
	g_free(rsvg);
	g_ptr_array_free(names, TRUE);
}

/* Commons: featured pictures; across ones from landscapes, standing ones
 * from the categories that have them */
static void wg_index_wiki(struct wg_item *items, int *n) {
	static const char *const cats[] = {
		"Featured_pictures_of_landscapes", "Featured_pictures_of_waterfalls",
		"Featured_pictures_of_trees", "Featured_pictures_of_flowers",
	};
	int across = 0;
	for (size_t c = 0; c < sizeof(cats) / sizeof(cats[0]); c++) {
		char url[600], cache[96];
		snprintf(url, sizeof(url), "https://commons.wikimedia.org/w/api.php?action=query&format=json"
			"&generator=categorymembers&gcmtitle=Category:%s&gcmtype=file&gcmlimit=50"
			"&prop=imageinfo&iiprop=url%%7Csize%%7Cextmetadata"
			"&iiextmetadatafilter=LicenseShortName%%7CArtist%%7CObjectName&iiurlwidth=330", cats[c]);
		snprintf(cache, sizeof(cache), "wiki-%s.json", cats[c]);
		gsize len = 0;
		char *body = wg_get(url, cache, &len);
		struct json *j = body ? json_parse(body, len) : NULL;
		g_free(body);
		struct json *pages = j ? json_get(json_get(j, "query"), "pages") : NULL;
		for (int i = 0; pages && pages->type == J_OBJ && i < pages->n && *n < WG_MAX; i++) {
			struct json *ii = json_get(pages->items[i], "imageinfo");
			if (!ii || ii->type != J_ARR || ii->n < 1) continue;
			struct json *info = ii->items[0], *ext = json_get(info, "extmetadata");
			double w = json_num(info, "width"), h = json_num(info, "height");
			const char *thumb = json_str(info, "thumburl"), *orig = json_str(info, "url");
			const char *lic = ext ? json_str(json_get(ext, "LicenseShortName"), "value") : NULL;
			if (!thumb || !orig || !lic || w <= 0 || h <= 0) continue;
			int form = w > h * 1.2 ? 0 : h > w * 1.2 ? 1 : -1;
			if (form < 0 || (form == 0 && (c != 0 || across >= 60))) continue;
			struct wg_item it = { .src = WG_WIKI };
			snprintf(it.thumb_url, sizeof(it.thumb_url), "%.*s", (int)strcspn(thumb, "?"), thumb);
			/* the full one at a size Commons serves: .../NNNpx-name to 3840 or 1920 */
			int want = form == 0 ? 3840 : 1920;
			char *px = strrchr(it.thumb_url, '/');
			if (w > want && px && strstr(px, "px-"))
				snprintf(it.url[form], sizeof(it.url[form]), "%.*s/%dpx-%s", (int)(px - it.thumb_url),
					it.thumb_url, want, strstr(px, "px-") + 3);
			else snprintf(it.url[form], sizeof(it.url[form]), "%s", orig);
			const char *title = json_str(json_get(ext, "ObjectName"), "value");
			if (!title) title = json_str(pages->items[i], "title");
			wg_strip_html(it.title, sizeof(it.title), title);
			if (!strncmp(it.title, "File:", 5)) memmove(it.title, it.title + 5, strlen(it.title + 5) + 1);
			wg_strip_html(it.author, sizeof(it.author), json_str(json_get(ext, "Artist"), "value"));
			wg_copy(it.licence, sizeof(it.licence), lic);
			items[(*n)++] = it;
			if (form == 0) across++;
		}
		json_free(j);
	}
}

/* the indexes, refetched when older than a week */
static void wg_expire_index(void) {
	char *dir = wg_cache_dir("index");
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *name;
	time_t now = time(NULL);
	while (d && (name = g_dir_read_name(d))) {
		char *f = g_build_filename(dir, name, NULL);
		struct stat st;
		if (stat(f, &st) == 0 && now - st.st_mtime > WG_INDEX_TTL) unlink(f);
		g_free(f);
	}
	if (d) g_dir_close(d);
	g_free(dir);
}

/* ---- the thumbnails ---- */

struct wg_job { int k; char url[512]; };

static cairo_surface_t *wg_thumb_make(const char *url) {
	char *key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
	char *dir = wg_cache_dir("thumbs");
	char *png = g_strdup_printf("%s/%s-%dx%d.png", dir, key, WG_TW, WG_TH);
	char *raw = g_strdup_printf("%s/%s.img", dir, key);
	cairo_surface_t *s = cairo_image_surface_create_from_png(png);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		s = NULL;
		if (access(raw, R_OK) == 0 || wg_curl(url, raw, 30)) s = thumb_cover(raw, WG_TW, WG_TH);
		if (s) {
			char *tmp = g_strdup_printf("%s.tmp", png);
			if (cairo_surface_write_to_png(s, tmp) == CAIRO_STATUS_SUCCESS) rename(tmp, png);
			g_free(tmp);
			unlink(raw);	/* the small picture kept, not what it came from */
		}
	}
	g_free(key); g_free(dir); g_free(png); g_free(raw);
	return s;
}

static gpointer wg_thumb_worker(gpointer unused);

/* indexes first (once), then thumbnails as the page asks for them */
static gpointer wg_worker(gpointer unused) {
	(void)unused;
	wg_expire_index();
	struct wg_item *items = g_new0(struct wg_item, WG_MAX);
	int n = 0;
	wg_index_kde(items, &n);
	wg_index_gnome(items, &n);
	wg_index_wiki(items, &n);
	struct wg_event *ev = g_new0(struct wg_event, 1);
	ev->type = WG_EV_INDEX;
	ev->items = items;
	ev->n = n;
	wg_send(ev);
	for (int i = 0; i < 3; i++) g_thread_unref(g_thread_new("wallget-thumbs", wg_thumb_worker, NULL));
	return wg_thumb_worker(NULL);
}

/* four of these make the thumbnails, a fetch and a decode each */
static gpointer wg_thumb_worker(gpointer unused) {
	(void)unused;
	for (;;) {
		struct wg_event *ev;
		struct wg_job *job = g_async_queue_pop(wg_jobs);
		ev = g_new0(struct wg_event, 1);
		ev->type = WG_EV_THUMB;
		ev->k = job->k;
		ev->surface = wg_thumb_make(job->url);
		g_free(job);
		wg_send(ev);
	}
	return NULL;
}

/* ---- the download ---- */

struct wg_dl_job { int k, form; char url[512], title[96], src[32]; };

/* the size curl will fetch, from a HEAD, or 0 */
static double wg_length(const char *url) {
	const char *argv[] = { "curl", "-fsSIL", "--proto", "=https", "--proto-redir", "=https",
		"--connect-timeout", "10", "--max-time", "20", "-A", WG_UA, url, NULL };
	char *out = NULL;
	int status = 0;
	double len = 0;
	if (g_spawn_sync(NULL, (char **)argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL,
			NULL, NULL, &out, NULL, &status, NULL) && out) {
		for (char *l = out; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
			if (!g_ascii_strncasecmp(l, "content-length:", 15)) len = atof(l + 15);	/* the last one */
	}
	g_free(out);
	return len;
}

static void wg_fail(int k, const char *why) {
	struct wg_event *ev = g_new0(struct wg_event, 1);
	ev->type = WG_EV_FAILED;
	ev->k = k;
	snprintf(ev->text, sizeof(ev->text), "%s", why);
	wg_send(ev);
}

/* a file name from a title: letters, digits, spaces and - . _ */
static void wg_safe(char *dst, size_t size, const char *s) {
	size_t o = 0;
	for (; *s && o + 1 < size; s++) {
		unsigned char c = (unsigned char)*s;
		dst[o++] = (isalnum(c) || c == ' ' || c == '-' || c == '_' || c >= 0x80) ? (char)c : '_';
	}
	dst[o] = 0;
}

static gpointer wg_dl_worker(gpointer unused) {
	(void)unused;
	for (;;) {
		struct wg_dl_job *job = g_async_queue_pop(wg_dl_jobs);
		g_atomic_int_set(&wg_cancel, 0);
		const char *home = g_get_home_dir();
		char *dir = g_build_filename(home, "Pictures", "Wallpapers", NULL);
		g_mkdir_with_parents(dir, 0755);
		const char *dot = strrchr(job->url, '.');
		char ext[8] = "jpg", name[160];
		if (dot && strlen(dot) <= 5 && !strchr(dot, '/')) snprintf(ext, sizeof(ext), "%s", dot + 1);
		for (char *c = ext; *c; c++) *c = (char)tolower((unsigned char)*c);
		if (!strcmp(ext, "jpeg")) snprintf(ext, sizeof(ext), "jpg");
		wg_safe(name, sizeof(name), job->title);
		bool convert = !strcmp(ext, "jxl") || !strcmp(ext, "svg");	/* the shell reads jpg/png */
		char *final = g_strdup_printf("%s/%s - %s (%s).%s", dir, job->src, name,
			job->form ? "mobile" : "desktop", convert ? "png" : ext);
		char *part = g_strdup_printf("%s/.%s-%ld.%s.part", dir, name, (long)getpid(), ext);
		double total = wg_length(job->url);
		const char *argv[] = { "curl", "-fsSL", "--proto", "=https", "--proto-redir", "=https",
			"--connect-timeout", "15", "--max-time", "600", "-A", WG_UA, "-o", part, job->url, NULL };
		GPid pid = 0;
		bool ok = g_spawn_async(NULL, (char **)argv, NULL,
			G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDOUT_TO_DEV_NULL |
			G_SPAWN_STDERR_TO_DEV_NULL, NULL, NULL, &pid, NULL);
		bool cancelled = false;
		int status = -1;
		while (ok) {
			pid_t r = waitpid(pid, &status, WNOHANG);
			if (r == pid) break;
			if (r < 0) { status = -1; break; }
			if (g_atomic_int_get(&wg_cancel)) {
				kill(pid, SIGTERM);
				waitpid(pid, &status, 0);
				cancelled = true;
				break;
			}
			struct stat st;
			struct wg_event *ev = g_new0(struct wg_event, 1);
			ev->type = WG_EV_PROGRESS;
			ev->k = job->k;
			ev->frac = total > 0 && stat(part, &st) == 0 ? fmin(1, st.st_size / total) : -1;
			wg_send(ev);
			g_usleep(200 * 1000);
		}
		if (pid) g_spawn_close_pid(pid);
		ok = ok && !cancelled && status == 0;
		if (ok && convert) {	/* jxl or svg to png, at the size it was made or 3840 across */
			const char *djxl[] = { "djxl", part, final, NULL };
			const char *rsvg[] = { "rsvg-convert", "-w", "3840", "-o", final, part, NULL };
			int cs = 0;
			ok = g_spawn_sync(NULL, (char **)(!strcmp(ext, "jxl") ? djxl : rsvg), NULL,
				G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
				NULL, NULL, NULL, NULL, &cs, NULL) && g_spawn_check_wait_status(cs, NULL);
			unlink(part);
		} else if (ok) {
			ok = rename(part, final) == 0;
		}
		if (!ok) {
			unlink(part);
			fprintf(stderr, "wallget: %s failed (curl status %d)\n", job->url, status);
		}
				if (ok) {
			/* by its first bytes: an error page saved as a photo is not set */
			unsigned char head[12] = {0};
			FILE *f = fopen(final, "rb");
			size_t got = f ? fread(head, 1, sizeof(head), f) : 0;
			if (f) fclose(f);
			bool image = got >= 12 && ((head[0] == 0xff && head[1] == 0xd8) ||
				!memcmp(head, "\x89PNG", 4) || (!memcmp(head, "RIFF", 4) && !memcmp(head + 8, "WEBP", 4)));
			if (!image) {
				fprintf(stderr, "wallget: %s from %s is not a picture (%zu: %02x %02x %02x %02x)\n", final, job->url, got, head[0], head[1], head[2], head[3]);
				ok = false;
				unlink(final);
			}
		}
		if (ok) {
			struct wg_event *ev = g_new0(struct wg_event, 1);
			ev->type = WG_EV_DONE;
			ev->k = job->k;
			snprintf(ev->text, sizeof(ev->text), "%s", final);
			wg_send(ev);
		} else {
			wg_fail(job->k, cancelled ? "" : "Could not download it. Check the connection and try again.");
		}
		g_free(final); g_free(part); g_free(dir); g_free(job);
	}
	return NULL;
}

/* ---- the UI side ---- */

static void wall_forget(void);

static void wg_ready(int fd, void *data) {
	(void)data;
	char buf[64];
	while (read(fd, buf, sizeof(buf)) > 0) {}
	struct wg_event *ev;
	bool redraw = false;
	while ((ev = g_async_queue_try_pop(wg_events))) {
		switch (ev->type) {
		case WG_EV_INDEX:
			wg_items = ev->items;
			wg_n = ev->n;
			wg_loading = false;
			wg_loaded = true;
			zmc_busy(false);
			if (wg_n == 0) snprintf(wg_status, sizeof(wg_status), "Could not reach the collections. Check the connection and open this again.");
			break;
		case WG_EV_THUMB:
			if (ev->k >= 0 && ev->k < wg_n) {
				wg_items[ev->k].thumb = ev->surface;
				wg_items[ev->k].thumb_state = ev->surface ? 2 : 3;
			}
			break;
		case WG_EV_PROGRESS:
			wg_dl_frac = ev->frac;
			break;
		case WG_EV_DONE: {
			struct wg_item *it = &wg_items[ev->k];
			if (app.wall_target != 2) snprintf(app.start_wall, sizeof(app.start_wall), "%s", ev->text);
			if (app.wall_target != 1) snprintf(app.lock_wall, sizeof(app.lock_wall), "%s", ev->text);
			config_save();	/* the shell takes it on SIGHUP, as a picked one */
			wall_forget();	/* "Your photos" has it now */
			snprintf(wg_status, sizeof(wg_status), "Set %s by %s (%s).", it->title,
				it->author[0] ? it->author : wg_src_name[it->src], it->licence);
			wg_dl = -1;
			break;
		}
		case WG_EV_FAILED:
			if (ev->text[0]) snprintf(wg_status, sizeof(wg_status), "%s", ev->text);
			else wg_status[0] = 0;
			wg_dl = -1;
			break;
		}
		g_free(ev);
		redraw = true;
	}
	if (redraw) zmc_redraw();
}

static void wg_start(void) {
	if (wg_loaded || wg_loading) return;
	wg_loading = true;
	wg_status[0] = 0;
	zmc_busy(true);
	if (wg_pipe[0] < 0) {
		if (pipe2(wg_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
			wg_loading = false;
			zmc_busy(false);
			return;
		}
		wg_events = g_async_queue_new();
		wg_jobs = g_async_queue_new();
		wg_dl_jobs = g_async_queue_new();
		zmc_watch_fd(wg_pipe[0], wg_ready, NULL);
		g_thread_unref(g_thread_new("wallget-dl", wg_dl_worker, NULL));
	}
	g_thread_unref(g_thread_new("wallget", wg_worker, NULL));
}

static cairo_surface_t *wg_thumb(int k) {
	struct wg_item *it = &wg_items[k];
	if (it->thumb_state == 0) {
		it->thumb_state = 1;
		struct wg_job *job = g_new0(struct wg_job, 1);
		job->k = k;
		snprintf(job->url, sizeof(job->url), "%s", it->thumb_url);
		g_async_queue_push(wg_jobs, job);
	}
	return it->thumb_state == 2 ? it->thumb : NULL;
}

/* desktop and mobile, as a pivot's two words: the one shown bright */
static double wg_draw_forms(cairo_t *cr, double y) {
	static const char *forms[] = { "desktop", "mobile" };
	double x = MARGIN;
	for (int f = 0; f < 2; f++) {
		if (f == wg_form) zmc_fg(cr);
		else cairo_set_source_rgb(cr, 0.5, 0.5, 0.5);
		double w = zmc_text_width(forms[f], FONT_LIGHT, 30);
		zmc_text(cr, forms[f], FONT_LIGHT, 30, x, y, 0);
		zmc_add_hit(x - 4, y - 4, w + 12, 46, ACT_WG_FORM, f);
		x += w + 24;
	}
	return y + 52;
}

static double draw_wallget(cairo_t *cr) {
	if (wg_form < 0) wg_form = zmc_landscape() ? 0 : 1;	/* the screen's own shape, once it has one */
	double y = zmc_header(cr, "download");
	y = draw_wall_targets(cr, y);
	y = wg_draw_forms(cr, y);
	if (wg_dl >= 0) {	/* the one downloading, how far, and cancel */
		char line[200];
		if (wg_dl_frac >= 0) snprintf(line, sizeof(line), "downloading %s  %d%%", wg_items[wg_dl].title, (int)(wg_dl_frac * 100));
		else snprintf(line, sizeof(line), "downloading %s", wg_items[wg_dl].title);
		zmc_fg(cr);
		zmc_text_line(cr, line, FONT_REGULAR, 15, MARGIN, y, zmc.width - 2 * MARGIN - 80);
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		zmc_text(cr, "cancel", FONT_SEMIBOLD, 15, zmc.width - MARGIN - 60, y, 0);
		zmc_add_hit(zmc.width - MARGIN - 80, y - 10, 80 + MARGIN, 40, ACT_WG_CANCEL, 0);
		double frac = wg_dl_frac >= 0 ? wg_dl_frac : 0;
		cairo_set_source_rgb(cr, 0.3, 0.3, 0.3);
		cairo_rectangle(cr, MARGIN, y + 26, zmc.width - 2 * MARGIN, 3);
		cairo_fill(cr);
		zmc_set_rgb(cr, ACCENTS[app.accent].color);
		cairo_rectangle(cr, MARGIN, y + 26, (zmc.width - 2 * MARGIN) * frac, 3);
		cairo_fill(cr);
		y += 44;
	} else if (wg_status[0]) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		y += zmc_text(cr, wg_status, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 16;
	}
	if (!wg_loaded) {
		cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
		zmc_text(cr, "Looking through the collections...", FONT_REGULAR, 14, MARGIN, y, 0);
		return y + 40;
	}
	int cols = zmc_landscape() ? (wg_form == 0 ? 4 : 6) : (wg_form == 0 ? 2 : 3);
	double gap = 8, tw = (zmc.width - 2 * MARGIN - (cols - 1) * gap) / cols;
	double th = wg_form == 0 ? tw * 9.0 / 16.0 : tw * 16.0 / 9.0;
	for (int s = 0; s < WG_NSRC; s++) {
		int shown = 0;
		for (int k = 0; k < wg_n; k++) shown += wg_items[k].src == s && wg_items[k].url[wg_form][0];
		if (!shown) continue;
		y += 8;
		zmc_fg(cr);
		zmc_text(cr, wg_src_name[s], FONT_SEMILIGHT, 24, MARGIN, y, 0);
		cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
		zmc_text_line(cr, wg_src_note[s], FONT_REGULAR, 12, MARGIN, y + 34, zmc.width - 2 * MARGIN);
		y += 60;
		int i = 0;
		double row_h = th + 44;
		for (int k = 0; k < wg_n; k++) {
			struct wg_item *it = &wg_items[k];
			if (it->src != s || !it->url[wg_form][0]) continue;
			double x = MARGIN + (i % cols) * (tw + gap), ty = y + (i / cols) * (row_h + gap);
			i++;
			draw_wall_tile(cr, wg_thumb(k), x, ty, tw, th);
			if (k == wg_dl) {
				cairo_set_source_rgba(cr, 0, 0, 0, 0.5);
				cairo_rectangle(cr, x, ty, tw, th);
				cairo_fill(cr);
			}
			zmc_fg(cr);
			zmc_text_line(cr, it->title, FONT_REGULAR, 13, x, ty + th + 4, tw);
			char by[160];
			snprintf(by, sizeof(by), "%s%s%s", it->author, it->author[0] ? " · " : "", it->licence);
			cairo_set_source_rgb(cr, 0.55, 0.55, 0.55);
			zmc_text_line(cr, by, FONT_REGULAR, 11, x, ty + th + 22, tw);
			zmc_add_hit(x, ty, tw, row_h, ACT_WG_GET, k);
		}
		y += ((i + cols - 1) / cols) * (row_h + gap);
	}
	return y + 24;
}

static void wg_get_one(int k) {
	if (k < 0 || k >= wg_n || wg_dl >= 0 || !wg_items[k].url[wg_form][0]) return;
	struct wg_item *it = &wg_items[k];
	struct wg_dl_job *job = g_new0(struct wg_dl_job, 1);
	job->k = k;
	job->form = wg_form;
	snprintf(job->url, sizeof(job->url), "%s", it->url[wg_form]);
	snprintf(job->title, sizeof(job->title), "%s", it->title);
	snprintf(job->src, sizeof(job->src), "%s", wg_src_name[it->src]);
	wg_dl = k;
	wg_dl_frac = -1;
	wg_status[0] = 0;
	g_async_queue_push(wg_dl_jobs, job);
}

/* --render wallget: the indexes and thumbnails fetched here and now, so the
 * page can be drawn to a file with its photos (a review, not the app) */
static void wg_render_prepare(void) {
	if (wg_form < 0) wg_form = getenv("ZT_WG_FORM") ? atoi(getenv("ZT_WG_FORM")) : 0;
	wg_items = g_new0(struct wg_item, WG_MAX);
	wg_index_kde(wg_items, &wg_n);
	wg_index_gnome(wg_items, &wg_n);
	wg_index_wiki(wg_items, &wg_n);
	for (int k = 0; k < wg_n; k++) {
		if (!wg_items[k].url[wg_form][0]) continue;
		wg_items[k].thumb = wg_thumb_make(wg_items[k].thumb_url);
		wg_items[k].thumb_state = wg_items[k].thumb ? 2 : 3;
	}
	wg_loaded = true;
}
