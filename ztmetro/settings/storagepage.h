/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Capacity reads only: no directory traversal or storage writes on redraw. */
#ifndef ZTSETTINGS_STORAGEPAGE_H
#define ZTSETTINGS_STORAGEPAGE_H
#include <mntent.h>

struct storage_volume {
	bool available;
	double total, used, free, reserved;
};

static struct storage_volume storage_volume_read(const char *path) {
	struct statvfs fs;
	struct storage_volume v = {0};
	if (statvfs(path, &fs) != 0 || !fs.f_blocks || !fs.f_frsize) return v;
	v.available = true;
	v.total = (double)fs.f_blocks * fs.f_frsize;
	v.used = (double)(fs.f_blocks - fs.f_bfree) * fs.f_frsize;
	v.free = (double)fs.f_bavail * fs.f_frsize;
	v.reserved = fs.f_bfree > fs.f_bavail ? (double)(fs.f_bfree - fs.f_bavail) * fs.f_frsize : 0;
	return v;
}

static void storage_summary(char *out, size_t size) {
	struct storage_volume v = storage_volume_read("/");
	if (v.available) snprintf(out, size, "%.1f GiB free of %.1f GiB", v.free / 1073741824., v.total / 1073741824.);
	else snprintf(out, size, "capacity unavailable");
}

static double storage_draw_volume(cairo_t *cr, double y, const char *title,
		const char *detail, struct storage_volume v) {
	zmc_fg(cr);
	zmc_text(cr, title, FONT_SEMILIGHT, 24, MARGIN, y, zmc.width - 2 * MARGIN);
	y += 36;
	if (!v.available) {
		cairo_set_source_rgb(cr, .6, .6, .6);
		y += zmc_text(cr, "Capacity unavailable", FONT_REGULAR, 15, MARGIN, y, zmc.width - 2 * MARGIN) + 24;
		return y;
	}
	char text[120];
	snprintf(text, sizeof(text), "%.1f GiB free", v.free / 1073741824.);
	bool low = v.free < 512. * 1024 * 1024 || v.free / v.total < .05;
	if (low) cairo_set_source_rgb(cr, .92, .25, .16); else zmc_accent(cr);
	zmc_text(cr, text, FONT_LIGHT, 32, MARGIN, y, zmc.width - 2 * MARGIN);
	y += 45;
	double width = zmc.width - 2 * MARGIN;
	cairo_set_source_rgba(cr, .5, .5, .5, .24);
	cairo_rectangle(cr, MARGIN, y, width, 8); cairo_fill(cr);
	if (low) cairo_set_source_rgb(cr, .92, .25, .16); else zmc_accent(cr);
	double fraction = fmin(1., fmax(0., (v.total - v.free) / v.total));
	cairo_rectangle(cr, MARGIN, y, width * fraction, 8); cairo_fill(cr);
	y += 21;
	cairo_set_source_rgb(cr, .6, .6, .6);
	snprintf(text, sizeof(text), "%.1f GiB in use / %.1f GiB usable", v.used / 1073741824., v.total / 1073741824.);
	y += zmc_text(cr, text, FONT_REGULAR, 14, MARGIN, y, width) + 7;
	if (v.reserved > 1024 * 1024) {
		snprintf(text, sizeof(text), "System reserve: %.0f MiB", v.reserved / 1048576.);
		y += zmc_text(cr, text, FONT_REGULAR, 13, MARGIN, y, width) + 7;
	}
	if (low) y += zmc_text(cr, "Storage is almost full. App installs and downloads may fail.",
		FONT_REGULAR, 14, MARGIN, y, width) + 7;
	y += zmc_text(cr, detail, FONT_REGULAR, 13, MARGIN, y, width) + 26;
	return y;
}

static double draw_storage(cairo_t *cr) {
	double y = zmc_header(cr, "storage");
	y = storage_draw_volume(cr, y, "ztOS apps and data",
		"Applications, downloads, settings and your saved files.", storage_volume_read("/"));
	/* On ordinary installs there is one pool. Only show Crown's host if mounted,
	 * avoiding a duplicate of / on other devices or after an unavailable mount. */
	if (access("/run/ztos-host/unencrypted", F_OK) == 0) {
		y = storage_draw_volume(cr, y, "shared internal space",
			"Shared with Android and saved system images. The ztOS allocation already uses part of this space.",
			storage_volume_read("/run/ztos-host"));
	}
	bool host = false, card = false;
	DIR *dir = opendir("/sys/class/mmc_host");
	struct dirent *entry;
	while (dir && (entry = readdir(dir))) if (!strncmp(entry->d_name, "mmc", 3)) host = true;
	if (dir) closedir(dir);
	dir = opendir("/sys/class/block");
	while (dir && (entry = readdir(dir))) if (!strncmp(entry->d_name, "mmcblk", 6)) card = true;
	if (dir) closedir(dir);
	struct storage_volume sd = {0};
	FILE *mounts = setmntent("/proc/self/mounts", "r");
	struct mntent *mount;
	while (mounts && (mount = getmntent(mounts))) {
		if (!strncmp(mount->mnt_fsname, "/dev/mmcblk", 11)) {
			sd = storage_volume_read(mount->mnt_dir);
			if (sd.available) break;
		}
	}
	if (mounts) endmntent(mounts);
	if (sd.available) y = storage_draw_volume(cr, y, "SD card", "Removable storage.", sd);
	else {
		zmc_fg(cr); zmc_text(cr, "SD card", FONT_SEMILIGHT, 24, MARGIN, y, zmc.width - 2 * MARGIN); y += 36;
		cairo_set_source_rgb(cr, .6, .6, .6);
		const char *state = !host ? "Reader unavailable in this build." :
			card ? "Card detected, not mounted." : "No card detected.";
		y += zmc_text(cr, state, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 26;
	}
	y = zmc_entry(cr, y, "installed apps", "manage application background activity", ACT_OPEN_PAGE, PAGE_INSTALLED_APPS);
	y = zmc_entry(cr, y, "refresh", "read the current free space", ACT_STORAGE_REFRESH, 0);
	return y + 20;
}

static void storage_tick(void) {
	if (zmc.page == PAGE_STORAGE) zmc_redraw();
}
#endif
