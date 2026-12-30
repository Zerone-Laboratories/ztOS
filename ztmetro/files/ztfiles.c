// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Files: everything the phone's user can reach, and what one does with it.
 *
 * Tap a folder to go in, a file to open it; hold either for a menu (rename,
 * move, copy, delete...). "select" takes several at once. Move and copy pick
 * things up; "put here" in another folder sets them down. Delete goes to the
 * trash, in places, from where it can be put back (fileops.h does the work, on
 * a thread, and never replaces a file).
 *
 *   ztfiles [PATH]		the app; a file's path opens it (the file manager
 *				for APKs, too)
 *   ztfiles --pick MODE OUT TITLE NAME FILTER START
 *				choose something for another app: MODE is open,
 *				open-multiple, folder or save; the paths chosen go
 *				to OUT, each ended by a NUL (none: put away)
 *   ztfiles --portal		the desktop portal's file chooser (portal.h),
 *				which runs the above for GTK, Qt and Flatpak apps
 */
#define _GNU_SOURCE
#include "zrnmetrocore.h"
#include "fileops.h"

#include <fnmatch.h>
#include <gio/gio.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <sys/statvfs.h>
#include <sys/wait.h>

#include "portal.h"

#define MAX_HANDLERS 4
#define PATH_SIZE FO_PATH
#define MARGIN 16
#define ROW_H 58

enum page { P_LIST, P_INSTALL, P_NAME, P_DETAILS, P_PLACES };
enum action { ACT_NONE, ACT_ITEM, ACT_MENU, ACT_CANCEL, ACT_INSTALL_DONE, ACT_UP, ACT_NEW, ACT_SELECT, ACT_SELECT_END,
	ACT_ALL, ACT_MOVE, ACT_COPY, ACT_DELETE, ACT_PUT, ACT_PUT_NOT, ACT_STOP, ACT_NAME, ACT_NAME_DONE, ACT_PLACES,
	ACT_PLACE, ACT_HIDDEN, ACT_SORT, ACT_EMPTY, ACT_CHOOSE, ACT_FILTER, ACT_RESTORE };
enum menu_kind { MENU_NONE, MENU_OPEN, MENU_APK_INSTALL, MENU_ITEM, MENU_TRASHED, MENU_FOR_GOOD, MENU_EMPTY, MENU_REPLACE };

struct file_item {
	char *name;
	char *from;		/* in the trash: where it was */
	bool directory, link, selected;
	off_t size;
	time_t changed;
};

static struct file_item *files;
static int n_files, room_files, n_selected, scan_error;
static uint64_t files_revision;
static bool selecting, show_hidden;
static int sort_by;		/* 0 name, 1 newest, 2 largest */
static char home[PATH_SIZE], location[PATH_SIZE], selected[PATH_SIZE], trash[PATH_SIZE];
static char note[400];		/* what just happened, under the buttons */
static GAppInfo *handlers[MAX_HANDLERS];
static int n_handlers;
static char mime_type[256];
static const char *menu_items[MAX_HANDLERS * 2 + 1];
static char menu_labels[MAX_HANDLERS * 2][192];
static int menu_count, menu_row = -1;
static enum menu_kind menu;
static pid_t job = -1;
static int job_status;
static bool job_done, job_ok;
static uint32_t progress_started;

/* picked up, to be put down elsewhere */
static GPtrArray *held;
static bool held_move;

/* typing a name: a new folder's, or another for `selected` */
static char name_text[NAME_MAX + 1], name_note[96];
static bool name_new, typing;

/* choosing for another app */
enum pick { PICK_NONE, PICK_OPEN, PICK_OPEN_MULTIPLE, PICK_FOLDER, PICK_SAVE };
static enum pick pick;
static const char *pick_out, *pick_title, *pick_filter;
static bool pick_all;

static void install_tick(void);
static void work_tick(void);
static void show_menu(enum menu_kind kind, int row, const char *const *items, int count);

static void handlers_clear(void) {
	for (int i = 0; i < n_handlers; i++) {
		g_object_unref(handlers[i]);
		handlers[i] = NULL;
	}
	n_handlers = 0;
}


static int file_cmp(const void *a, const void *b) {
	const struct file_item *x = a, *y = b;
	if (x->directory != y->directory) return y->directory - x->directory;
	if (sort_by == 1 && x->changed != y->changed) return x->changed < y->changed ? 1 : -1;
	if (sort_by == 2 && x->size != y->size && !x->directory) return x->size < y->size ? 1 : -1;
	int c = strcasecmp(x->name, y->name);
	return c ? c : strcmp(x->name, y->name);
}

static bool in_trash(void) {
	return trash[0] && !strcmp(location, trash);
}

/* May the other app take this file? FILTER: "g:*.png|m:image/ *", or "" */
static bool pick_takes(const char *name) {
	if (!pick_filter || !pick_filter[0] || pick_all) return true;
	char **wanted = g_strsplit(pick_filter, "|", -1);
	bool ok = false;
	char *type = NULL;
	for (int i = 0; wanted[i] && !ok; i++) {
		if (!strncmp(wanted[i], "g:", 2)) {
			ok = fnmatch(wanted[i] + 2, name, FNM_CASEFOLD) == 0;
		} else if (!strncmp(wanted[i], "m:", 2)) {
			if (!type) type = g_content_type_guess(name, NULL, 0, NULL);
			ok = type && fnmatch(wanted[i] + 2, type, 0) == 0;
			ok = ok || (type && g_content_type_is_mime_type(type, wanted[i] + 2));
		}
	}
	g_free(type);
	g_strfreev(wanted);
	return ok;
}

