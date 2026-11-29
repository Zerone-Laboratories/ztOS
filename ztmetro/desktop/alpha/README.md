# ztMETRO ALPHA Desktop Release

ztMETRO with Desktop Mode as a session on an x86-64 Arch Linux machine.
Users install it with one line, from https://ztos.online/#desktop:

```
curl -fsSL https://ztos.online/desktop/install.sh | sh
curl -fsSL https://ztos.online/desktop/build.sh | sh        # compiled here, nothing upgraded
curl -fsSL https://ztos.online/desktop/install.sh | sh -s -- --uninstall
```

It installs only the missing packages, from the package lists the system already has. It does not upgrade the system. `--upgrade` (or `ZTMETRO_UPGRADE=1`) runs `pacman -Syu` first. Arch does not support refreshing the lists without upgrading. When the lists or the libraries are too old for the release, the installer says so and stops.

| File | What |
|---|---|
| `install.sh` | The installer, with `@TAG@`, `@COMMIT@` and `@SHA256@` left open. `docs/desktop/install.sh` is the filled copy that ztos.online serves. |
| `build.sh` | The second one-liner (`docs/desktop/build.sh`, filled with the tag). It compiles the release tag against the machine's own libraries, so nothing is upgraded, then runs `install.sh --tarball`. |
| `package.sh` | Packs the built programs into `ztmetro-desktop-alpha-x86_64.tar.gz` and its `.sha256`. |

## Making a release

1. Build in a clean `archlinux` container, so the programs link against the libraries in Arch's repositories today, not one machine's. Without `ztos-ial` installed, the build leaves libztos-ial out and the shell looks for the backlight and battery itself.
   ```
   pacman -Syu --needed base-devel pkgconf wlroots0.20 wayland wayland-protocols libxkbcommon cairo pango \
       librsvg gdk-pixbuf2 pixman libdrm mesa libpulse polkit systemd-libs json-c
   make desktop keyring/zrn-keyring files/ztfiles sound/ztsound ZTMETRO_COMMIT=<commit>
   ```
2. Run `desktop/alpha/package.sh OUT` in the same container.
3. Publish `OUT/*` as a GitHub prerelease named "ztMETRO ALPHA Desktop Release".
4. Fill `install.sh` with the tag, the source commit and the tarball's sha256, then save it as `docs/desktop/install.sh`. GitHub Pages serves `docs/` on `main`.

The tarball holds only ztOS's own files and the Selawik fonts (OFL). The installer fetches the Segoe UI fonts from `os/overlay` at the release commit, the same files `make install-desktop` copies. The Lumia wallpapers are Microsoft's and Nokia's, so they are not shipped. The config the installer writes starts with no background picture. Settings > Backgrounds downloads free ones.

## Test

Each release is tested in a fresh `archlinux` container (`docker run --device /dev/dri`):

1. Install as a sudo user with `ZTMETRO_URL=file://…` pointing at the local tarball.
2. Run `ztmetro-session` headless with `WLR_BACKENDS=headless WLR_RENDERER=gles2 WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128`.
3. Uninstall. Nothing of the release may be left in `/usr/local`.
