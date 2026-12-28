/* The volume banner's opened part and the banner of a new Bluetooth device:
 * what they show, how high they are, and what a finger on them does. With a
 * directory given, the drawings go there as PNG files to look at. */
#define main ztmetro_main
#include "../ztmetro.c"
#undef main
#include <assert.h>

static struct zt_server s;
static char dir[] = "/tmp/ztmetro-bluetooth-XXXXXX";

static void put(const char *name, const char *text) {
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "w");
	assert(f && fputs(text, f) >= 0);
	fclose(f);
}

/* what a command of the test's own was last told, "" for nothing */
static const char *told(void) {
	static char said[200];
	char path[256];
	snprintf(path, sizeof(path), "%s/said", dir);
	said[0] = 0;
	for (int i = 0; i < 60 && !said[0]; i++) {
		usleep(5000);
		FILE *f = fopen(path, "r");
		if (f) {
			if (!fgets(said, sizeof(said), f)) said[0] = 0;
			fclose(f);
		}
	}
	unlink(path);
	return said;
}

static void fake(const char *name) {
	char text[700], path[256];
	snprintf(text, sizeof(text), "#!/bin/sh\necho \"%s $*\" > %s/new.$$ && mv %s/new.$$ %s/said\n", name, dir, dir, dir);
	put(name, text);
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	chmod(path, 0755);
}

#define BUDS "on=1\nconnected=soundcore Liberty 4 NC\nbattery=100\nstreaming=1\nmac=00:11:22:33:44:55\n"
#define SPEAKER "alsa_output.platform-sound.HiFi__Speaker__sink|Built-in Audio Speaker\n"
#define JACK "alsa_output.platform-sound.HiFi__Headphones__sink|Built-in Audio Headphones\n"
#define BUDS_OUT "bluez_output.00_11_22_33_44_55.1|soundcore Liberty 4 NC\n"
static void state(const char *buds, const char *outputs) {
	put("ztos-bt", buds);
	put("ztos-outputs", outputs);
	bt_state_read(&s);
}

static void draw(const char *name) {
	g_dump_name = name;
	draw_volume(&s);
	g_dump_name = NULL;
}

static void tap(double x, double y) {
	touch_begin(&s, 1, x, y, 1000);
	touch_end(&s, 1, 1050, false);
}

