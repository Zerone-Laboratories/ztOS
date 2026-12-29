// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * What the Files app does to files: copy, move, rename, trash, restore, delete.
 *
 * Nothing here ever replaces a file that is there: a copy or a move that meets
 * the same name takes "name (2)", a rename is refused. A copy that fails takes
 * away what it had made of that item; a move to another disk deletes the
 * original only once all of it is copied. Links are copied as links and never
 * followed. The trash is the desktops' own (~/.local/share/Trash).
 *
 * All of it may run on a thread: `op` carries the progress and the wish to stop.
 */
#ifndef ZTFILES_FILEOPS_H
#define ZTFILES_FILEOPS_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define FO_PATH 4096

struct fo {
	atomic_llong bytes;	/* copied so far */
	atomic_llong total;	/* to copy, when known */
	atomic_int items;	/* files done */
	atomic_bool stop;	/* set to give up */
	int error;		/* the first errno met, 0 if none */
	char where[NAME_MAX + 1];	/* and the name it was met at */
};

static bool fo_fail(struct fo *op, int error, const char *path) {
	if (!op->error) {
		op->error = error ? error : EIO;
		const char *slash = strrchr(path, '/');
		snprintf(op->where, sizeof(op->where), "%.255s", slash && slash[1] ? slash + 1 : path);
	}
	return false;
}

static bool fo_join(char out[FO_PATH], const char *dir, const char *name) {
	int n = snprintf(out, FO_PATH, "%s%s%s", dir, !strcmp(dir, "/") ? "" : "/", name);
	return n > 0 && n < FO_PATH;
}

static const char *fo_base(const char *path) {
	const char *slash = strrchr(path, '/');
	return slash ? slash + 1 : path;
}

/* A name one can give: not empty, no slash, not "." or "..", not too long. */
static bool fo_name_ok(const char *name) {
	return name[0] && strlen(name) <= NAME_MAX && !strchr(name, '/') && strcmp(name, ".") && strcmp(name, "..");
}

/* `name` in `dir`, or "name (2).ext" and on if there is one already. */
static bool fo_free_name(const char *dir, const char *name, int from, char out[FO_PATH], int *used) {
	struct stat st;
	const char *dot = strrchr(name, '.');
	if (dot && dot > name + 4 && !strncmp(dot - 4, ".tar", 4)) dot -= 4;
	size_t stem = dot && dot != name ? (size_t)(dot - name) : strlen(name);
	for (int i = from; i < 10000; i++) {
		char tail[24], candidate[2 * NAME_MAX + 32];
		if (i <= 1) tail[0] = 0;
		else snprintf(tail, sizeof(tail), " (%d)", i);
		size_t keep = stem, rest = strlen(name + stem) + strlen(tail);
		if (rest > NAME_MAX) return false;
		if (keep + rest > NAME_MAX) {
			keep = NAME_MAX - rest;
			while (keep > 0 && ((unsigned char)name[keep] & 0xc0) == 0x80) keep--;	/* (whole characters) */
		}
		snprintf(candidate, sizeof(candidate), "%.*s%s%s", (int)keep, name, tail, name + stem);
		if (!fo_join(out, dir, candidate)) return false;
		if (lstat(out, &st) < 0 && errno == ENOENT) {
			if (used) *used = i;
			return true;
		}
	}
	return false;
}

/* Is `path` inside `dir`, or `dir` itself, links and all resolved? */
static bool fo_inside(const char *path, const char *dir) {
	char a[PATH_MAX], b[PATH_MAX];
	if (!realpath(path, a) || !realpath(dir, b)) return false;
	size_t n = strlen(b);
	return !strcmp(b, "/") || (!strncmp(a, b, n) && (a[n] == 0 || a[n] == '/'));
}

static void fo_measure(struct fo *op, const char *path) {
	struct stat st;
	if (atomic_load(&op->stop) || lstat(path, &st) < 0) return;
	if (S_ISREG(st.st_mode)) atomic_fetch_add(&op->total, st.st_size);
	if (!S_ISDIR(st.st_mode)) return;
	DIR *dir = opendir(path);
	struct dirent *e;
	while (dir && (e = readdir(dir))) {
		char child[FO_PATH];
		if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..") && fo_join(child, path, e->d_name)) fo_measure(op, child);
	}
	if (dir) closedir(dir);
}

