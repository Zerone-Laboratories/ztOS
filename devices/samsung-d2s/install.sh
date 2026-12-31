#!/bin/bash
# Put ztOS on a Galaxy Note 10+ (SM-N975F, d2s) that is in TWRP.
#
#   devices/samsung-d2s/install.sh --erase-userdata
#
# THIS ERASES ANDROID'S USER DATA. It writes two partitions, found by name and
# checked: USERDATA (build/d2s/system/root.img) and then BOOT
# (build/d2s/boot-ztos.img). Every piece is read back. A cut cable only means
# running it again: pieces already right are left alone.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
IMG=$ROOT/build/d2s/system/root.img
BOOT=$ROOT/build/d2s/boot-ztos.img
MIB=1048576
CHUNK=256

[ "${1:-}" = --erase-userdata ] || { sed -n '2,10p' "$0"; exit 2; }
die() { echo "install: $*" >&2; exit 1; }
sh_phone() { adb shell "$1" < /dev/null | tr -d '\r'; }
sum() { shasum -a 256 | cut -c1-64; }

[ -s "$IMG" ] && [ -s "$IMG.sha256" ] && [ -s "$BOOT" ] || die "build the system and the ztos boot image first"
SIZE=$(wc -c < "$IMG" | tr -d ' ')
[ $((SIZE % (CHUNK * MIB))) = 0 ] || die "the image is not a multiple of $CHUNK MiB"
N=$((SIZE / (CHUNK * MIB)))
echo "install: checking the image"
[ "$(sum < "$IMG")" = "$(cut -c1-64 "$IMG.sha256")" ] || die "root.img is not what was built"

[ "$(adb get-state 2> /dev/null)" = recovery ] || die "the phone is not in TWRP"
[ "$(sh_phone 'getprop ro.product.device')" = d2s ] || die "this is not a d2s"

# a partition's device, only if the kernel gives it that same name
part() {
	local dev name
	dev=$(sh_phone "readlink -f /dev/block/by-name/$1")
	case $dev in /dev/block/sda[0-9]*) ;; *) die "$1 is $dev?" ;; esac
	name=$(sh_phone "sed -n 's/^PARTNAME=//p' /sys/class/block/${dev##*/}/uevent")
	[ "$(echo "$name" | tr A-Z a-z)" = "$1" ] || die "$dev is named '$name', not $1"
	echo "$dev"
}
DATA=$(part userdata)
BOOTDEV=$(part boot)
[ "$(sh_phone "blockdev --getsize64 $DATA")" -ge $((SIZE + 2 * MIB)) ] || die "USERDATA is too small"
[ "$(sh_phone "blockdev --getsize64 $BOOTDEV")" = 57671680 ] || die "BOOT is not the size expected"

# where TWRP has it mounted, under whatever name it lists the device
mounts() { sh_phone "while read d m r; do case \$d in /dev/*) [ \"\$(readlink -f \$d)\" = $DATA ] && echo \$m ;; esac; done < /proc/mounts; true"; }
for m in $(mounts | sort -r); do sh_phone "sync; umount $m"; done
[ -z "$(mounts)" ] || die "USERDATA is still in use: restart TWRP and run this again"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
ZERO=$(head -c $((CHUNK * MIB)) /dev/zero | sum)
on_phone() { sh_phone "dd if=$DATA bs=$MIB skip=$1 count=$CHUNK 2>/dev/null | sha256sum" | cut -c1-64; }

put() { # one piece: skipped if the phone has it, else written and read back
	local off=$(($1 * CHUNK)) want
	dd if="$IMG" bs=$MIB skip="$off" count=$CHUNK of="$TMP/piece" 2> /dev/null
	want=$(sum < "$TMP/piece")
	if [ "$(on_phone "$off")" = "$want" ]; then echo "  piece $(($1 + 1)) of $N: already there"; return; fi
	if [ "$want" = "$ZERO" ]; then
		sh_phone "dd if=/dev/zero of=$DATA bs=$MIB seek=$off count=$CHUNK conv=notrunc 2>/dev/null"
	else
		adb push "$TMP/piece" /tmp/piece > /dev/null 2>&1 || die "the cable? run this again"
		sh_phone "dd if=/tmp/piece of=$DATA bs=$MIB seek=$off conv=notrunc 2>/dev/null"
	fi
	sh_phone "sync; blockdev --flushbufs $DATA; echo 3 > /proc/sys/vm/drop_caches"
	[ "$(on_phone "$off")" = "$want" ] || die "piece $(($1 + 1)) does not read back"
	echo "  piece $(($1 + 1)) of $N: written and checked"
}

echo "install: erasing Android's data; the system goes to $DATA"
# the first piece holds the label ztOS is found by: it goes last
sh_phone "dd if=/dev/zero of=$DATA bs=$MIB count=1 conv=notrunc 2>/dev/null; sync"
for ((i = 1; i < N; i++)); do put "$i"; done
put 0
sh_phone "rm -f /tmp/piece"

echo "install: the boot image goes to $BOOTDEV"
BSIZE=$(wc -c < "$BOOT" | tr -d ' ')
[ $((BSIZE % 2048)) = 0 ] || die "odd boot image size"
want=$(sum < "$BOOT")
adb push "$BOOT" /tmp/boot-ztos.img > /dev/null 2>&1 || die "cannot send the boot image"
[ "$(sh_phone 'sha256sum /tmp/boot-ztos.img' | cut -c1-64)" = "$want" ] || die "the boot image arrived damaged"
sh_phone "dd if=/tmp/boot-ztos.img of=$BOOTDEV bs=$MIB 2>/dev/null; sync; blockdev --flushbufs $BOOTDEV; echo 3 > /proc/sys/vm/drop_caches"
[ "$(sh_phone "dd if=$BOOTDEV bs=2048 count=$((BSIZE / 2048)) 2>/dev/null | sha256sum" | cut -c1-64)" = "$want" ] || die "BOOT does not read back: do not restart, run this again"
echo "INSTALL OK: in TWRP, Reboot > System"
