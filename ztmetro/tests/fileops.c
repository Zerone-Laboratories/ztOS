/* cc -D_GNU_SOURCE -fsanitize=address,undefined -Ifiles tests/fileops.c $(pkg-config --cflags --libs glib-2.0) && ./a.out DIR [OTHER-DISK]
 * DIR: an empty folder to play in. */
#include "fileops.h"
static int bad;
#define T(what, x) do { bool ok_ = (x); printf("%s %s\n", ok_ ? "PASS" : "FAIL", what); bad |= !ok_; } while (0)
static char R[2048];
static const char *p(const char *s) { static char b[8][FO_PATH]; static int i; i = (i + 1) % 8; snprintf(b[i], FO_PATH, "%s/%s", R, s); return b[i]; }
static void put(const char *f, const char *s) { FILE *o = fopen(p(f), "w"); fputs(s, o); fclose(o); }
static bool is(const char *path, const char *s) { char b[256] = ""; FILE *f = fopen(path, "r"); if (!f) return false; size_t n = fread(b, 1, 255, f); b[n] = 0; fclose(f); return !strcmp(b, s); }
static bool gone(const char *path) { struct stat st; return lstat(path, &st) < 0; }
#define NEW struct fo op = { 0 }

int main(int argc, char **argv) {
	snprintf(R, sizeof(R), "%s", argv[1]);
	setenv("HOME", R, 1); unsetenv("XDG_DATA_HOME");
	mkdir(p("a"), 0755); mkdir(p("a/deep"), 0750); mkdir(p("b"), 0755); mkdir(p("keep"), 0755);
	put("a/one.txt", "one"); put("a/deep/two", "two"); put("keep/safe", "safe"); symlink(p("keep"), p("a/link"));
	{ NEW; T("copy a file", fo_copy_into(&op, p("a/one.txt"), p("b")) && is(p("b/one.txt"), "one") && is(p("a/one.txt"), "one")); }
	put("b/one.txt", "mine");
	{ NEW; T("copy over a name: (2), the first untouched", fo_copy_into(&op, p("a/one.txt"), p("b")) && is(p("b/one.txt"), "mine") && is(p("b/one (2).txt"), "one")); }
	{ NEW; T("copy where it is: a duplicate", fo_copy_into(&op, p("a/one.txt"), p("a")) && is(p("a/one (2).txt"), "one")); }
	{ NEW; struct stat st; char l[99]; T("copy a folder, links as links", fo_copy_into(&op, p("a"), p("b")) && is(p("b/a/deep/two"), "two") && readlink(p("b/a/link"), l, 99) > 0 && stat(p("b/a/deep"), &st) == 0 && (st.st_mode & 0777) == 0750); }
	{ NEW; T("a folder into itself: refused", !fo_copy_into(&op, p("a"), p("a/deep")) && op.error == ELOOP); }
	{ NEW; T("moved into itself: refused", !fo_move_into(&op, p("a"), p("a/deep")) && op.error == ELOOP && is(p("a/deep/two"), "two")); }
	{ NEW; T("move onto a name: (3)", fo_move_into(&op, p("a/one.txt"), p("b")) && is(p("b/one (3).txt"), "one") && gone(p("a/one.txt")) && is(p("b/one.txt"), "mine")); }
	{ NEW; T("move where it is: nothing", fo_move_into(&op, p("b/one.txt"), p("b")) && is(p("b/one.txt"), "mine") && gone(p("b/one (4).txt"))); }
	T("rename onto a name: refused", !fo_rename(p("b/one.txt"), p("b/one (2).txt")) && errno == EEXIST && is(p("b/one (2).txt"), "one"));
	{ NEW; T("delete a folder: a link's target stays", fo_delete(&op, p("b/a")) && gone(p("b/a")) && is(p("keep/safe"), "safe")); }
	put("b/50% & ü.txt", "x");
	{ NEW; char o[FO_PATH]; T("trash, and it knows where from", fo_trash(&op, p("b/50% & ü.txt")) && gone(p("b/50% & ü.txt")) && fo_trash_origin("50% & ü.txt", o) && !strcmp(o, p("b/50% & ü.txt"))); }
	put("b/50% & ü.txt", "newer");
	{ NEW; T("trash the same name again", fo_trash(&op, p("b/50% & ü.txt"))); }
	{ NEW; T("restore", fo_restore(&op, "50% & ü.txt") && is(p("b/50% & ü.txt"), "x") && gone(p(".local/share/Trash/info/50% & ü.txt.trashinfo"))); }
	{ NEW; T("restore onto a name: (2)", fo_restore(&op, "50% & ü (2).txt") && is(p("b/50% & ü (2).txt"), "newer") && is(p("b/50% & ü.txt"), "x")); }
	{ NEW; fo_trash(&op, p("b/one.txt")); rename(p("b"), p("b-away")); struct fo o2 = { 0 }; T("restore when its folder is gone: made again", fo_restore(&o2, "one.txt") && is(p("b/one.txt"), "mine")); }
	{ NEW; T("the home folder can't be trashed", !fo_trash(&op, R) && op.error == ELOOP && !gone(p("keep/safe"))); }
	{ NEW; fo_trash(&op, p("keep")); T("delete from the trash for good", fo_trash_delete(&op, "keep") && gone(p(".local/share/Trash/files/keep")) && gone(p(".local/share/Trash/info/keep.trashinfo"))); }
	{ NEW; T("the trash won't delete outside itself", !fo_trash_delete(&op, "..") && !fo_trash_delete(&op, "../../x") && !gone(p(".local/share/Trash/files"))); }
	mkdir(p("half"), 0755); put("half/a", "a"); mkfifo(p("half/pipe"), 0600);
	{ NEW; T("a copy that fails leaves nothing", !fo_copy_into(&op, p("half"), p("b")) && op.error == ENOTSUP && gone(p("b/half")) && is(p("half/a"), "a")); }
	{ NEW; atomic_store(&op.stop, true); T("stopped: nothing left", !fo_copy_into(&op, p("a"), p("b")) && op.error == ECANCELED && gone(p("b/a"))); }
	char n[NAME_MAX + 1]; memset(n, 'n', NAME_MAX); n[NAME_MAX] = 0; { FILE *f = fopen(p(n), "w"); fclose(f); }
	{ NEW; char o[FO_PATH]; T("a name as long as can be", fo_free_name(R, n, 1, o, NULL) && strlen(fo_base(o)) == NAME_MAX && strstr(o, " (2)")); }
	T("names that can't be", !fo_name_ok("") && !fo_name_ok("a/b") && !fo_name_ok("..") && fo_name_ok(".hidden"));
	if (argc > 2) {
		char d[FO_PATH]; snprintf(d, sizeof(d), "%s/fo-XXXXXX", argv[2]); char *other = mkdtemp(d); char q[FO_PATH + 32];
		{ NEW; snprintf(q, sizeof(q), "%s/a/deep/two", other); T("move to another disk", fo_move_into(&op, p("a"), other) && is(q, "two") && gone(p("a"))); }
		{ NEW; snprintf(q, sizeof(q), "%s/half", other); T("a failed move to another disk keeps the original", !fo_move_into(&op, p("half"), other) && gone(q) && is(p("half/a"), "a")); }
		{ NEW; snprintf(q, sizeof(q), "%s/a", other); T("trash from another disk: said, and kept", !fo_trash(&op, q) && op.error == EXDEV && !gone(q)); }
		{ NEW; fo_delete(&op, other); }
	}
	printf(bad ? "BAD\n" : "all good\n");
	return bad;
}