/* For good. Links are taken away, what they point at is not. */
static bool fo_delete(struct fo *op, const char *path) {
	struct stat st;
	if (lstat(path, &st) < 0) return fo_fail(op, errno, path);
	if (!S_ISDIR(st.st_mode)) {
		if (unlink(path) < 0) return fo_fail(op, errno, path);
		atomic_fetch_add(&op->items, 1);
		return true;
	}
	DIR *dir = opendir(path);
	if (!dir) return fo_fail(op, errno, path);
	struct dirent *e;
	bool ok = true;
	while ((errno = 0, e = readdir(dir))) {
		char child[FO_PATH];
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		if (!fo_join(child, path, e->d_name)) ok = fo_fail(op, ENAMETOOLONG, path);
		else if (!fo_delete(op, child)) ok = false;
	}
	closedir(dir);
	if (ok && rmdir(path) < 0) ok = fo_fail(op, errno, path);
	return ok;
}

static bool fo_copy_file(struct fo *op, const char *from, const char *to, const struct stat *st) {
	static const size_t SIZE = 1 << 20;
	int in = open(from, O_RDONLY | O_CLOEXEC | O_NOFOLLOW), out = -1;
	if (in < 0) return fo_fail(op, errno, from);
	out = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (out < 0) { int e = errno; close(in); return fo_fail(op, e, to); }
	char *buf = malloc(SIZE);
	bool ok = buf != NULL;
	int error = ok ? 0 : ENOMEM;
	while (ok) {
		if (atomic_load(&op->stop)) { error = ECANCELED; ok = false; break; }
		ssize_t n = read(in, buf, SIZE);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) { error = errno; ok = false; break; }
		if (n == 0) break;
		for (ssize_t done = 0; done < n;) {
			ssize_t w = write(out, buf + done, (size_t)(n - done));
			if (w < 0 && errno == EINTR) continue;
			if (w <= 0) { error = w < 0 ? errno : EIO; ok = false; break; }
			done += w;
		}
		if (ok) atomic_fetch_add(&op->bytes, n);
	}
	free(buf);
	if (ok) {
		struct timespec times[2] = { st->st_atim, st->st_mtim };
		if (fchmod(out, st->st_mode & 0777) < 0) { /* (a card without rights: as it is) */ }
		if (futimens(out, times) < 0) { /* (nor times) */ }
		if (fsync(out) < 0 && errno != EINVAL && errno != ENOTSUP) { error = errno; ok = false; }
	}
	close(in);
	if (close(out) < 0 && ok) { error = errno; ok = false; }
	if (!ok) { unlink(to); return fo_fail(op, error, from); }
	atomic_fetch_add(&op->items, 1);
	return true;
}

/* `to` must not exist. On failure nothing of it is left. */
static bool fo_copy(struct fo *op, const char *from, const char *to) {
	struct stat st;
	if (atomic_load(&op->stop)) return fo_fail(op, ECANCELED, from);
	if (lstat(from, &st) < 0) return fo_fail(op, errno, from);
	if (S_ISLNK(st.st_mode)) {
		char target[FO_PATH];
		ssize_t n = readlink(from, target, sizeof(target) - 1);
		if (n < 0) return fo_fail(op, errno, from);
		target[n] = 0;
		if (symlink(target, to) < 0) return fo_fail(op, errno, to);
		atomic_fetch_add(&op->items, 1);
		return true;
	}
	if (S_ISREG(st.st_mode)) return fo_copy_file(op, from, to, &st);
	if (!S_ISDIR(st.st_mode)) return fo_fail(op, ENOTSUP, from);	/* a pipe, a device */
	DIR *dir = opendir(from);
	if (!dir) return fo_fail(op, errno, from);
	if (mkdir(to, 0700) < 0) { int e = errno; closedir(dir); return fo_fail(op, e, to); }
	bool ok = true;
	struct dirent *e;
	while (ok && (errno = 0, e = readdir(dir))) {
		char a[FO_PATH], b[FO_PATH];
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		if (!fo_join(a, from, e->d_name) || !fo_join(b, to, e->d_name)) ok = fo_fail(op, ENAMETOOLONG, from);
		else ok = fo_copy(op, a, b);
	}
	if (ok && errno) ok = fo_fail(op, errno, from);
	closedir(dir);
	if (!ok) {
		struct fo undo = { 0 };
		fo_delete(&undo, to);
		return false;
	}
	struct timespec times[2] = { st.st_atim, st.st_mtim };
	if (chmod(to, st.st_mode & 0777) < 0 || utimensat(AT_FDCWD, to, times, 0) < 0) { /* (as above) */ }
	return true;
}

