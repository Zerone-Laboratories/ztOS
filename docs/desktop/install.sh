#!/bin/sh
# ztMETRO ALPHA Desktop Release: installs ztOS's Metro shell on an x86-64
# Arch Linux machine as a session beside the ones it has.
#
#   curl -fsSL https://ztos.online/desktop/install.sh | sh
#   curl -fsSL https://ztos.online/desktop/install.sh | sh -s -- --upgrade
#   curl -fsSL https://ztos.online/desktop/install.sh | sh -s -- --uninstall
#   sh install.sh --tarball FILE   (a tarball made by package.sh; build.sh uses it)
#
# --upgrade also brings the whole system up to date (pacman -Syu). Without it
# only the missing packages are installed, from the package lists the system
# already has; if those are too old for the release, it says so and stops.
#
# What it does: installs the packages the shell needs with pacman (no system
# upgrade unless --upgrade), unpacks the
# release (programs in /usr/local/bin, a "ztMETRO" entry in
# /usr/share/wayland-sessions), fetches the Segoe UI fonts from the ztOS
# repository, and writes ~/.config/ztmetro/config (Desktop Mode on) unless one
# is there. Nothing else is changed: the login manager stays as it is.
# Source: ztmetro/desktop/alpha/ in https://github.com/Zerone-Laboratories/ztOS
set -eu

TAG=ztmetro-desktop-alpha-1
COMMIT=61b902b
SHA256=775e975599fe89f956d2f66e2290c65ebb1d7381672c061e2e2305551ef5ca9d
NAME=ztmetro-desktop-alpha-x86_64
URL=${ZTMETRO_URL:-https://github.com/Zerone-Laboratories/ztOS/releases/download/$TAG/$NAME.tar.gz}
# the fonts and their fontconfig rule, from the commit that has them all (the
# boot font, segoe_slboot.ttf, came after the release's own commit)
FONTS_REF=e489d24
FONTS_URL=https://raw.githubusercontent.com/Zerone-Laboratories/ztOS/$FONTS_REF/os/overlay/usr/local/share/fonts/segoe
FONTS_CONF_URL=https://raw.githubusercontent.com/Zerone-Laboratories/ztOS/$FONTS_REF/os/overlay/etc/fonts/conf.d/45-ztos-segoe.conf
FONTS="SegMDL2.ttf Segoe_EULA.txt segoeui.ttf segoeuib.ttf segoeuil.ttf segoeuisl.ttf seguisb.ttf seguisym.ttf segoe_slboot.ttf"
SHARE=/usr/local/share/ztmetro-alpha

# what the shell and its apps link against or call
PKGS="wlroots0.20 wayland libinput libxkbcommon xkeyboard-config mesa cairo pango librsvg
pixman gdk-pixbuf2 libdrm libpulse polkit json-c systemd-libs gnome-keyring libsecret
playerctl brightnessctl wl-clipboard networkmanager bluez-utils iio-sensor-proxy foot
noto-fonts noto-fonts-emoji ttf-dejavu libjxl curl"

say() { printf '\033[1m:: %s\033[0m\n' "$*"; }
die() { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }

if [ "$(id -u)" -eq 0 ]; then
	SUDO=""; USER_NAME=${SUDO_USER:-}
else
	command -v sudo >/dev/null || die "sudo is needed (or run this as root)"
	SUDO=sudo; USER_NAME=$(id -un)
fi
# pacman and sudo ask on the terminal: this script itself comes in on stdin
TTY=/dev/null; [ -r /dev/tty ] && (: </dev/tty) 2>/dev/null && TTY=/dev/tty

uninstall() {
	[ -f "$SHARE/manifest" ] || die "ztMETRO ALPHA is not installed (no $SHARE/manifest)"
	say "Removing ztMETRO ALPHA"
	while read -r f; do $SUDO rm -f "$f"; done < "$SHARE/manifest"
	for f in $FONTS; do $SUDO rm -f "/usr/local/share/fonts/segoe/$f"; done
	$SUDO rmdir /usr/local/share/fonts/segoe /usr/local/share/fonts/selawik "$SHARE" 2>/dev/null || true
	$SUDO fc-cache -f >/dev/null 2>&1 || true
	say "Done. Your ~/.config/ztmetro is kept; the pacman packages stay installed."
	exit 0
}
UPGRADE=${ZTMETRO_UPGRADE:-}
TARBALL=""
while [ $# -gt 0 ]; do
	case $1 in
	--uninstall) uninstall ;;
	--upgrade) UPGRADE=1 ;;
	--tarball) [ $# -ge 2 ] || die "--tarball needs a file"; TARBALL=$2; shift ;;
	*) die "unknown option $1 (use --upgrade, --uninstall or --tarball FILE)" ;;
	esac
	shift
done
[ -z "$TARBALL" ] || [ -f "$TARBALL" ] || die "no such tarball: $TARBALL"

[ "$(uname -m)" = x86_64 ] || die "this release is for x86-64 machines (this one is $(uname -m))"
[ -f /etc/arch-release ] && command -v pacman >/dev/null ||
	die "this ALPHA runs on Arch Linux only (it needs wlroots 0.20 from Arch's repositories)"

cat <<MSG

  ztMETRO  ALPHA Desktop Release ($TAG)
  ztOS's Metro shell for x86-64 Arch Linux. An alpha: expect rough edges.

  This will:
    - $( [ -n "$UPGRADE" ] && echo "upgrade the whole system (--upgrade: pacman -Syu) and install the shell's packages" || echo "install the shell's missing packages (pacman -S --needed); the system is not upgraded")
    - put the shell in /usr/local and a "ztMETRO" session in your login menu
    - fetch the Segoe fonts, Segoe Boot's progress ring among them (Microsoft's; their licence comes with them)
  Your login manager and other desktops are not changed.

