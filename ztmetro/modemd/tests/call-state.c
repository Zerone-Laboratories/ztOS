/* Offline only. All file opens and shell commands are wrapped below. */
#define main networking_daemon_main
#include "../ztoscorenetworkingd.c"
#undef main
#include <assert.h>
#include <stdarg.h>

static int audio_commands;
int __wrap_system(const char *command) { (void)command; audio_commands++; return 0; }
FILE *__wrap_fopen(const char *path, const char *mode) {
	(void)path; (void)mode; errno = ENOENT; return NULL;
}
int __wrap_open(const char *path, int flags, ...) {
	(void)path; (void)flags; errno = ENOENT; return -1;
}

int main(void) {
	const unsigned char released[] = {0,0,0,4};
	const unsigned char setup[] = {0,0,0,1};
	const unsigned char connected[] = {0,0,0,3};
	strcpy(now.call, "active"); call_audio_route = 1;
	ipc_message(0x02, 0x05, 3, 0, released, sizeof released);
	assert(!now.call[0] && call_released_by_cp && !call_audio_route);
	char late[] = "+CLCC: 0,0,0,4,0"; on_line(late);
	assert(!now.call[0]);
	ipc_message(0x02, 0x05, 3, 0, connected, sizeof connected);
	assert(!now.call[0] && call_released_by_cp);
	ipc_message(0x02, 0x05, 3, 0, setup, sizeof setup);
	assert(!call_released_by_cp);
	char outgoing[] = "+CLCC: 0,0,2,4,0"; on_line(outgoing);
	assert(!strcmp(now.call, "dialing"));
	ipc_message(0x02, 0x05, 3, 0, released, sizeof released);
	assert(!now.call[0] && call_released_by_cp);
	char ring[] = "RING"; on_line(ring);
	assert(!call_released_by_cp && !strcmp(now.call, "incoming"));
	char answer[] = "answer"; command(answer);
	assert(!strcmp(now.call, "active"));
	/* The old call's terminal event must not end a new call. */
	stale_end_until = ms() + 10000; release_since = 0;
	ipc_message(0x02, 0x05, 3, 0, released, sizeof released);
	assert(!strcmp(now.call, "active") && !stale_end_until);
	ipc_message(0x02, 0x05, 3, 0, released, sizeof released);
	assert(!now.call[0] && call_released_by_cp);
	assert(audio_commands > 0);
	puts("CALL_RELEASE_LATE_LIST_AND_NEW_CALL_REGRESSION_PASSED");
	return 0;
}
