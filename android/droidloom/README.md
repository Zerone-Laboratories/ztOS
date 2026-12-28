# Droidloom Integration Guide for ztOS

This directory documents how to integrate **[Droidloom](https://github.com/denialwm/droidloom)**
(AOSP 17 running in Linux namespaces with native per-app Wayland windows and
native DRM rendering) into **ztOS**, including every kernel, compositor
(`ztmetro`), notification daemon (`ztnotifyd`), Settings (`ztsettings`), and
systemd change verified on real ARM64 hardware (Infinix Hot 11 / X662 —
MT6769, Mali-G52 Panfrost, 4 GB RAM, mainline Linux 7.4).

> **Note:** The `ztsettings` integration (`PAGE_DROIDLOOM`) is included in
> this PR and auto-hides when Droidloom is not installed, so Waydroid/S9 setups
> see zero UI changes. The `ztmetro` and `ztnotifyd` hooks below are documented
> as reference patches so maintainers can decide how to integrate them cleanly
> alongside Waydroid.

---

## Architecture Overview

Unlike Waydroid's single full-screen container window, Droidloom gives each
Android app its own Wayland `xdg_toplevel` backed by a shared
`droidloom-wayland` process, rendering directly on the host GPU (`panfrost`,
`panthor`, `adreno`/`msm`, AMD, or Intel) via DMA-BUF.

---

## 1. Kernel Requirements & Real-World Blockers Solved

### Required Baseline Options
- **BinderFS (pick the driver matching your kernel):**
  - **Linux 7.4+ (Rust binder):** `CONFIG_RUST=y`,
    `CONFIG_ANDROID_BINDER_IPC_RUST=y`,
    `CONFIG_ANDROID_BINDER_DEVICES="binder,hwbinder,vndbinder"`
    (requires host `rust-src` + `bindgen`).
  - **Linux 7.1+ (C binder):** `CONFIG_ANDROID_BINDER_IPC=y`,
    `CONFIG_ANDROID_BINDERFS=y`,
    `CONFIG_ANDROID_BINDER_DEVICES="binder,hwbinder,vndbinder"`.
- **Namespaces, cgroups, memory & IPC:**
  - `CONFIG_CGROUPS=y`, `CONFIG_MEMCG=y`, `CONFIG_CPUSETS=y`,
    `CONFIG_CGROUP_FREEZER=y`, `CONFIG_NAMESPACES=y`, `CONFIG_USER_NS=y`,
    `CONFIG_PID_NS=y`, `CONFIG_NET_NS=y`, `CONFIG_IPC_NS=y`, `CONFIG_UTS_NS=y`
  - `CONFIG_PSI=y`, `CONFIG_MEMFD_CREATE=y`, `CONFIG_SECCOMP=y`,
    `CONFIG_SECCOMP_FILTER=y`, `CONFIG_DMABUF_HEAPS=y`,
    `CONFIG_DMABUF_HEAPS_SYSTEM=y`, `CONFIG_DMABUF_HEAPS_CMA=y`
  - `CONFIG_IKCONFIG=y`, `CONFIG_IKCONFIG_PROC=y` (used by `droidloom-doctor`).
- **Container networking:**
  - `CONFIG_NETFILTER_NETLINK=y`, `CONFIG_NF_TABLES=y`,
    `CONFIG_NF_TABLES_INET=y`, `CONFIG_NF_TABLES_IPV4=y`,
    `CONFIG_NF_TABLES_IPV6=y`, `CONFIG_NF_CONNTRACK=y`, `CONFIG_NF_NAT=y`,
    `CONFIG_NFT_NAT=y`, `CONFIG_NFT_MASQ=y`, `CONFIG_NFT_CT=y`,
    `CONFIG_BRIDGE=y`, `CONFIG_VETH=y`.

### Three Critical Blockers Found During Bring-Up

1. **`SurfaceFlinger` / `composer3` abort (`bootstrap fence handoff failed: -5`):**
   - **Cause:** DRM driver did not advertise timeline syncobj support.
   - **Fix:** Enable `DRIVER_SYNCOBJ_TIMELINE` in the DRM driver (e.g. Panfrost)
     so Android `composer3` and `SurfaceFlinger` can hand off explicit fences.

2. **`netd` boot loop (`Failed to initialize RouteController: Operation not supported on transport endpoint`):**
   - **Cause:** Missing Linux policy-routing / `FIB_RULES` kernel options.
   - **Fix:** Enable:
     ```kconfig
     CONFIG_IP_ADVANCED_ROUTER=y
     CONFIG_IP_MULTIPLE_TABLES=y      # selects CONFIG_FIB_RULES
     CONFIG_IPV6_MULTIPLE_TABLES=y    # selects CONFIG_FIB_RULES
     CONFIG_CPUSETS_V1=y              # selects CONFIG_PROC_PID_CPUSET
     ```

3. **Kernel Oops / `rtnl_lock` deadlock when Droidloom starts its container network:**
   - **Cause:** Out-of-tree vendor Wi-Fi drivers (e.g. MediaTek `wlan_drv_gen4m_6768.ko`)
     listening to `inetaddr_notifier` / `netdev_event` sometimes match *any*
     interface named `wlan*` across network namespaces. When Droidloom assigns
     `10.177.0.2/30` to its `veth` `wlan0`, the driver reads foreign
     `netdev_priv` while holding `rtnl_lock` and panics/freezes.
   - **Fix:** Verify interface ownership inside the notifier callback using
     `container_of(nb, struct GLUE_INFO, inetaddr_notifier)` and checking
     `prDevHandler` / BSS interface lookup before touching `netdev_priv`.

---

## 2. Userspace Installation (Arch Linux ARM / ztOS)

1. Add the `[droidloom]` pacman repository to `/etc/pacman.conf` (back it up first).
2. Install **without** running `pacman -Syu` so custom ztOS, Mesa, and wlroots
   packages are never overwritten:
   ```sh
   sudo pacman -Sy --needed droidloom-base droidloom-image droidloom-runtime \
     android-tools fmt protobuf
   ```
   *(Optionally add `droidloom-gui` if desired; omit GApps on RAM-constrained devices.)*
3. Configure subordinate IDs for the desktop user (e.g. `zerone`):
   ```text
   # /etc/subuid and /etc/subgid
   zerone:100000:65536
   ```
4. Mount `binderfs` persistently at `/dev/binderfs` (providing `binder`,
   `hwbinder`, `vndbinder`).
5. Run `droidloom-package-helper setup` for the desktop user to select native
   GPU rendering (`/dev/dri/renderD128`, GPU forwarding off) and verify with
   `droidloom-doctor`.

---

## 3. `ztmetro` Compositor Modifications

All six hooks below live in `ztmetro/ztmetro.c` and are small, self-contained,
and do not affect Waydroid or native apps:

### 3.1 `denial_insets_manager_v1` (v3) — OSK `adjustResize` & Zero Double Padding
- Advertise a `wl_global` for `denial_insets_manager_v1` (version 3) implementing:
  - `set_self_managed(surface)`
  - `get_keyboard_inset(id, surface)` → creates a `denial_keyboard_inset_v1`
    object and posts `inset(height_logical_px, 0)` from `kb_insets_update()`
    whenever the ztOS on-screen keyboard opens, closes, or switches focus.
    Android maps this to `InsetsSource(type=ime)` so `adjustResize` moves
    chat input bars cleanly above the keyboard without resizing the Wayland surface.
  - `get_system_insets(id, surface)` → creates a `denial_system_insets_v1`
    object and immediately posts `insets(0, 0)`. Without v3, `droidloom-wayland`
    falls back to hardcoded `top=48 / bottom=24` double padding even though
    `ztmetro` already reserves its own status and nav bars.
- In `osk_lift()`, skip lifting any surface for which
  `surface_has_kb_inset(server, surface)` is true (prevents double-shifting).

### 3.2 Shared-Process Multi-Window Lifecycle (`toplevel->droidloom_window`)
- When inspecting `/proc/<pid>/exe` on a new `xdg_toplevel`, set:
  ```c
  toplevel->droidloom_window = name && strcmp(name + 1, "droidloom-wayland") == 0;
  ```
- When closing a card from Recents/app switcher, **never** send `SIGTERM` to
  `pid` for a `droidloom_window` (all Android windows share one
  `droidloom-wayland` process). Hide the card and send
  `wlr_xdg_toplevel_send_close(gone->xdg_toplevel)` only so the rest of the
  runtime and open Android apps stay alive.

### 3.3 Hardware / Nav Bar Back Key Routing
- When `server->shown && server->shown->droidloom_window`, send `KEY_BACK`
  instead of `KEY_ESC` from `vkbd_send()` so Android's in-app back stack works
  natively.

### 3.4 Launch Deduplication & Hard Lockout
- In the app launcher path, intercept commands containing `droidloomctl launch `:
  1. **Hard lockout:** Re-read `/var/lib/ztos/droidloom.state` via
     `droidloom_refresh_state()`. If `off` (or `0`), abort immediately, show a
     toast (`"Droidloom is OFF — enable it in Settings > Droidloom"`), and do
     not wake or spawn anything.
  2. **Window deduplication:** Extract `<pkg>` after `droidloomctl launch `. If
     a mapped, non-hidden `xdg_toplevel` with matching `app_id` already exists,
     call `show_toplevel(server, t)` directly instead of launching again.

### 3.5 Start Screen `TK_DROIDLOOM` Tile & `ztmetro.ctl` Refresh
- Add tile kind `TK_DROIDLOOM`, matched when command contains
  `zt-droidloom-switch` or label is `"Droidloom"` / `"Droidloom Switch"`.
- Render a clean WP 8.1 status tile:
  - Accent background + bright `"ON"` when enabled.
  - Dark muted `#2B2B2B` background + dimmed `"OFF"` when disabled.
- Handle `droidloom refresh` on `ztmetro.ctl`: reload
  `/var/lib/ztos/droidloom.state`, redraw every `TK_DROIDLOOM` tile, and damage
  the output.

### 3.6 Tile-to-Package Signal Mapping
- In `command_key()`, parse both `ztos-android` and `droidloomctl`:
  ```c
  if ((!strcmp(base, "ztos-android") || !strcmp(base, "droidloomctl")) &&
          sscanf(after, " launch %159s", pkg) == 1) {
      snprintf(out, size, "%s", pkg);
      return;
  }
  ```
- In `tile_for_key()`, normalize keys prefixed with `droidloom_` by replacing
  `_` with `.` (e.g. `droidloom_com_spotify_music` → `com.spotify.music`) so
  MPRIS and notification signals match pinned Android Start tiles.

---

## 4. `ztnotifyd` Bridge Modifications

- In `ztnotifyd/ztnotifyd.c`, apply the same `droidloom_` MPRIS bus suffix
  normalization (`droidloom_com_spotify_music` → `com.spotify.music`) before
  emitting `signal <key>|...` to `ztmetro`.
- This lets Android `MediaSession` artwork, track/artist metadata, and
  notification counts drive pinned Live Tiles automatically.

---

## 5. `ztsettings` Integration (`PAGE_DROIDLOOM` — Included in This PR)

- Added `PAGE_DROIDLOOM` (`ztsettings droidloom`) under
  **Settings → applications → droidloom**, hidden automatically when neither
  `/usr/local/bin/zt-droidloom-ctl` nor `/usr/bin/droidloomctl` is present.
- Provides:
  - **Android runtime** ON/OFF switch (runs `sudo -n /usr/local/bin/zt-droidloom-ctl on|off`
    detached so the Wayland UI never blocks).
  - Live **Status**, **Services** (`droidloomd` + `droidloom-wayland`),
    **Memory** (RSS sum read directly from `/proc`, zero subprocess polling),
    and **State file** fields refreshed every 1.5 s while the page is open.
  - **Restart Android runtime** button when enabled.
- Rewire any Start screen `Droidloom` tile to `Exec=ztsettings droidloom` —
  matching `label == "Droidloom"` preserves the `TK_DROIDLOOM` `ON`/`OFF` live
  tile with no separate toggle binary needed.

---

## 6. Systemd Units, Multitasking Tuning, WebView, Audio & LAN

Install the reference files from this directory:

- **Hard ON/OFF/restart control:**
  - `sudo install -m 0755 zt-droidloom-ctl /usr/local/bin/zt-droidloom-ctl`
  - `sudo install -m 0440 zt-droidloom-ctl.sudoers /etc/sudoers.d/zt-droidloom-ctl`
  - Turning OFF cleanly runs `droidloomctl stop --cell`, stops & disables &
    **masks** `droidloom.service`, `droidloom-{audio,gpu,devices}.socket`, and
    `droidloomd.service`, terminates leftover `droidloom-wayland`/`droidloomd`
    processes, and notifies `ztmetro.ctl`.
- **User drop-in (`droidloom-mobile.conf.example`):**
  - Copy to `~/.config/systemd/user/droidloom.service.d/10-mobile.conf`.
  - Sets `WAYLAND_DISPLAY=wayland-0`, `DROIDLOOM_MODE=mobile`, big.LITTLE CPU
    affinity, and resets `ExecStartPost` with
    `DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent` so `droidloomctl start --cell`
    cannot hang waiting on the host session bus.
- **System drop-in (`droidloomd-tuning.conf.example`):**
  - Copy to `/etc/systemd/system/droidloomd.service.d/10-tuning.conf`.
  - Applies `MemoryHigh`/`MemoryMax`/`MemorySwapMax` caps for 4 GB RAM devices.
- **Boot-time Android tuning & WebView fix (`zt-droidloom-tune.sh.example`):**
  - Wait for `sys.boot_completed=1` over ADB (`10.177.0.2:5555`).
  - Enable `cached_apps_freezer`, compaction, and `max_cached_processes=16`
    (tested holding 6–8 concurrent Android apps responsive on 4 GB RAM).
  - If `settings get global webview_provider` is empty/`null`, set it to
    `com.android.webview` to prevent crashes in WebView-based browsers/apps.
- **Audio / Mic:** Droidloom integrates with PipeWire via
  `droidloom-audio.socket`; ensure the internal mic is exposed as the default
  48 kHz PipeWire source for voice apps.
- **LAN peer discovery (optional):** Containerized apps needing multicast/LAN
  discovery (e.g. LocalSend on TCP/UDP `53317`) require a host bridge/relay
  service forwarding LAN traffic to the Droidloom `veth` subnet (`10.177.0.2`).

---

## 7. Quick Verification Checklist

- [ ] `droidloom-doctor` reports `READY (0 blockers)`.
- [ ] `ztsettings --render droidloom /tmp/dl.png` renders cleanly with no overlap.
- [ ] Toggling **OFF** in **Settings → applications → droidloom** stops and masks
      `droidloomd.service` + user sockets, updates the Start tile to `OFF`, and
      blocks launching Android app tiles with a toast.
- [ ] Toggling **ON** unmasks and starts Droidloom cleanly and restores app launches.
- [ ] Closing one Android app in Recents leaves other open Android apps running.
- [ ] Opening the OSK in a chat app resizes the input bar cleanly without double padding.
- [ ] Pressing Back navigates inside the Android app instead of exiting.
