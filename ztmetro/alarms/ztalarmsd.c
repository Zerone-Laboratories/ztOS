// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztalarmsd: lightweight WP 8.1 Alarm Scheduler Daemon for ztOS.
 *
 * - Watches ~/.config/ztalarms/alarms.json with inotify (zero polling).
 * - Uses timerfd(CLOCK_REALTIME_ALARM) with CLOCK_REALTIME fallback and
 *   arms /sys/class/rtc/rtc0/wakealarm for deep-sleep wake.
 * - Publishes Live Tile state to $XDG_RUNTIME_DIR/ztos-live/ztalarms and
 *   Lock Screen 24h icon state via `alarm-icon 0|1` on ztmetro.ctl.
 * - Plays looping alarm audio via pw-play and/or FF_RUMBLE vibration on
 *   regulator-haptic / zrn-haptic.
 * - Sends `alarm-ring <id>|<time>|<name>|<snooze_min>` to ztmetro.ctl and
 *   listens on $XDG_RUNTIME_DIR/ztalarmsd.sock for snooze/dismiss/reload/status.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ztalarms_store.h"

#define SECONDS_24H (24 * 3600)

static volatile sig_atomic_t g_quit = 0;
static struct zta_store g_store;
static int g_inotify_fd = -1;
static int g_watch_wd = -1;
static int g_timer_fd = -1;
static int g_sock_fd = -1;

static uint32_t g_ringing_id = 0;
static int64_t g_ringing_started = 0;
static pid_t g_audio_pid = -1;
static pid_t g_vibe_pid = -1;
static int g_last_icon = -1;
static int64_t g_last_rtc = -1;

static void on_signal(int sig) {
	(void)sig;
	g_quit = 1;
}

static void reap_child(pid_t *pid) {
	if (*pid <= 0) return;
	kill(*pid, SIGTERM);
	int status = 0;
	for (int i = 0; i < 20; i++) {
		pid_t r = waitpid(*pid, &status, WNOHANG);
		if (r == *pid || r < 0) { *pid = -1; return; }
		usleep(10000);
	}
	kill(*pid, SIGKILL);
	waitpid(*pid, &status, 0);
	*pid = -1;
}

static int find_haptic_fd(void) {
	const char *preferred[] = { "regulator-haptic", "zrn-haptic", NULL };
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < 32; i++) {
			char spath[96], name[64] = "";
			snprintf(spath, sizeof(spath), "/sys/class/input/event%d/device/name", i);
			FILE *f = fopen(spath, "r");
			if (!f) continue;
			if (fgets(name, sizeof(name), f)) name[strcspn(name, "\r\n")] = 0;
			fclose(f);
			bool match = false;
			if (pass == 0) {
				for (int p = 0; preferred[p]; p++) {
					if (!strcmp(name, preferred[p])) { match = true; break; }
				}
			} else {
				match = (strcasestr(name, "haptic") || strcasestr(name, "vibrat"));
			}
			if (!match) continue;
			char dpath[64];
			snprintf(dpath, sizeof(dpath), "/dev/input/event%d", i);
			int fd = open(dpath, O_RDWR | O_CLOEXEC);
			if (fd >= 0) return fd;
		}
	}
	return -1;
}

static void stop_alert_media(void) {
	reap_child(&g_audio_pid);
	reap_child(&g_vibe_pid);
}

static void start_vibe_child(void) {
	reap_child(&g_vibe_pid);
	int hfd = find_haptic_fd();
	if (hfd < 0) return;
	pid_t pid = fork();
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		signal(SIGTERM, on_signal);
		signal(SIGINT, on_signal);
		g_quit = 0;
		int eff_id = -1;
		while (!g_quit) {
			/* WP 8.1 rhythmic alarm buzz: 450ms on, 200ms off, 450ms on, 900ms pause */
			const int on_ms[2] = { 450, 450 };
			const int off_ms[2] = { 200, 900 };
			for (int k = 0; k < 2 && !g_quit; k++) {
				struct ff_effect e = {
					.type = FF_RUMBLE,
					.id = (short)eff_id,
					.replay = { .length = (unsigned short)on_ms[k] }
				};
				e.u.rumble.strong_magnitude = 0xD000;
				e.u.rumble.weak_magnitude = 0xA000;
				if (ioctl(hfd, EVIOCSFF, &e) == 0) {
					eff_id = e.id;
					struct input_event ev = { .type = EV_FF, .code = (unsigned short)e.id, .value = 1 };
					(void)write(hfd, &ev, sizeof(ev));
				}
				int waited = 0;
				while (!g_quit && waited < on_ms[k] + off_ms[k]) {
					usleep(25000);
					waited += 25;
				}
			}
		}
		if (eff_id >= 0) {
			struct input_event ev = { .type = EV_FF, .code = (unsigned short)eff_id, .value = 0 };
			(void)write(hfd, &ev, sizeof(ev));
			ioctl(hfd, EVIOCRMFF, eff_id);
		}
		close(hfd);
		_exit(0);
	}
	close(hfd);
	if (pid > 0) g_vibe_pid = pid;
}