/* Never over what is there: EEXIST. EXDEV: another disk. */
static bool fo_rename(const char *from, const char *to) {
	if (renameat2(AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return true;
	if (errno != EINVAL && errno != ENOSYS) return false;
	struct stat st;		/* a disk that can't promise it (FAT): looked at first */
	if (lstat(to, &st) == 0) { errno = EEXIST; return false; }
	return rename(from, to) == 0;
}

static bool fo_copy_into(struct fo *op, const char *from, const char *dir) {
	char to[FO_PATH];
	struct stat st;
	if (lstat(from, &st) == 0 && S_ISDIR(st.st_mode) && fo_inside(dir, from)) return fo_fail(op, ELOOP, from);
	if (!fo_free_name(dir, fo_base(from), 1, to, NULL)) return fo_fail(op, ENAMETOOLONG, from);
	return fo_copy(op, from, to);
}

static bool fo_move_into(struct fo *op, const char *from, const char *dir) {
	char to[FO_PATH], parent[FO_PATH];
	struct stat st;
	snprintf(parent, sizeof(parent), "%s", from);
	char *slash = strrchr(parent, '/');
	if (slash) slash[slash == parent] = 0;
	struct stat a, b;
	if (stat(parent, &a) == 0 && stat(dir, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino) return true;	/* there already */
	if (lstat(from, &st) == 0 && S_ISDIR(st.st_mode) && fo_inside(dir, from)) return fo_fail(op, ELOOP, from);
	for (int i = 1; i < 10000; i++) {
		if (!fo_free_name(dir, fo_base(from), i, to, &i)) return fo_fail(op, ENAMETOOLONG, from);
		if (fo_rename(from, to)) { atomic_fetch_add(&op->items, 1); return true; }
		if (errno == EEXIST) continue;
		if (errno != EXDEV) return fo_fail(op, errno, from);
		return fo_copy(op, from, to) && fo_delete(op, from);
	}
	return fo_fail(op, EEXIST, from);
}

/* ---- the trash -------------------------------------------------------------- */

static bool fo_trash_dir(char files[FO_PATH], char info[FO_PATH]) {
	const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	int n = data && data[0] == '/' ? snprintf(files, FO_PATH, "%s/Trash/files", data) :
		snprintf(files, FO_PATH, "%s/.local/share/Trash/files", home ? home : "");
	if (n <= 0 || n >= FO_PATH) return false;
	snprintf(info, FO_PATH, "%.*s/info", n - 6, files);
	return g_mkdir_with_parents(files, 0700) == 0 && g_mkdir_with_parents(info, 0700) == 0;
}

/* EXDEV: it is on another disk, where only deleting for good is left. */
static bool fo_trash(struct fo *op, const char *path) {
	char files[FO_PATH], info[FO_PATH], note[FO_PATH], to[FO_PATH], name[NAME_MAX + 16];
	if (!fo_trash_dir(files, info)) return fo_fail(op, errno, path);
	if (fo_inside(files, path)) return fo_fail(op, ELOOP, path);	/* (what the trash itself is in) */
	for (int i = 1; i < 10000; i++) {
		if (!fo_free_name(files, fo_base(path), i, to, &i)) return fo_fail(op, ENAMETOOLONG, path);
		if (snprintf(name, sizeof(name), "%s.trashinfo", fo_base(to)) > NAME_MAX || !fo_join(note, info, name))
			return fo_fail(op, ENAMETOOLONG, path);
		int fd = open(note, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		if (fd < 0 && errno == EEXIST) continue;
		if (fd < 0) return fo_fail(op, errno, path);
		char when[32];
		time_t now = time(NULL);
		struct tm tm;
		strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", localtime_r(&now, &tm));
		char *escaped = g_uri_escape_string(path, "/", FALSE);
		bool wrote = dprintf(fd, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", escaped, when) > 0;
		g_free(escaped);
		if (close(fd) < 0 || !wrote) { unlink(note); return fo_fail(op, EIO, path); }
		if (fo_rename(path, to)) { atomic_fetch_add(&op->items, 1); return true; }
		int e = errno;
		unlink(note);
		if (e != EEXIST) return fo_fail(op, e, path);
	}
	return fo_fail(op, EEXIST, path);
}

/* Where something in the trash came from; false when nothing says. */
static bool fo_trash_origin(const char *name, char out[FO_PATH]) {
	char files[FO_PATH], info[FO_PATH], note[FO_PATH], line[3 * FO_PATH];
	if (!fo_trash_dir(files, info) || !fo_join(note, info, name) || strlen(note) + 11 > FO_PATH) return false;
	strcat(note, ".trashinfo");
	FILE *f = fopen(note, "r");
	bool found = false;
	while (f && !found && fgets(line, sizeof(line), f)) {
		if (strncmp(line, "Path=", 5)) continue;
		line[strcspn(line, "\n")] = 0;
		char *path = g_uri_unescape_string(line + 5, NULL);
		found = path && path[0] == '/' && strlen(path) < FO_PATH;
		if (found) strcpy(out, path);
		g_free(path);
	}
	if (f) fclose(f);
	return found;
}

static void fo_trash_note_gone(const char *name) {
	char files[FO_PATH], info[FO_PATH], note[FO_PATH];
	if (fo_trash_dir(files, info) && fo_join(note, info, name) && strlen(note) + 11 <= FO_PATH) unlink(strcat(note, ".trashinfo"));
}

static bool fo_restore(struct fo *op, const char *name) {
	char files[FO_PATH], info[FO_PATH], from[FO_PATH], origin[FO_PATH], to[FO_PATH];
	if (!fo_trash_dir(files, info) || !fo_join(from, files, name)) return fo_fail(op, ENAMETOOLONG, name);
	if (!fo_trash_origin(name, origin)) return fo_fail(op, ENOENT, name);
	char *slash = strrchr(origin, '/');
	char wanted[NAME_MAX + 1];
	snprintf(wanted, sizeof(wanted), "%.255s", slash + 1);
	slash[slash == origin] = 0;
	if (!fo_name_ok(wanted)) return fo_fail(op, EINVAL, name);
	if (g_mkdir_with_parents(origin, 0755) < 0) return fo_fail(op, errno, origin);
	for (int i = 1; i < 10000; i++) {
		if (!fo_free_name(origin, wanted, i, to, &i)) return fo_fail(op, ENAMETOOLONG, name);
		if (!fo_rename(from, to)) {
			if (errno == EEXIST) continue;
			if (errno != EXDEV) return fo_fail(op, errno, name);
			if (!fo_copy(op, from, to) || !fo_delete(op, from)) return false;
		}
		fo_trash_note_gone(name);
		atomic_fetch_add(&op->items, 1);
		return true;
	}
	return fo_fail(op, EEXIST, name);
}

/* One thing in the trash, for good. */
static bool fo_trash_delete(struct fo *op, const char *name) {
	char files[FO_PATH], info[FO_PATH], path[FO_PATH];
	if (!fo_name_ok(name) || !fo_trash_dir(files, info) || !fo_join(path, files, name)) return fo_fail(op, EINVAL, name);
	if (!fo_delete(op, path)) return false;
	fo_trash_note_gone(name);
	return true;
}

/* What went wrong, in words. */
static const char *fo_words(int error) {
	switch (error) {
	case EACCES: case EPERM: return "ztOS isn't allowed to change that";
	case EROFS: return "this place can only be read";
	case ENOSPC: case EDQUOT: return "there is no room left";
	case ELOOP: return "a folder can't go inside itself";
	case EEXIST: return "that name is taken";
	case ENOENT: return "it isn't there any more";
	case ENAMETOOLONG: return "the name is too long";
	case ENOTSUP: return "it isn't a file or a folder";
	case ECANCELED: return "stopped";
	default: return strerror(error);
	}
}

#endif
