#!/bin/sh
# package.sh OUTDIR: the ztMETRO ALPHA Desktop Release tarball for x86-64
# Arch Linux, from programs already built in ztmetro/ (`make desktop
# keyring/zrn-keyring files/ztfiles sound/ztsound`, in a clean archlinux
# container so the libraries match the current Arch repos; see README.md).
#
# Only ztOS's own files go in. The Segoe UI fonts are not packed: install.sh
# fetches them from this repository at the release's commit, as
# `make install-desktop` copies them from os/overlay.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src=$(cd "$here/../.." && pwd)		# ztmetro/
top=$(cd "$src/.." && pwd)		# the repository
out=${1:?usage: package.sh OUTDIR}
name=ztmetro-desktop-alpha-x86_64
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
r=$stage/$name
b=$r/usr/local/bin
mkdir -p "$b"
for f in ztmetro apps/ztapps settings/ztsettings notifyd/ztnotifyd sounds/ztos-sounds \
	auth/ztos-polkit-agent keyring/zrn-keyring files/ztfiles sound/ztsound; do
	[ "$(od -An -tx1 -j18 -N2 "$src/$f" | tr -d ' \n')" = 3e00 ] ||
		{ echo "$f: not an x86-64 program" >&2; exit 1; }
	install -m755 "$src/$f" "$b/"
done
install -m755 "$src/ztmetro-session" "$src/desktop/zrn-iio-orient" "$b/"
install -m755 "$top/os/overlay/usr/local/bin/ztos-askpass" "$top/os/overlay/usr/local/bin/ztos-bt-state" "$b/"
install -Dm644 -t "$r/usr/local/share/fonts/selawik" "$top"/os/fonts/selawik/*
install -Dm644 -t "$r/usr/local/share/sounds/ztos/keyboard" "$top"/os/overlay/usr/local/share/sounds/ztos/keyboard/*.wav
install -Dm644 -t "$r/usr/local/share/applications" "$src/files/ztfiles.desktop" "$src/sound/ztsound.desktop"
install -Dm644 -t "$r/usr/local/share/icons/hicolor/scalable/apps" "$src/files/ztfiles.svg" "$src/sound/ztsound.svg"
install -Dm644 "$top/os/overlay/etc/fonts/conf.d/45-ztos-segoe.conf" "$r/etc/fonts/conf.d/45-ztos-segoe.conf"
install -Dm644 "$src/desktop/ztmetro.desktop" "$r/usr/share/wayland-sessions/ztmetro.desktop"
install -Dm644 "$src/desktop/50-zrn-iio-orient.rules" "$r/etc/polkit-1/rules.d/50-zrn-iio-orient.rules"
install -Dm644 "$src/VERSION" "$r/usr/local/share/ztmetro-alpha/VERSION"
git -C "$top" rev-parse --short HEAD > "$r/usr/local/share/ztmetro-alpha/COMMIT" 2>/dev/null ||
	echo "${ZTMETRO_COMMIT:-unknown}" > "$r/usr/local/share/ztmetro-alpha/COMMIT"
install -Dm644 "$top/LICENSE" "$r/usr/local/share/ztmetro-alpha/LICENSE"
(cd "$r" && find . -type f ! -path ./usr/local/share/ztmetro-alpha/manifest | sed 's|^\./|/|' | sort) \
	> "$stage/manifest"
install -m644 "$stage/manifest" "$r/usr/local/share/ztmetro-alpha/manifest"
echo /usr/local/share/ztmetro-alpha/manifest >> "$r/usr/local/share/ztmetro-alpha/manifest"
mkdir -p "$out"
tar -C "$stage" --owner=0 --group=0 -czf "$out/$name.tar.gz" "$name"
(cd "$out" && sha256sum "$name.tar.gz" > "$name.tar.gz.sha256")
cat "$out/$name.tar.gz.sha256"