static void start_audio_child(const char *sound_id) {
	reap_child(&g_audio_pid);
	char wav[256];
	if (!zta_sound_path(sound_id, wav, sizeof(wav))) return;
	if (access(wav, R_OK) != 0) return;
	pid_t pid = fork();
	if (pid == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		signal(SIGTERM, SIG_DFL);
		signal(SIGINT, SIG_DFL);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) { dup2(devnull, 1); dup2(devnull, 2); close(devnull); }
		while (1) {
			pid_t play = fork();
			if (play == 0) {
				prctl(PR_SET_PDEATHSIG, SIGTERM);
				execlp("pw-play", "pw-play", "--media-role=Alarm", "--volume=1.0", wav, (char *)NULL);
				execlp("paplay", "paplay", wav, (char *)NULL);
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
	if (pid > 0) g_audio_pid = pid;
}

static void set_rtc_wake(int64_t epoch) {
	if (epoch == g_last_rtc) return;
	int fd = open("/sys/class/rtc/rtc0/wakealarm", O_WRONLY | O_CLOEXEC);
	if (fd < 0) return;
	/* Clear previous wakealarm first (Linux RTC requirement). */
	if (write(fd, "0\n", 2) > 0 && epoch > 0) {
		char buf[32];
		int n = snprintf(buf, sizeof(buf), "%lld\n", (long long)epoch);
		(void)write(fd, buf, (size_t)n);
	}
	close(fd);
	g_last_rtc = epoch;
}

static void publish_state(time_t now) {
	int64_t next_ts = 0;
	const struct zta_alarm *next = zta_find_next(&g_store, now, &next_ts);
	bool any_on = (next != NULL);
	bool within_24h = (next != NULL && next_ts > 0 && (next_ts - (int64_t)now) <= SECONDS_24H);

	char dir[256], path[288], tmp[320];
	snprintf(dir, sizeof(dir), "%s/ztos-live", zta_runtime_dir());
	mkdir(dir, 0700);
	zta_live_path(path, sizeof(path));
	snprintf(tmp, sizeof(tmp), "%s.new.%d", path, (int)getpid());
	FILE *f = fopen(tmp, "w");
	if (f) {
		if (!any_on) {
			fputs("title=Alarms\n", f);
		} else if (!within_24h) {
			fputs("title=Alarms\nbadge=On\n", f);
		} else {
			char tstr[32];
			struct tm lt;
			time_t tt = (time_t)next_ts;
			localtime_r(&tt, &lt);
			zta_format_time(lt.tm_hour, lt.tm_min, tstr, sizeof(tstr));
			fprintf(f, "title=%s\nbadge=On\n", tstr);
		}
		fflush(f);
		fclose(f);
		rename(tmp, path);
	}

	int icon = within_24h ? 1 : 0;
	if (icon != g_last_icon) {
		char cmd[32];
		snprintf(cmd, sizeof(cmd), "alarm-icon %d", icon);
		if (zta_ctl_send(cmd)) g_last_icon = icon;
	}
}

static void arm_next_timer(time_t now) {
	int64_t next_ts = 0;
	(void)zta_find_next(&g_store, now, &next_ts);
	set_rtc_wake(next_ts);

	int64_t wake_ts = next_ts;
	/* Also wake right when an alarm crosses the 24h boundary so tile & lock icon flip immediately. */
	if (next_ts > 0 && (next_ts - (int64_t)now) > SECONDS_24H) {
		int64_t boundary = next_ts - SECONDS_24H + 1;
		if (wake_ts == 0 || boundary < wake_ts) wake_ts = boundary;
	}

	struct itimerspec its;
	memset(&its, 0, sizeof(its));
	if (wake_ts > 0) {
		if (wake_ts <= (int64_t)now) wake_ts = (int64_t)now + 1;
		its.it_value.tv_sec = (time_t)wake_ts;
	}
	timerfd_settime(g_timer_fd, TFD_TIMER_ABSTIME, &its, NULL);
}

static void trigger_alarm(struct zta_alarm *a, time_t now) {
	char tstr[32], safe_name[ZTA_NAME_MAX], cmd[320];
	struct tm lt;
	localtime_r(&now, &lt);
	if (a->snooze_until > 0) {
		zta_format_time(lt.tm_hour, lt.tm_min, tstr, sizeof(tstr));
	} else {
		zta_format_time(a->hour, a->minute, tstr, sizeof(tstr));
	}
	/* Sanitize '|' and newlines out of alarm name for ztmetro.ctl protocol. */
	size_t n = 0;
	for (const char *p = a->name; *p && n + 1 < sizeof(safe_name); p++) {
		if (*p == '|' || *p == '\n' || *p == '\r') continue;
		safe_name[n++] = *p;
	}
	safe_name[n] = 0;
	if (!safe_name[0]) snprintf(safe_name, sizeof(safe_name), "Alarm");

	g_ringing_id = a->id;
	g_ringing_started = (int64_t)now;
	a->snooze_until = 0;

	/* Start audio & vibration immediately */
	if (!strcmp(a->sound, "vibrate") || !strcasecmp(a->sound, "vibrate only")) {
		reap_child(&g_audio_pid);
	} else {
		start_audio_child(a->sound);
	}
	start_vibe_child();

	snprintf(cmd, sizeof(cmd), "alarm-ring %u|%s|%s|%d", a->id, tstr, safe_name, a->snooze_min);
	zta_ctl_send(cmd);
}

static void check_due_alarms(time_t now) {
	if (g_ringing_id != 0) return; /* already ringing */
	bool changed = false;
	for (int i = 0; i < g_store.count; i++) {
		struct zta_alarm *a = &g_store.items[i];
		if (!a->enabled) continue;
		bool due = false;
		if (a->snooze_until > 0 && a->snooze_until <= (int64_t)now) {
			due = true;
		} else if (a->snooze_until == 0) {
			struct tm lt;
			localtime_r(&now, &lt);
			if (lt.tm_hour == a->hour && lt.tm_min == a->minute && lt.tm_sec <= 20) {
				if (a->days == 0 || (a->days & (1u << lt.tm_wday))) {
					due = true;
				}
			}
		}
		if (due) {
			trigger_alarm(a, now);
			changed = true;
			break;
		}
	}
	if (changed) {
		zta_store_save(&g_store);
		publish_state(now);
		arm_next_timer(now);
	}
}

static void do_snooze(uint32_t id, int mins) {
	stop_alert_media();
	time_t now = time(NULL);
	if (id == 0) id = g_ringing_id;
	int idx = zta_find_by_id(&g_store, id);
	if (idx >= 0) {
		int valid_mins = ZTA_SNOOZE_MINS[zta_snooze_index(mins > 0 ? mins : g_store.items[idx].snooze_min)];
		g_store.items[idx].snooze_until = (int64_t)now + (int64_t)valid_mins * 60;
		g_store.items[idx].enabled = true;
		zta_store_save(&g_store);
	}
	g_ringing_id = 0;
	zta_ctl_send("alarm-hide");
	publish_state(now);
	arm_next_timer(now);
}

static void do_dismiss(uint32_t id) {
	stop_alert_media();
	time_t now = time(NULL);
	if (id == 0) id = g_ringing_id;
	int idx = zta_find_by_id(&g_store, id);
	if (idx >= 0) {
		struct zta_alarm *a = &g_store.items[idx];
		a->snooze_until = 0;
		if (a->days == 0) {
			a->enabled = false;
		}
		zta_store_save(&g_store);
	}
	g_ringing_id = 0;
	zta_ctl_send("alarm-hide");
	publish_state(now);
	arm_next_timer(now);
}

static void reload_store(void) {
	zta_store_load(&g_store);
	time_t now = time(NULL);
	publish_state(now);
	arm_next_timer(now);
}

static void handle_client(int cfd) {
	char buf[256];
	ssize_t n = read(cfd, buf, sizeof(buf) - 1);
	if (n <= 0) return;
	buf[n] = 0;
	buf[strcspn(buf, "\r\n")] = 0;

	uint32_t id = 0;
	int mins = 0;
	if (!strcmp(buf, "reload")) {
		reload_store();
		(void)write(cfd, "ok\n", 3);
	} else if (sscanf(buf, "snooze %u %d", &id, &mins) >= 1) {
		do_snooze(id, mins);
		(void)write(cfd, "ok\n", 3);
	} else if (sscanf(buf, "dismiss %u", &id) == 1 || !strcmp(buf, "dismiss")) {
		do_dismiss(id);
		(void)write(cfd, "ok\n", 3);
	} else if (sscanf(buf, "test-ring %u", &id) == 1 || !strcmp(buf, "test-ring")) {
		struct zta_alarm tmp;
		struct zta_alarm *a = NULL;
		if (id > 0) {
			int idx = zta_find_by_id(&g_store, id);
			if (idx >= 0) a = &g_store.items[idx];
		}
		if (!a && g_store.count > 0) a = &g_store.items[0];
		if (!a) {
			zta_alarm_default(&tmp);
			tmp.id = 9999;
			a = &tmp;
		}
		trigger_alarm(a, time(NULL));
		(void)write(cfd, "ok\n", 3);
	} else if (!strcmp(buf, "status")) {
		time_t now = time(NULL);
		int64_t next_ts = 0;
		const struct zta_alarm *next = zta_find_next(&g_store, now, &next_ts);
		char out[256];
		int len = snprintf(out, sizeof(out), "alarms=%d ringing=%u next_ts=%lld next_id=%u\n",
			g_store.count, g_ringing_id, (long long)next_ts, next ? next->id : 0u);
		(void)write(cfd, out, (size_t)len);
	} else {
		(void)write(cfd, "err\n", 4);
	}
}

static void setup_inotify(void) {
	char dir[512];
	zta_config_dir(dir, sizeof(dir));
	mkdir(dir, 0700);
	g_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (g_inotify_fd >= 0) {
		g_watch_wd = inotify_add_watch(g_inotify_fd, dir,
			IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_CREATE);
	}
}

static int setup_socket(void) {
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	zta_sock_path(addr.sun_path, sizeof(addr.sun_path));
	unlink(addr.sun_path);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
		close(fd);
		return -1;
	}
	chmod(addr.sun_path, 0600);
	return fd;
}

int main(void) {
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGPIPE, SIG_IGN);

	g_timer_fd = timerfd_create(CLOCK_REALTIME_ALARM, TFD_NONBLOCK | TFD_CLOEXEC);
	if (g_timer_fd < 0) {
		g_timer_fd = timerfd_create(CLOCK_REALTIME, TFD_NONBLOCK | TFD_CLOEXEC);
	}
	setup_inotify();
	g_sock_fd = setup_socket();

	reload_store();

	while (!g_quit) {
		struct pollfd pfd[3] = {
			{ .fd = g_timer_fd,   .events = POLLIN },
			{ .fd = g_inotify_fd, .events = POLLIN },
			{ .fd = g_sock_fd,    .events = POLLIN },
		};
		int rc = poll(pfd, 3, -1);
		if (rc < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if (pfd[0].revents & POLLIN) {
			uint64_t exp = 0;
			(void)read(g_timer_fd, &exp, sizeof(exp));
			time_t now = time(NULL);
			check_due_alarms(now);
			publish_state(now);
			arm_next_timer(now);
		}
		if (pfd[1].revents & POLLIN) {
			char buf[2048];
			while (read(g_inotify_fd, buf, sizeof(buf)) > 0) {}
			reload_store();
		}
		if (pfd[2].revents & POLLIN) {
			for (;;) {
				int cfd = accept4(g_sock_fd, NULL, NULL, SOCK_CLOEXEC);
				if (cfd < 0) break;
				handle_client(cfd);
				close(cfd);
			}
		}
	}

	stop_alert_media();
	if (g_sock_fd >= 0) {
		char sp[256];
		zta_sock_path(sp, sizeof(sp));
		unlink(sp);
		close(g_sock_fd);
	}
	if (g_inotify_fd >= 0) close(g_inotify_fd);
	if (g_timer_fd >= 0) close(g_timer_fd);
	(void)g_watch_wd;
	return 0;
}