int main(int argc, char **argv) {
	assert(mkdtemp(dir));
	setenv("XDG_RUNTIME_DIR", dir, 1);
	char path[4200];
	snprintf(path, sizeof(path), "%s:%s", dir, getenv("PATH"));
	setenv("PATH", path, 1);
	signal(SIGCHLD, SIG_IGN);
	fake("ztos-bt-state");
	/* (the outputs are the test's: asking PipeWire for them comes to nothing) */
	put("awk", "#!/bin/sh\nexit 1\n");
	snprintf(path, sizeof(path), "%s/awk", dir);
	chmod(path, 0755);
	g_dump_dir = argc > 1 ? argv[1] : NULL;

	s.wl_display = wl_display_create();
	s.loop = wl_display_get_event_loop(s.wl_display);
	s.volume_timer = wl_event_loop_add_timer(s.loop, volume_hide, &s);
	s.bt_card_timer = wl_event_loop_add_timer(s.loop, bt_card_hide, &s);
	s.long_press_timer = wl_event_loop_add_timer(s.loop, volume_hide, &s);
	s.width = 360, s.height = 760, s.scale = 2;
	s.screen_on = true;
	s.accent = 0x1ba1e2;
	s.volume = 14, s.volume_is_media = true;
	s.bt_battery = s.bt_left = s.bt_right = s.bt_case = -1;

	/* the phone's own speaker: as high as ever, called what it is */
	state("on=1\nconnected=\nbattery=\nstreaming=0\nmac=\nleft=\nright=\ncase=\ncharging=\nmode=\n", "*|" SPEAKER);
	draw("speaker");
	assert(banner_h(&s) == VOLUME_H + OUTPUT_H);

	/* one output and nothing to tell: the row does not open */
	tap(100, VOLUME_H + 20);
	assert(!s.volume_open && banner_h(&s) == VOLUME_H + OUTPUT_H);

	/* earbuds: closed, the lower of the two */
	state(BUDS "left=80\nright=60\ncase=100\ncharging=\nmode=noise\n", "-|" SPEAKER "*|" BUDS_OUT);
	assert(bt_charge(&s) == 60);
	draw("earbuds");
	assert(banner_h(&s) == VOLUME_H + OUTPUT_H);
	s.media = s.media_playing = true;
	snprintf(s.media_title, sizeof(s.media_title), "Les marées");
	snprintf(s.media_artist, sizeof(s.media_artist), "Traverse");
	draw("earbuds-music");

	/* tapped, it opens and stays: levels, noise control, the speaker */
	double row = VOLUME_H + MEDIA_H + 20;
	tap(100, row);
	assert(s.volume_open && s.volume_noise_y > 0 && s.volume_n_outs == 1);
	draw("open");
	assert(s.volume_noise_x[3] <= 360);
	volume_linger(&s, 1);
	wl_event_loop_dispatch(s.loop, 30);
	assert(s.volume_open);

	/* a noise control: said to the earbuds, shown now though the file is behind */
	tap((s.volume_noise_x[1] + s.volume_noise_x[2]) / 2, s.volume_noise_y + 35);
	assert(!strcmp(told(), "ztos-bt-state mode transparency\n") && s.volume_open);
	bt_state_read(&s);
	assert(!strcmp(s.bt_mode, "transparency"));
	s.bt_mode_ms = now_ms() - 5000;
	bt_state_read(&s);
	assert(!strcmp(s.bt_mode, "noise"));	/* they did not take it: the truth again */

	/* the other output: made the one in use, the earbuds' charge in its row */
	tap(100, s.volume_outs_y + 34 + 20);
	draw("open-speaker");
	assert(s.volume_open && s.volume_noise_y < 0 && s.volume_n_outs == 1);
	assert(!strncmp(s.volume_outs[0], "bluez_output.", 13));

	/* a finger elsewhere puts it away, and does nothing else */
	touch_begin(&s, 1, 100, 740, 2000);
	assert(!s.volume_open && s.touches[0].role == ROLE_NONE);
	touch_end(&s, 1, 2050, false);

	/* earbuds that say nothing yet, one missing, charging; other headphones */
	s.media = false;
	s.volume_open = true;
	state(BUDS "left=60\nright=\ncase=60\ncharging=\nmode=normal\n", "-|" SPEAKER "*|" BUDS_OUT);
	draw("one-missing");
	state(BUDS "left=20\nright=80\ncase=60\ncharging=lr\nmode=normal\n", "-|" SPEAKER "*|" BUDS_OUT);
	draw("charging-low");
	state("on=1\nconnected=Headphones\nbattery=\nstreaming=0\nmac=00:11:22:33:44:55\n", "*|" BUDS_OUT);
	draw("unknown");
	assert(s.volume_noise_y < 0 && s.volume_n_outs == 0 && s.volume_ext > 0);
	state("on=1\nconnected=Headphones\nbattery=55\nstreaming=0\nmac=00:11:22:33:44:55\n", "*|" BUDS_OUT "-|" SPEAKER);
	draw("one-level");

	/* a headset while something else is the output: its charge all the
	 * same, closed and opened */
#define OVER_EAR "on=1\nconnected=Philips TAH8506\nbattery=30\nstreaming=0\nmac=00:11:22:33:44:55\n"
	s.volume_open = false;
	state(OVER_EAR "audio=1\n", "*|" SPEAKER "-|" JACK);
	draw("connected-only");
	assert(banner_h(&s) == VOLUME_H + OUTPUT_H);
	tap(100, VOLUME_H + 20);
	draw("connected-only-open");
	assert(s.volume_open && s.volume_noise_y < 0 && s.volume_n_outs == 1);
	assert(s.volume_outs_y == VOLUME_H + OUTPUT_H + BT_NAME_H + BT_PARTS_H + 14);
	s.volume_open = false;
	state(OVER_EAR "audio=1\n", "*|" SPEAKER);
	tap(100, VOLUME_H + 20);
	assert(s.volume_open && s.volume_ext > 0);	/* the only output, and still something to tell */
	/* a keyboard's charge is not the sound's business */
	state(OVER_EAR "audio=0\n", "*|" SPEAKER);
	draw("keyboard");
	assert(s.volume_ext == 0);
	/* earbuds' noise control too, in landscape as well */
	state(BUDS "left=80\nright=60\ncase=100\nmode=noise\naudio=1\n", "*|" SPEAKER "-|" BUDS_OUT);
	draw("speaker-earbuds");
	assert(s.volume_noise_y > 0 && s.volume_n_outs == 1);
	s.height = 360;
	draw("speaker-earbuds-landscape");
	assert(banner_h(&s) <= 360);
	s.height = 760;

	/* landscape: it fits, by leaving the track out */
	state(BUDS "left=80\nright=60\ncase=100\ncharging=\nmode=noise\n", "-|" SPEAKER "*|" BUDS_OUT);
	s.media = true;
	int height = s.height;
	s.height = 360;
	draw("landscape");
	assert(banner_h(&s) <= 360 && s.volume_n_outs == 1);
	s.height = height;
	s.theme = THEME_LIGHT;
	draw("light");
	s.theme = 0;

	/* a device has connected: over the lock screen too, not over the volume,
	 * and not on a dark screen */
	s.volume_open = false;
	s.volume_y = 0;
	bt_card_show(&s);
	assert(!bt_card_shown(&s));
	s.volume_y = -400;
	s.screen_on = false;
	bt_card_show(&s);
	assert(!s.bt_card_h);
	s.screen_on = s.locked = true;
	g_dump_name = "connected";
	bt_card_show(&s);
	g_dump_name = NULL;
	assert(s.bt_card_h == 68 + BT_PARTS_H + 12);

	/* media keys go to the player, and other keys do not */
	fake("playerctl");
	assert(media_key(&s, KEY_PLAYCD, true) && !strcmp(told(), "playerctl play\n"));
	assert(media_key(&s, KEY_NEXTSONG, true) && !strcmp(told(), "playerctl next\n"));
	assert(media_key(&s, KEY_PAUSECD, false) && !told()[0]);
	assert(!media_key(&s, KEY_VOLUMEUP, true) && !media_key(&s, KEY_A, true));

	snprintf(path, sizeof(path), "rm -r '%s'", dir);
	assert(system(path) != 126);
	puts("PASS: the volume banner opened, its taps, the banner of a new device, media keys");
	return 0;
}