static void scan_location(void) {
	zmc_list_lock(true);	/* (rows are drawn ahead on a thread) */
	for (int i = 0; i < n_files; i++) {
		free(files[i].name);
		free(files[i].from);
	}
	n_files = n_selected = 0;
	selecting = false;
	files_revision++;
	DIR *dir = opendir(location);
	scan_error = dir ? 0 : errno;
	struct dirent *entry;
	while (dir && (entry = readdir(dir))) {
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
		if (entry->d_name[0] == '.' && !show_hidden && !in_trash()) continue;
		struct stat st, target;
		if (fstatat(dirfd(dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0) continue;
		bool link = S_ISLNK(st.st_mode);
		if (link && fstatat(dirfd(dir), entry->d_name, &target, 0) == 0) st = target;	/* (one that leads nowhere is still listed) */
		bool directory = S_ISDIR(st.st_mode);
		if (pick != PICK_NONE && !directory && (pick == PICK_FOLDER || !pick_takes(entry->d_name))) continue;
		if (n_files == room_files) {
			int room = room_files ? room_files * 2 : 256;
			struct file_item *more = realloc(files, (size_t)room * sizeof(*files));
			if (!more) break;
			files = more;
			room_files = room;
		}
		struct file_item *item = &files[n_files];
		*item = (struct file_item){ .name = strdup(entry->d_name), .directory = directory, .link = link,
			.size = st.st_size, .changed = st.st_mtime };
		if (!item->name) break;
		char from[PATH_SIZE];
		if (in_trash() && fo_trash_origin(item->name, from)) item->from = strdup(from);
		n_files++;
	}
	if (dir) closedir(dir);
	if (n_files) qsort(files, (size_t)n_files, sizeof(files[0]), file_cmp);
	zmc_list_lock(false);
}

static void human_size(off_t bytes, char out[48]) {
	const char *units[] = { "B", "KB", "MB", "GB", "TB" };
	double size = bytes < 0 ? 0 : (double)bytes;
	int unit = 0;
	while (size >= 1024 && unit < 4) { size /= 1024; unit++; }
	if (unit == 0) snprintf(out, 48, "%lld B", (long long)bytes);
	else snprintf(out, 48, "%.1f %s", size, units[unit]);
}

static bool path_for(const char *name, char out[PATH_SIZE]) {
	return fo_join(out, location, name);
}

static void go_to(const char *path, int dir) {
	char next[PATH_SIZE];
	snprintf(next, sizeof(next), "%s", path);
	snprintf(location, sizeof(location), "%s", next);
	note[0] = 0;
	scan_location();
	if (zmc.page == P_LIST) {
		zmc_turn(dir);
	} else {
		zmc_list_show(P_LIST, 0);
		zmc_go(P_LIST, dir);
	}
}

/* Is there anywhere to go up to? The home folder's own parent is reached by
 * places, "the whole phone"; back from home leaves the app. */
static bool can_go_up(void) {
	return strcmp(location, "/") && !in_trash();
}

static void go_parent(void) {
	char parent[PATH_SIZE];
	snprintf(parent, sizeof(parent), "%s", location);
	char *slash = strrchr(parent, '/');
	if (!strcmp(location, "/") || !slash) return;
	slash[slash == parent] = 0;
	go_to(in_trash() ? home : parent, -1);
}

/* A path as one says it: home, home/Pictures, the trash */
static const char *path_said(const char *path, char out[PATH_SIZE]) {
	size_t n = strlen(home);
	if (trash[0] && !strcmp(path, trash)) return "trash";
	if (!strcmp(path, "/")) return "the whole phone";
	if (strncmp(path, home, n) || (path[n] && path[n] != '/')) return path;
	snprintf(out, PATH_SIZE, "home%.*s", PATH_SIZE - 8, path + n);
	return out;
}

/* ---- the work: one thing at a time, on a thread ------------------------------ */

enum work_kind { W_COPY, W_MOVE, W_TRASH, W_DELETE, W_RESTORE, W_EMPTY, W_MEASURE };
static struct {
	enum work_kind kind;
	GPtrArray *paths;
	char dest[PATH_SIZE];
	struct fo op;
	pthread_t thread;
	atomic_bool done;
	bool running;
	int good;
} work;

static void *work_run(void *data) {
	(void)data;
	struct fo *op = &work.op;
	if (work.kind == W_COPY || work.kind == W_MEASURE) {
		for (guint i = 0; i < work.paths->len; i++) fo_measure(op, work.paths->pdata[i]);
	}
	for (guint i = 0; i < work.paths->len && !atomic_load(&op->stop); i++) {
		const char *path = work.paths->pdata[i];
		bool ok = work.kind == W_COPY ? fo_copy_into(op, path, work.dest) :
			work.kind == W_MOVE ? fo_move_into(op, path, work.dest) :
			work.kind == W_TRASH ? fo_trash(op, path) :
			work.kind == W_DELETE ? fo_delete(op, path) :
			work.kind == W_RESTORE ? fo_restore(op, fo_base(path)) :
			work.kind == W_EMPTY ? fo_trash_delete(op, fo_base(path)) : true;
		work.good += ok;
	}
	atomic_store(&work.done, true);
	return NULL;
}

/* Takes `paths` over. */
static void work_start(enum work_kind kind, GPtrArray *paths, const char *dest) {
	if (work.running || !paths || !paths->len) {
		if (paths) g_ptr_array_unref(paths);
		return;
	}
	if (work.paths) g_ptr_array_unref(work.paths);
	work.kind = kind;
	work.paths = paths;
	work.good = 0;
	snprintf(work.dest, sizeof(work.dest), "%s", dest ? dest : "");
	memset(&work.op, 0, sizeof(work.op));
	atomic_store(&work.done, false);
	note[0] = 0;
	if (pthread_create(&work.thread, NULL, work_run, NULL) != 0) {
		snprintf(note, sizeof(note), "That could not be started.");
		return;
	}
	work.running = true;
	if (kind != W_MEASURE) zmc_busy(true);
	zmc_every(150, work_tick);
}

static void work_tick(void) {
	if (work.running && !atomic_load(&work.done)) {
		zmc_redraw();
		return;
	}
	zmc_every(0, NULL);
	if (!work.running) return;
	pthread_join(work.thread, NULL);
	work.running = false;
	zmc_busy(false);
	if (work.kind == W_MEASURE) { zmc_redraw(); return; }
	static const char *const did[] = { "copied", "moved", "in the trash", "deleted", "put back", "deleted" };
	int left = (int)work.paths->len - work.good;
	if (!left) {
		if (work.good != 1) snprintf(note, sizeof(note), "%d %s", work.good, did[work.kind]);
		else snprintf(note, sizeof(note), "%.200s: %s", fo_base(work.paths->pdata[0]), did[work.kind]);
	} else if (work.op.error == ECANCELED) {
		snprintf(note, sizeof(note), "Stopped: %d of %d %s.", work.good, (int)work.paths->len, did[work.kind]);
	} else {
		snprintf(note, sizeof(note), "%d of %d not done. %.200s: %s.", left, (int)work.paths->len, work.op.where, fo_words(work.op.error));
	}
	scan_location();
	if (work.kind == W_TRASH && left && work.op.error == EXDEV) {
		/* another disk has no trash here: ask before it is for good */
		static const char *const ask[] = { "delete for good", "keep" };
		snprintf(note, sizeof(note), "There is no trash for this place: what is deleted here can't be put back.");
		zmc.scroll = 0;
		show_menu(MENU_FOR_GOOD, -1, ask, 2);
	}
	zmc_redraw();
}

/* What an action is for: the selection, or the one thing held. */
static GPtrArray *targets(void) {
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	char path[PATH_SIZE];
	for (int i = 0; i < n_files; i++) {
		if (files[i].selected && path_for(files[i].name, path)) g_ptr_array_add(out, g_strdup(path));
	}
	if (!out->len && selected[0]) g_ptr_array_add(out, g_strdup(selected));
	return out;
}

static void select_none(void) {
	zmc_list_lock(true);
	for (int i = 0; i < n_files; i++) files[i].selected = false;
	n_selected = 0;
	selecting = false;
	files_revision++;
	zmc_list_lock(false);
}

static void pick_up(bool move) {
	if (held) g_ptr_array_unref(held);
	held = targets();
	held_move = move;
	note[0] = 0;
	select_none();
	if (!held->len) { g_ptr_array_unref(held); held = NULL; }
}

static bool has_suffix(const char *path, const char *suffix) {
	size_t a = strlen(path), b = strlen(suffix);
	return a >= b && strcasecmp(path + a - b, suffix) == 0;
}

static void menu_open_file(const char *path) {
	handlers_clear();
	menu_count = 0;
	char *content_type = g_content_type_guess(path, NULL, 0, NULL);
	char *mime = content_type ? g_content_type_get_mime_type(content_type) : NULL;
	snprintf(mime_type, sizeof(mime_type), "%s", mime ? mime : "application/octet-stream");
	GList *apps = g_app_info_get_all_for_type(mime_type);
	for (GList *it = apps; it && n_handlers < MAX_HANDLERS; it = it->next) {
		GAppInfo *app = it->data;
		if (!g_app_info_should_show(app) || !g_app_info_supports_files(app)) continue;
		handlers[n_handlers++] = g_object_ref(app);
	}
	g_list_free_full(apps, g_object_unref);
	if (content_type) g_free(content_type);
	if (mime) g_free(mime);
	size_t path_len = strnlen(path, sizeof(selected) - 1);
	memmove(selected, path, path_len);
	selected[path_len] = 0;
	if (!n_handlers) {
		menu_labels[0][0] = 0;
		menu_items[0] = "No app found for this file";
		menu_count = 1;
	} else {
		for (int i = 0; i < n_handlers; i++) {
			const char *name = g_app_info_get_display_name(handlers[i]);
			snprintf(menu_labels[i], sizeof(menu_labels[i]), "open with %s", name ? name : "application");
			menu_items[i] = menu_labels[i];
			snprintf(menu_labels[MAX_HANDLERS + i], sizeof(menu_labels[0]), "always use %s", name ? name : "application");
			menu_items[n_handlers + i] = menu_labels[MAX_HANDLERS + i];
		}
		menu_count = n_handlers * 2;
	}
	menu = MENU_OPEN;
	zmc_redraw();
}

static void child_start_install(const char *path) {
	job = fork();
	if (job == 0) {
		int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (null >= 0) { dup2(null, STDOUT_FILENO); dup2(null, STDERR_FILENO); close(null); }
		execlp("ztos-android", "ztos-android", "install", path, (char *)NULL);
		_exit(127);
	}
	job_done = false;
	job_ok = false;
	progress_started = zmc_now_ms();
	if (job < 0) job_done = true;
	else { zmc_every(90, install_tick); zmc_busy(true); }
	zmc_go(P_INSTALL, 1);
}

static void runtime_default_save(const char *runtime) {
	char config[PATH_SIZE], temporary[PATH_SIZE], line[512];
	const char *home = getenv("HOME");
	if (snprintf(config, sizeof(config), "%s/.config/ztos/android.conf", home ? home : "") >= (int)sizeof(config)) return;
	char *directory = g_path_get_dirname(config);
	if (directory) { g_mkdir_with_parents(directory, 0700); g_free(directory); }
	if (snprintf(temporary, sizeof(temporary), "%s.tmp.%ld", config, (long)getpid()) >= (int)sizeof(temporary)) return;
	FILE *source = fopen(config, "r"), *target = fopen(temporary, "w");
	if (!target) { if (source) fclose(source); return; }
	bool replaced = false;
	while (source && fgets(line, sizeof(line), source)) {
		if (strncmp(line, "default_runtime", 15) == 0) {
			fprintf(target, "default_runtime=%s\n", runtime);
			replaced = true;
		} else fputs(line, target);
	}
	if (source) fclose(source);
	if (!replaced) fprintf(target, "default_runtime=%s\n", runtime);
	if (fclose(target) == 0) rename(temporary, config);
	else unlink(temporary);
}

static void child_start_runtime_install(const char *path, const char *runtime, bool remember) {
	if (remember) {
		runtime_default_save(runtime);
	}
	job = fork();
	if (job == 0) {
		int null = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (null >= 0) { dup2(null, STDOUT_FILENO); dup2(null, STDERR_FILENO); close(null); }
		execlp("ztos-android", "ztos-android", "install", path, "--runtime", runtime, (char *)NULL);
		_exit(127);
	}
	job_done = false; job_ok = false; progress_started = zmc_now_ms();
	if (job < 0) job_done = true;
	else { zmc_every(90, install_tick); zmc_busy(true); }
	zmc_go(P_INSTALL, 1);
}

static void child_start_inspect(const char *path) {
	int pipefd[2];
	if (pipe2(pipefd, O_CLOEXEC) < 0) { child_start_install(path); return; }
	pid_t pid = fork();
	if (pid == 0) {
		close(pipefd[0]);
		dup2(pipefd[1], STDOUT_FILENO);
		close(pipefd[1]);
		execlp("ztos-android", "ztos-android", "inspect", path, (char *)NULL);
		_exit(127);
	}
	close(pipefd[1]);
	if (pid < 0) { close(pipefd[0]); child_start_install(path); return; }
	char result[512] = {0};
	ssize_t n = read(pipefd[0], result, sizeof(result) - 1);
	close(pipefd[0]);
	int status = 0;
	waitpid(pid, &status, 0);
	if (n <= 0 || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		child_start_install(path);
		return;
	}
	result[strcspn(result, "\r\n")] = 0;
	char *last = strrchr(result, '\t');
	bool installed = last && strcmp(last + 1, "installed") == 0;
	if (installed) {
		size_t path_len = strnlen(path, sizeof(selected) - 1);
		memmove(selected, path, path_len);
		selected[path_len] = 0;
		menu_items[0] = "Install with ztOS runtime (ATL)";
		menu_items[1] = "Install with Waydroid";
		menu_items[2] = "ATL, remember as default";
		menu_items[3] = "Waydroid, remember as default";
		menu_items[4] = "cancel";
		menu_count = 5;
		menu = MENU_APK_INSTALL;
		zmc_redraw();
	} else {
		size_t path_len = strnlen(path, sizeof(selected) - 1);
		memcpy(selected, path, path_len); selected[path_len] = 0;
		menu_items[0] = "Install with ztOS runtime (ATL)";
		menu_items[1] = "Install with Waydroid";
		menu_items[2] = "ATL, remember as default";
		menu_items[3] = "Waydroid, remember as default";
		menu_items[4] = "cancel"; menu_count = 5; menu = MENU_APK_INSTALL; zmc_redraw();
	}
}

static void launch_handler(int index, bool set_default) {
	if (index < 0 || index >= n_handlers) return;
	GError *error = NULL;
	if (set_default && !g_app_info_set_as_default_for_type(handlers[index], mime_type, &error)) {
		g_clear_error(&error);
		return;
	}
	GFile *file = g_file_new_for_path(selected);
	GList *files_to_open = g_list_append(NULL, file);
	g_app_info_launch(handlers[index], files_to_open, NULL, &error);
	if (error) g_error_free(error);
	g_list_free(files_to_open);
	g_object_unref(file);
	menu = MENU_NONE;
	handlers_clear();
	zmc_redraw();
}



/* ---- menus ------------------------------------------------------------------ */

static void menu_close(void) {
	menu = MENU_NONE;
	menu_row = -1;
	handlers_clear();
	zmc_list_freeze(false);
	zmc_redraw();
}

static void show_menu(enum menu_kind kind, int row, const char *const *items, int count) {
	for (int i = 0; i < count; i++) menu_items[i] = items[i];
	menu_count = count;
	menu_row = row;
	menu = kind;
	zmc_list_freeze(true);	/* (it lies over the list where that stands) */
	zmc_redraw();
}

static const char *const ITEM_MENU[] = { "select", "rename", "move", "copy", "delete", "details", "open with" };
static const char *const MANY_MENU[] = { "move", "copy", "delete" };
static const char *const TRASH_MENU[] = { "put back", "delete for good" };

static void name_begin(bool folder) {
	name_new = folder;
	name_note[0] = 0;
	snprintf(name_text, sizeof(name_text), "%s", folder ? "" : fo_base(selected));
	typing = true;
	zmc_go(P_NAME, 1);
	zmc_keyboard(true);
}

static void name_leave(void) {
	typing = false;
	zmc_keyboard(false);
	zmc_go(P_LIST, -1);
}

static void name_done(void) {
	char to[PATH_SIZE];
	if (!fo_name_ok(name_text) || !path_for(name_text, to)) {
		snprintf(name_note, sizeof(name_note), "%s", name_text[0] ? "A name can't have a / in it." : "It needs a name.");
		return;
	}
	bool ok = name_new ? mkdir(to, 0755) == 0 : !strcmp(selected, to) || fo_rename(selected, to);
	if (!ok) {
		snprintf(name_note, sizeof(name_note), "Not done: %s.", fo_words(errno));
		return;
	}
	note[0] = 0;
	scan_location();
	name_leave();
}

static void details(void) {
	GPtrArray *one = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(one, g_strdup(selected));
	work_start(W_MEASURE, one, NULL);
	zmc_go(P_DETAILS, 1);
}

/* ---- drawing ---------------------------------------------------------------- */

static void grey(cairo_t *cr) {
	cairo_set_source_rgb(cr, 0.6, 0.6, 0.6);
}

static void item_picture(cairo_t *cr, const struct file_item *f, double x, double y) {
	if (f->directory) {
		zmc_accent(cr);
		cairo_rectangle(cr, x, y + 3, 14, 6);
		cairo_rectangle(cr, x, y + 7, 34, 23);
		cairo_fill(cr);
		return;
	}
	zmc_fg(cr);
	cairo_set_line_width(cr, 1.6);
	cairo_move_to(cr, x + 5, y + 1);
	cairo_line_to(cr, x + 21, y + 1);
	cairo_line_to(cr, x + 29, y + 9);
	cairo_line_to(cr, x + 29, y + 32);
	cairo_line_to(cr, x + 5, y + 32);
	cairo_close_path(cr);
	cairo_move_to(cr, x + 21, y + 1);
	cairo_line_to(cr, x + 21, y + 9);
	cairo_line_to(cr, x + 29, y + 9);
	cairo_stroke(cr);
}

static void when_said(time_t t, char out[32]) {
	struct tm tm;
	time_t now = time(NULL);
	if (!localtime_r(&t, &tm)) { out[0] = 0; return; }
	strftime(out, 32, now - t < 300 * 86400 && now >= t ? "%e %b, %H:%M" : "%e %b %Y", &tm);
}

static void draw_row(cairo_t *cr, int row) {
	const struct file_item *f = &files[row];
	double x = MARGIN;
	if (selecting) {
		zmc_fg(cr);
		cairo_set_line_width(cr, 2);
		cairo_rectangle(cr, x + 1, 13, 22, 22);
		cairo_stroke(cr);
		if (f->selected) {
			zmc_accent(cr);
			cairo_rectangle(cr, x + 5, 17, 14, 14);
			cairo_fill(cr);
		}
		x += 36;
	}
	item_picture(cr, f, x, 8);
	x += 46;
	char size[48], when[32], line[PATH_SIZE + 32], said[PATH_SIZE];
	zmc_fg(cr);
	zmc_text_line(cr, f->name, FONT_SEMILIGHT, 20, x, 2, zmc.width - x - 12);
	when_said(f->changed, when);
	human_size(f->size, size);
	if (f->from) snprintf(line, sizeof(line), "from %s", path_said(f->from, said));
	else if (f->directory) snprintf(line, sizeof(line), "%s, %s", f->link ? "link to a folder" : "folder", when);
	else snprintf(line, sizeof(line), "%s, %s", size, when);
	grey(cr);
	zmc_text_line(cr, line, FONT_REGULAR, 12.5, x, 29, zmc.width - x - 12);
}

static bool row_hit(int row, double x, double y, struct zmc_hit *hit) {
	(void)x; (void)y;
	*hit = (struct zmc_hit){ .x = 0, .y = 0, .w = zmc.width, .h = ROW_H - 4, .action = ACT_ITEM, .arg = row };
	return true;
}

static double draw_list(cairo_t *cr) {
	double y = zmc_header(cr, pick == PICK_SAVE ? "save" : pick ? "choose" : in_trash() ? "trash" : "files");
	char said[PATH_SIZE], line[PATH_SIZE + 200];
	double w = zmc.width - 2 * MARGIN, step = fmin(80, (w - 44) / 4.0), cx = MARGIN + 24;
	if (pick && pick_title && pick_title[0]) {
		zmc_fg(cr);
		zmc_text_line(cr, pick_title, FONT_REGULAR, 15, MARGIN, y - 6, w);
		y += 20;
	}
	grey(cr);
	zmc_text_line(cr, path_said(location, said), FONT_REGULAR, 14, MARGIN, y - 6, w);
	y += 22;

	if (work.running && work.kind != W_MEASURE) {
		static const char *const doing[] = { "copying", "moving", "to the trash", "deleting", "putting back", "deleting" };
		char a[48], b[48];
		long long total = atomic_load(&work.op.total), bytes = atomic_load(&work.op.bytes);
		human_size(bytes, a);
		human_size(total, b);
		if (total) snprintf(line, sizeof(line), "%s: %s of %s", doing[work.kind], a, b);
		else if (bytes) snprintf(line, sizeof(line), "%s: %s", doing[work.kind], a);
		else snprintf(line, sizeof(line), "%s: %d done", doing[work.kind], atomic_load(&work.op.items));
		zmc_fg(cr);
		zmc_text_line(cr, line, FONT_REGULAR, 16, MARGIN, y, w);
		if (total) {
			cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
			cairo_rectangle(cr, MARGIN, y + 28, w, 4);
			cairo_fill(cr);
			zmc_accent(cr);
			cairo_rectangle(cr, MARGIN, y + 28, w * fmin(1, (double)bytes / total), 4);
			cairo_fill(cr);
		}
		y = zmc_button(cr, MARGIN, y + 42, w, "stop", ACT_STOP, 0) + 14;
	} else if (selecting) {
		zmc_fg(cr);
		zmc_round_button(cr, cx, y, "cancel", "done", ACT_SELECT_END, 0);
		zmc_round_button(cr, cx + step, y, "add", "all", ACT_ALL, 0);
		if (pick) {
			if (n_selected) zmc_round_button(cr, cx + 2 * step, y, "save", "choose", ACT_CHOOSE, 0);
		} else if (in_trash()) {
			zmc_round_button(cr, cx + 2 * step, y, "back", "put back", ACT_RESTORE, 0);
			zmc_round_button(cr, cx + 3 * step, y, "delete", "for good", ACT_DELETE, 0);
		} else {
			zmc_round_button(cr, cx + 2 * step, y, "send", "move", ACT_MOVE, 0);
			zmc_round_button(cr, cx + 3 * step, y, "save", "copy", ACT_COPY, 0);
			zmc_round_button(cr, cx + 4 * step, y, "delete", "delete", ACT_DELETE, 0);
		}
		y += 80;
		snprintf(line, sizeof(line), "%d selected", n_selected);
		zmc_accent(cr);
		zmc_text_line(cr, line, FONT_REGULAR, 14, MARGIN, y, w);
		y += 28;
	} else {
		if (held && !pick && !in_trash()) {
			if (held->len == 1) snprintf(line, sizeof(line), "%s: %.200s", held_move ? "to move" : "to copy", fo_base(held->pdata[0]));
			else snprintf(line, sizeof(line), "%s: %d things", held_move ? "to move" : "to copy", (int)held->len);
			zmc_accent(cr);
			zmc_text_line(cr, line, FONT_REGULAR, 14, MARGIN, y, w);
			zmc_button(cr, MARGIN, y + 26, (w - 12) / 2, "put here", ACT_PUT, 0);
			y = zmc_button(cr, MARGIN + (w + 12) / 2, y + 26, (w - 12) / 2, "never mind", ACT_PUT_NOT, 0) + 14;
		}
		if (pick == PICK_SAVE) {
			y = zmc_textbox(cr, y, "Name", name_text, typing, ACT_NAME, 0);
			y = zmc_button(cr, MARGIN, y, w, "save here", ACT_CHOOSE, 0) + 14;
		} else if (pick == PICK_FOLDER) {
			y = zmc_button(cr, MARGIN, y, w, "choose this folder", ACT_CHOOSE, 0) + 14;
		}
		int at = 0;
		zmc_fg(cr);
		if (can_go_up()) zmc_round_button(cr, cx + at++ * step, y, "back", "up", ACT_UP, 0);
		if (in_trash()) {
			if (n_files) zmc_round_button(cr, cx + at++ * step, y, "delete", "empty", ACT_EMPTY, 0);
		} else if (pick != PICK_OPEN && pick != PICK_OPEN_MULTIPLE) {
			zmc_round_button(cr, cx + at++ * step, y, "add", "new folder", ACT_NEW, 0);
		}
		if (n_files && (!pick || pick == PICK_OPEN_MULTIPLE)) zmc_round_button(cr, cx + at++ * step, y, "edit", "select", ACT_SELECT, 0);
		zmc_round_button(cr, cx + at++ * step, y, "keypad", "places", ACT_PLACES, 0);
		y += 84;
	}
	if (note[0]) {
		zmc_accent(cr);
		y += zmc_text(cr, note, FONT_REGULAR, 14, MARGIN, y - 2, w) + 12;
	}
	if (pick && pick_filter && pick_filter[0] && pick != PICK_FOLDER) {
		zmc_accent(cr);
		zmc_text(cr, pick_all ? "show only what fits" : "show every file", FONT_REGULAR, 15, MARGIN, y, 0);
		zmc_add_hit(0, y - 6, zmc.width, 34, ACT_FILTER, 0);
		y += 36;
	}
	if (!n_files) {
		grey(cr);
		snprintf(line, sizeof(line), "%s", scan_error ? "This folder can't be opened: " : in_trash() ? "The trash is empty." : "Nothing here.");
		if (scan_error) strcat(line, fo_words(scan_error));
		y += zmc_text(cr, line, FONT_REGULAR, 15, MARGIN, y, w) + 20;
	}
	double top = y;
	struct zmc_list list = { .count = n_files, .row_h = ROW_H, .revision = files_revision, .draw_row = draw_row, .row_hit = row_hit };
	y = zmc_list(cr, y, &list);
	if (menu != MENU_NONE && menu_count > 0) {
		zmc_menu(cr, menu_row >= 0 ? top + menu_row * ROW_H + 50 : zmc.scroll + zmc.height * 0.4,
			menu_items, menu_count, ACT_MENU, ACT_CANCEL);
	}
	return y + 24;
}

/* ---- places ------------------------------------------------------------------ */

struct place { char title[96], detail[96], path[PATH_SIZE]; };
static struct place places[24];
static int n_places;

static void place_add(const char *title, const char *detail, const char *path) {
	struct stat st;
	if (n_places >= (int)G_N_ELEMENTS(places) || stat(path, &st) < 0 || !S_ISDIR(st.st_mode)) return;
	struct place *p = &places[n_places++];
	snprintf(p->title, sizeof(p->title), "%.95s", title);
	snprintf(p->detail, sizeof(p->detail), "%.95s", detail);
	snprintf(p->path, sizeof(p->path), "%s", path);
}

static void places_find(void) {
	static const char *const own[] = { "Downloads", "Documents", "Pictures", "Music", "Videos" };
	char path[PATH_SIZE], room[64], free_said[48];
	struct statvfs fs;
	n_places = 0;
	room[0] = 0;
	if (statvfs(home, &fs) == 0) {
		human_size((off_t)fs.f_bavail * (off_t)fs.f_frsize, free_said);
		snprintf(room, sizeof(room), "%s free", free_said);
	}
	place_add("home", room, home);
	for (int i = 0; i < 5; i++) if (fo_join(path, home, own[i])) place_add(own[i], "home", path);
	if (fo_join(path, home, "Android")) place_add("Android", "what Android apps see as the phone's storage", path);
	/* cards and sticks: what is mounted under these */
	const char *const roots[] = { "/run/media", "/media", "/mnt" };
	for (int r = 0; r < 3; r++) {
		DIR *dir = opendir(roots[r]);
		struct dirent *e;
		while (dir && (e = readdir(dir))) {
			if (e->d_name[0] == '.' || !fo_join(path, roots[r], e->d_name)) continue;
			if (r == 0) {	/* /run/media/USER/NAME */
				DIR *user = opendir(path);
				struct dirent *u;
				char deep[PATH_SIZE];
				while (user && (u = readdir(user))) if (u->d_name[0] != '.' && fo_join(deep, path, u->d_name)) place_add(u->d_name, "card or USB stick", deep);
				if (user) closedir(user);
			} else {
				place_add(e->d_name, "card or USB stick", path);
			}
		}
		if (dir) closedir(dir);
	}
	place_add("the whole phone", "ztOS's own files: look, but take care", "/");
	if (!pick && trash[0]) place_add("trash", "deleted things, until you empty it", trash);
}

static double draw_places(cairo_t *cr) {
	double y = zmc_header(cr, "places");
	for (int i = 0; i < n_places; i++) y = zmc_entry(cr, y, places[i].title, places[i].detail, ACT_PLACE, i);
	static const char *const sorts[] = { "name", "newest first", "largest first" };
	y = zmc_choice(cr, y + 14, "Sort by", sorts[sort_by], ACT_SORT);
	y = zmc_switch(cr, y, "Show hidden files", show_hidden, ACT_HIDDEN);
	return y + 24;
}

static double draw_name(cairo_t *cr) {
	double y = zmc_header(cr, name_new ? "new folder" : "rename");
	y = zmc_textbox(cr, y, "Name", name_text, typing, ACT_NAME, 0);
	if (name_note[0]) {
		zmc_accent(cr);
		y += zmc_text(cr, name_note, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 12;
	}
	return zmc_button(cr, MARGIN, y + 4, zmc.width - 2 * MARGIN, name_new ? "make" : "rename", ACT_NAME_DONE, 0) + 24;
}

static double draw_details(cairo_t *cr) {
	double y = zmc_header(cr, "details");
	struct stat st;
	char value[PATH_SIZE + 64], size[48], when[32], said[PATH_SIZE], parent[PATH_SIZE];
	y = zmc_field(cr, y, "name", fo_base(selected));
	if (stat(selected, &st) < 0 && lstat(selected, &st) < 0) return zmc_field(cr, y, "status", fo_words(errno));
	if (S_ISDIR(st.st_mode)) {
		snprintf(value, sizeof(value), "folder");
	} else {
		char *type = g_content_type_guess(selected, NULL, 0, NULL), *words = type ? g_content_type_get_description(type) : NULL;
		snprintf(value, sizeof(value), "%.200s", words ? words : "file");
		g_free(type);
		g_free(words);
	}
	y = zmc_field(cr, y, "kind", value);
	bool counting = work.running && work.kind == W_MEASURE;
	human_size(S_ISDIR(st.st_mode) ? (off_t)atomic_load(&work.op.total) : st.st_size, size);
	snprintf(value, sizeof(value), "%s%s", size, counting ? ", still counting" : "");
	y = zmc_field(cr, y, "size", value);
	when_said(st.st_mtime, when);
	y = zmc_field(cr, y, "changed", when);
	snprintf(parent, sizeof(parent), "%.*s", (int)(fo_base(selected) - selected - 1), selected);
	y = zmc_field(cr, y, "in", path_said(parent[0] ? parent : "/", said));
	char target[PATH_SIZE];
	ssize_t n = readlink(selected, target, sizeof(target) - 1);
	if (n > 0) {
		target[n] = 0;
		y = zmc_field(cr, y, "a link to", target);
	}
	return zmc_field(cr, y, "you may", access(selected, W_OK) == 0 ? "read and change it" : access(selected, R_OK) == 0 ? "only read it" : "not open it") + 24;
}

static double render(cairo_t *cr, int page) {
	if (page == P_INSTALL) {
		double y = zmc_header(cr, "installing");
		zmc_field(cr, y, "status", "Installing with ztOSAndroidRuntimeV1");
		cairo_set_source_rgb(cr, 0.35, 0.35, 0.35);
		cairo_rectangle(cr, 16, 220, zmc.width - 32, 8);
		cairo_fill(cr);
		if (job_done && job_ok) zmc_accent(cr);
		else cairo_set_source_rgb(cr, (zmc.accent >> 16 & 255) / 255.0,
			(zmc.accent >> 8 & 255) / 255.0, (zmc.accent & 255) / 255.0);
		double width = zmc.width - 32;
		if (job_done) cairo_rectangle(cr, 16, 220, width, 8);
		else {
			double phase = (double)((zmc_now_ms() - progress_started) % 1400) / 1400.0;
			double segment = width * 0.28;
			cairo_rectangle(cr, 16 + (width - segment) * phase, 220, segment, 8);
		}
		cairo_fill(cr);
		if (job_done) {
			zmc_fg(cr);
			zmc_text(cr, job_ok ? "installed" : "installation failed", FONT_REGULAR, 18, 16, 250, 0);
			zmc_button(cr, 16, 300, zmc.width - 32, "done", ACT_INSTALL_DONE, 0);
		}
		return 360;
	}
	return page == P_NAME ? draw_name(cr) : page == P_DETAILS ? draw_details(cr) : page == P_PLACES ? draw_places(cr) : draw_list(cr);
}

/* ---- choosing for another app -------------------------------------------------- */

static void pick_finish(GPtrArray *paths) {
	char part[PATH_SIZE];
	snprintf(part, sizeof(part), "%.4080s.part", pick_out);
	FILE *f = fopen(part, "w");
	for (guint i = 0; f && i < paths->len; i++) fwrite(paths->pdata[i], 1, strlen(paths->pdata[i]) + 1, f);
	if (f && fclose(f) == 0) rename(part, pick_out);
	g_ptr_array_unref(paths);
	zmc_keyboard(false);
	zmc_quit();
}

static void pick_one(const char *path) {
	GPtrArray *one = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(one, g_strdup(path));
	pick_finish(one);
}

static void pick_choose(bool replace) {
	char to[PATH_SIZE];
	struct stat st;
	if (pick == PICK_FOLDER) { pick_one(location); return; }
	if (pick == PICK_OPEN_MULTIPLE) { selected[0] = 0; pick_finish(targets()); return; }
	if (!fo_name_ok(name_text) || !path_for(name_text, to)) {
		snprintf(note, sizeof(note), "%s", name_text[0] ? "A name can't have a / in it." : "It needs a name.");
	} else if (access(location, W_OK) < 0) {
		snprintf(note, sizeof(note), "Nothing can be saved here: %s.", fo_words(errno));
	} else if (stat(to, &st) == 0 && S_ISDIR(st.st_mode)) {
		snprintf(note, sizeof(note), "There is a folder of that name here.");
	} else if (lstat(to, &st) == 0 && !replace) {
		static const char *const ask[] = { "replace that file", "choose another name" };
		show_menu(MENU_REPLACE, -1, ask, 2);
	} else {
		pick_one(to);
	}
}

/* ---- what a finger does -------------------------------------------------------- */

static void toggle_row(int i) {
	if (pick && files[i].directory) return;
	zmc_list_lock(true);
	files[i].selected = !files[i].selected;
	n_selected += files[i].selected ? 1 : -1;
	files_revision++;
	zmc_list_lock(false);
}

static void menu_chosen(int arg) {
	enum menu_kind kind = menu;
	if (kind == MENU_OPEN) {
		if (n_handlers && arg < n_handlers) launch_handler(arg, false);
		else if (n_handlers) launch_handler(arg - n_handlers, true);
		menu_close();
		return;
	}
	bool many = kind == MENU_ITEM && menu_items[0] == MANY_MENU[0];
	menu_close();
	if (kind == MENU_APK_INSTALL) {
		if (arg >= 0 && arg < 4) child_start_runtime_install(selected, arg % 2 ? "waydroid" : "atl", arg >= 2);
	} else if (kind == MENU_REPLACE) {
		if (arg == 0) pick_choose(true);
	} else if (kind == MENU_FOR_GOOD) {
		if (arg != 0) { note[0] = 0; return; }
		/* what the trash could not take, or what was chosen in the trash */
		if (in_trash()) work_start(W_EMPTY, targets(), NULL);
		else if (work.paths) {
			GPtrArray *left = g_ptr_array_new_with_free_func(g_free);
			struct stat st;
			for (guint i = 0; i < work.paths->len; i++) {
				if (lstat(work.paths->pdata[i], &st) == 0) g_ptr_array_add(left, g_strdup(work.paths->pdata[i]));
			}
			work_start(W_DELETE, left, NULL);
		}
	} else if (kind == MENU_EMPTY) {
		if (arg != 0) return;
		GPtrArray *all = g_ptr_array_new_with_free_func(g_free);
		char path[PATH_SIZE];
		for (int i = 0; i < n_files; i++) if (path_for(files[i].name, path)) g_ptr_array_add(all, g_strdup(path));
		work_start(W_EMPTY, all, NULL);
	} else if (kind == MENU_TRASHED) {
		static const char *const ask[] = { "yes, for good", "keep" };
		if (arg == 0) work_start(W_RESTORE, targets(), NULL);
		else show_menu(MENU_FOR_GOOD, -1, ask, 2);
	} else if (kind == MENU_ITEM) {
		if (many) arg += 2;
		if (arg == 0) {
			zmc_list_lock(true);
			selecting = true;
			files_revision++;
			zmc_list_lock(false);
			for (int i = 0; i < n_files; i++) if (!strcmp(files[i].name, fo_base(selected))) toggle_row(i);
		} else if (arg == 1) name_begin(false);
		else if (arg == 2 || arg == 3) pick_up(arg == 2);
		else if (arg == 4) work_start(W_TRASH, targets(), NULL);
		else if (arg == 5) details();
		else menu_open_file(selected);
	}
}

static void activate(int action, int arg) {
	static const char *const sure[] = { "yes, for good", "keep" };
	if (zmc.page == P_LIST && typing && action != ACT_NAME) { typing = false; zmc_keyboard(false); }
	switch (action) {
	case ACT_CANCEL: menu_close(); return;
	case ACT_INSTALL_DONE: job_done = false; zmc_go(P_LIST, -1); return;
	case ACT_MENU: menu_chosen(arg); break;
	case ACT_UP: go_parent(); return;
	case ACT_NEW: name_begin(true); return;
	case ACT_NAME: typing = true; zmc_keyboard(true); break;
	case ACT_NAME_DONE: name_done(); break;
	case ACT_STOP: atomic_store(&work.op.stop, true); break;
	case ACT_SELECT:
		zmc_list_lock(true);
		selecting = true;
		files_revision++;
		zmc_list_lock(false);
		note[0] = 0;
		break;
	case ACT_SELECT_END: select_none(); break;
	case ACT_ALL: {
		bool all = true;
		for (int i = 0; i < n_files; i++) all = all && (files[i].selected || (pick && files[i].directory));
		for (int i = 0; i < n_files; i++) if (files[i].selected == all) toggle_row(i);
		break;
	}
	case ACT_MOVE: case ACT_COPY: selected[0] = 0; if (n_selected) pick_up(action == ACT_MOVE); break;
	case ACT_RESTORE: selected[0] = 0; if (n_selected) work_start(W_RESTORE, targets(), NULL); break;
	case ACT_DELETE:
		selected[0] = 0;
		if (!n_selected) break;
		if (in_trash()) show_menu(MENU_FOR_GOOD, -1, sure, 2);
		else work_start(W_TRASH, targets(), NULL);
		break;
	case ACT_EMPTY: show_menu(MENU_EMPTY, -1, sure, 2); break;
	case ACT_PUT:
		if (held && !work.running) { work_start(held_move ? W_MOVE : W_COPY, held, location); held = NULL; }
		break;
	case ACT_PUT_NOT: if (held) g_ptr_array_unref(held); held = NULL; break;
	case ACT_PLACES: places_find(); zmc_go(P_PLACES, 1); return;
	case ACT_PLACE: if (arg >= 0 && arg < n_places) go_to(places[arg].path, 1); return;
	case ACT_HIDDEN: show_hidden = !show_hidden; scan_location(); break;
	case ACT_SORT: sort_by = (sort_by + 1) % 3; scan_location(); break;
	case ACT_FILTER: pick_all = !pick_all; scan_location(); break;
	case ACT_CHOOSE: pick_choose(false); break;
	case ACT_ITEM:
		if (arg < 0 || arg >= n_files) return;
		if (selecting && !(pick && files[arg].directory)) { toggle_row(arg); break; }
		if (!path_for(files[arg].name, selected)) return;
		note[0] = 0;
		if (in_trash()) { show_menu(MENU_TRASHED, arg, TRASH_MENU, 2); break; }
		if (files[arg].directory) { go_to(selected, 1); return; }
		if (pick == PICK_SAVE) { snprintf(name_text, sizeof(name_text), "%s", files[arg].name); break; }
		if (pick) { pick_one(selected); return; }
		menu_row = arg;
		if (has_suffix(selected, ".apk")) child_start_inspect(selected);
		else {
			menu_open_file(selected);
			if (n_handlers == 1) { launch_handler(0, false); menu_close(); }
		}
		if (menu != MENU_NONE) zmc_list_freeze(true);
		break;
	default: return;
	}
	zmc_redraw();
}

static bool hold(int action, int arg) {
	if (action != ACT_ITEM || arg < 0 || arg >= n_files || pick || work.running) return false;
	if (selecting) {
		if (in_trash() || !files[arg].selected) return false;
		selected[0] = 0;
		show_menu(MENU_ITEM, arg, MANY_MENU, 3);
		return true;
	}
	if (!path_for(files[arg].name, selected)) return false;
	note[0] = 0;
	if (in_trash()) show_menu(MENU_TRASHED, arg, TRASH_MENU, 2);
	else show_menu(MENU_ITEM, arg, ITEM_MENU, files[arg].directory ? 6 : 7);
	return true;
}

static void typed(const char *text) {
	if (!typing) return;
	size_t len = strlen(name_text);
	name_note[0] = 0;
	if (text[0] == '\b') {
		while (len > 0 && ((unsigned char)name_text[len - 1] & 0xc0) == 0x80) len--;
		name_text[len > 0 ? len - 1 : 0] = 0;
	} else if (text[0] == '\n') {
		if (zmc.page == P_NAME) name_done();
		else { typing = false; zmc_keyboard(false); }
	} else if (len + strlen(text) <= NAME_MAX) {
		strcat(name_text, text);
	}
}

static bool back(void) {
	if (menu != MENU_NONE) { menu_close(); return true; }
	if (job > 0 && !job_done) return true;
	if (zmc.page == P_NAME) { name_leave(); return true; }
	if (zmc.page == P_INSTALL) { job_done = false; zmc_go(P_LIST, -1); return true; }
	if (zmc.page == P_DETAILS) { atomic_store(&work.op.stop, true); zmc_go(P_LIST, -1); return true; }
	if (zmc.page == P_PLACES) { zmc_go(P_LIST, -1); return true; }
	if (typing) { typing = false; zmc_keyboard(false); zmc_redraw(); return true; }
	if (selecting) { select_none(); zmc_redraw(); return true; }
	if (strcmp(location, home) && strcmp(location, "/")) { go_parent(); return true; }
	return false;
}

static void install_tick(void) {
	if (job > 0 && !job_done) {
		pid_t result = waitpid(job, &job_status, WNOHANG);
		if (result == job) {
			job_done = true;
			job_ok = WIFEXITED(job_status) && WEXITSTATUS(job_status) == 0;
			job = -1;
			zmc_busy(false);
			zmc_every(job_done ? 250 : 90, install_tick);
		}
	}
	if (job_done && zmc_now_ms() - progress_started > 3000) zmc_every(0, NULL);
	zmc_redraw();
}


static struct zmc_app app = {
	.app_id = "ztfiles", .title = "Files", .caps = "YOUR FILES",
	.render = render, .activate = activate, .back = back, .hold = hold, .text = typed,
};

int main(int argc, char **argv) {
	const char *env_home = getenv("HOME");
	char info[PATH_SIZE];
	struct stat st;
	if (argc == 2 && !strcmp(argv[1], "--portal")) return portal_main();
	snprintf(home, sizeof(home), "%s", env_home && env_home[0] ? env_home : "/home/alarm");
	snprintf(location, sizeof(location), "%s", home);
	if (!fo_trash_dir(trash, info)) trash[0] = 0;
	if (argc == 8 && !strcmp(argv[1], "--pick")) {
		pick = !strcmp(argv[2], "save") ? PICK_SAVE : !strcmp(argv[2], "folder") ? PICK_FOLDER :
			!strcmp(argv[2], "open-multiple") ? PICK_OPEN_MULTIPLE : PICK_OPEN;
		pick_out = argv[3];
		pick_title = argv[4];
		snprintf(name_text, sizeof(name_text), "%.255s", fo_base(argv[5]));
		pick_filter = argv[6];
		if (argv[7][0] == '/' && stat(argv[7], &st) == 0 && S_ISDIR(st.st_mode)) snprintf(location, sizeof(location), "%s", argv[7]);
		app.app_id = "ztfiles-pick";
		app.caps = "FOR ANOTHER APP";
		scan_location();
		return zmc_run(&app, P_LIST);
	}
	if (argc > 1 && argv[1][0] == '/') {
		const char *path = argv[1];
		if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
			snprintf(location, sizeof(location), "%s", path);
			scan_location();
			return zmc_run(&app, P_LIST);
		}
		const char *slash = strrchr(path, '/');
		snprintf(location, sizeof(location), "%.*s", slash == path ? 1 : (int)(slash - path), path);
		scan_location();
		if (has_suffix(path, ".apk")) child_start_inspect(path);
		else menu_open_file(path);
		return zmc_run(&app, P_LIST);
	}
	scan_location();
	return zmc_run(&app, P_LIST);
}
