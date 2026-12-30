#!/bin/sh
# ztMETRO ALPHA Desktop Release, compiled on this machine: for an x86-64 Arch
# Linux system that should not be upgraded. The shell is built against the
# libraries this system already has, so nothing installed is upgraded.
#
#   curl -fsSL https://ztos.online/desktop/build.sh | sh
#   curl -fsSL https://ztos.online/desktop/build.sh | sh -s -- --upgrade   (pacman -Syu first)
#
# It installs the compiler and the libraries' headers that are missing
# (pacman -S --needed, from the package lists the system has), fetches the
# shell's source at the release tag (about 10 MB), builds it as you, packs it
# with package.sh and installs that with install.sh --tarball. To remove it:
#   curl -fsSL https://ztos.online/desktop/install.sh | sh -s -- --uninstall
# Source: ztmetro/desktop/alpha/ in https://github.com/Zerone-Laboratories/ztOS
set -eu

TAG=ztmetro-desktop-alpha-1
REF=${ZTMETRO_REF:-$TAG}
REPO=https://github.com/Zerone-Laboratories/ztOS.git
INSTALLER=${ZTMETRO_INSTALLER:-https://ztos.online/desktop/install.sh}
BUILD_PKGS="base-devel pkgconf git curl wayland-protocols wlroots0.20 wayland libinput libxkbcommon
mesa cairo pango librsvg gdk-pixbuf2 pixman libdrm libpulse polkit json-c systemd-libs"

say() { printf '\033[1m:: %s\033[0m\n' "$*"; }
die() { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }

UPGRADE=""
for a in "$@"; do
	case $a in
	--upgrade) UPGRADE=1 ;;
	*) die "unknown option $a (use --upgrade)" ;;
	esac
done
[ "$(uname -m)" = x86_64 ] || die "this release is for x86-64 machines (this one is $(uname -m))"
[ -f /etc/arch-release ] && command -v pacman >/dev/null ||
	die "this ALPHA builds on Arch Linux only (it needs wlroots 0.20 from Arch's repositories)"
if [ "$(id -u)" -eq 0 ]; then SUDO=""; else
	command -v sudo >/dev/null || die "sudo is needed (or run this as root)"; SUDO=sudo
fi
TTY=/dev/null; [ -r /dev/tty ] && (: </dev/tty) 2>/dev/null && TTY=/dev/tty
CONFIRM=""; [ "$TTY" = /dev/tty ] || CONFIRM=--noconfirm

cat <<MSG

  ztMETRO  ALPHA Desktop Release ($REF), built on this machine
  This will:
    - $( [ -n "$UPGRADE" ] && echo "upgrade the whole system (--upgrade: pacman -Syu) and install what the build needs" || echo "install what the build needs that is missing (pacman -S --needed); the system is not upgraded")
    - fetch the source and compile it as $(id -un) (a few minutes)
    - install it the same way install.sh does

MSG

say "Installing what the build needs"
PACMAN_OP=-S; [ -n "$UPGRADE" ] && PACMAN_OP=-Syu
# shellcheck disable=SC2086
$SUDO pacman $PACMAN_OP --needed $CONFIRM $BUILD_PKGS <"$TTY" ||
	die "pacman could not install the build's packages from this system's package lists.
  If one was missing (wlroots0.20 came to Arch in 2026), run this with --upgrade."

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
say "Fetching the source ($REF)"
git clone -q --depth 1 --branch "$REF" --filter=blob:none --sparse "$REPO" "$tmp/src"
git -C "$tmp/src" sparse-checkout set ztmetro os/overlay/usr/local/bin os/overlay/usr/local/share/sounds \
	os/overlay/etc/fonts os/fonts/selawik
commit=$(git -C "$tmp/src" rev-parse --short HEAD)

say "Compiling ztMETRO ($commit)"
make -C "$tmp/src/ztmetro" -j"$(nproc)" desktop keyring/zrn-keyring files/ztfiles sound/ztsound \
	ZTMETRO_COMMIT="$commit" >"$tmp/build.log" 2>&1 || {
	tail -n 30 "$tmp/build.log" >&2
	cp "$tmp/build.log" "${TMPDIR:-/tmp}/ztmetro-build.log" 2>/dev/null || true
	die "the build failed (the whole log: ${TMPDIR:-/tmp}/ztmetro-build.log)"
}
sh "$tmp/src/ztmetro/desktop/alpha/package.sh" "$tmp/out" >/dev/null

say "Installing"
curl -fsSL -o "$tmp/install.sh" "$INSTALLER"
sh "$tmp/install.sh" --tarball "$tmp/out/ztmetro-desktop-alpha-x86_64.tar.gz" </dev/null