MSG

say "Installing packages"
# shellcheck disable=SC2086
# Arch does not support refreshing the package lists without upgrading (a
# partial upgrade), so the choice is: the lists the system has, or -Syu.
PACMAN_OP=-S; [ -n "$UPGRADE" ] && PACMAN_OP=-Syu
CONFIRM=""; [ "$TTY" = /dev/tty ] || CONFIRM=--noconfirm
if ! $SUDO pacman $PACMAN_OP --needed $CONFIRM $PKGS <"$TTY"; then
	[ -n "$UPGRADE" ] && die "pacman could not install the packages"
	die "pacman could not install the packages from this system's package lists.
  If it could not find or download one, the lists are older than this release: run it with
  --upgrade (curl -fsSL https://ztos.online/desktop/install.sh | sh -s -- --upgrade), or
  update the system yourself (sudo pacman -Syu) and run it again."
fi
# PulseAudio's API for the shell's sounds: PipeWire's, unless PulseAudio is there
if ! pacman -Qq pulseaudio >/dev/null 2>&1 && ! pacman -Qq pipewire-pulse >/dev/null 2>&1; then
	$SUDO pacman -S --needed --noconfirm pipewire pipewire-pulse wireplumber </dev/null || true
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [ -n "$TARBALL" ]; then
	cp "$TARBALL" "$tmp/$NAME.tar.gz"	# built on this machine (build.sh): no checksum to hold it to
else
	say "Downloading $NAME"
	curl -fL --progress-bar -o "$tmp/$NAME.tar.gz" "$URL"
	echo "$SHA256  $tmp/$NAME.tar.gz" | sha256sum -c --quiet - || die "the download's checksum is wrong; try again"
fi

say "Installing ztMETRO"
[ -f "$SHARE/manifest" ] && while read -r f; do $SUDO rm -f "$f"; done < "$SHARE/manifest"
$SUDO tar -xzf "$tmp/$NAME.tar.gz" -C / --strip-components=1 --no-same-owner --no-overwrite-dir
for p in ztmetro ztsettings ztapps; do
	if ldd "/usr/local/bin/$p" | grep -q "not found"; then
		ldd "/usr/local/bin/$p" | grep "not found" >&2
		die "$p needs newer libraries than this system has (above); run this again with --upgrade, or build it against this system's libraries instead: curl -fsSL https://ztos.online/desktop/build.sh | sh"
	fi
done

say "Fetching the Segoe fonts"
$SUDO mkdir -p /usr/local/share/fonts/segoe
for f in $FONTS; do
	curl -fsSL -o "$tmp/$f" "$FONTS_URL/$f" && $SUDO install -m644 "$tmp/$f" "/usr/local/share/fonts/segoe/$f" ||
		echo "  (could not fetch $f: the shell falls back to Selawik and Noto, and draws its own progress ring)"
done
# the rule that keeps the boot font (which also calls itself "Segoe UI") to
# its own name, so it never stands in for Segoe UI's text
curl -fsSL -o "$tmp/45-ztos-segoe.conf" "$FONTS_CONF_URL" &&
	$SUDO install -Dm644 "$tmp/45-ztos-segoe.conf" /etc/fonts/conf.d/45-ztos-segoe.conf ||
	echo "  (could not fetch the fonts' fontconfig rule)"
$SUDO fc-cache -f >/dev/null 2>&1 || true

if [ -n "$USER_NAME" ]; then
	home=$(getent passwd "$USER_NAME" | cut -d: -f6)
	cfg=$home/.config/ztmetro/config
	if [ -n "$home" ] && [ ! -e "$cfg" ]; then
		say "Writing $cfg"
		$SUDO install -d -o "$USER_NAME" -g "$(id -gn "$USER_NAME")" "$home/.config" "$home/.config/ztmetro"
		$SUDO tee "$cfg" >/dev/null <<CFG
# ztMETRO on a desktop (the ALPHA Desktop Release's defaults)
# Desktop Mode: apps tiled beside Start, Meta for Start, Alt+Tab, Meta+Up/Down for desktops
mode = desktop
desktop_mode = on
# no Android unless an Android app is opened (Waydroid is not installed by this release)
waydroid_at_boot = off
theme = dark
display_size = compact
# no background picture to begin with: Settings > Backgrounds downloads free ones
start_wallpaper =
lock_wallpaper =
CFG
		$SUDO chown "$USER_NAME:$(id -gn "$USER_NAME")" "$cfg"
	fi
fi

dm=$(systemctl is-enabled display-manager.service >/dev/null 2>&1 && \
	basename "$(readlink -f /etc/systemd/system/display-manager.service)" .service || true)
cat <<MSG

  ztMETRO ALPHA is installed ($(cat "$SHARE/COMMIT" 2>/dev/null)).

MSG
if [ -n "$dm" ]; then
	echo "  Log out, pick the \"ztMETRO\" session on the $dm login screen, and log in."
else
	echo "  No login manager is enabled: log in on a text console and run  ztmetro-session"
fi
cat <<MSG
  Swipe the lock screen up (or drag it with the mouse). Meta opens Start.
  Shell log: ~/.local/state/ztmetro.log
  Remove it: curl -fsSL https://ztos.online/desktop/install.sh | sh -s -- --uninstall

MSG
