#!/bin/bash
# The Galaxy Note 10+ (Exynos: SM-N975F, d2s) test kernel: the Galaxy S10
# tree of omnipha/linux-samsung-s10-exynos9820 at a fixed commit, with this
# folder's device tree, config and patches.
#
#   devices/samsung-d2s/kernel/build-kernel.sh [-j N]
#
# On a computer that is not Linux it runs itself in a Debian container
# (Docker), the source and objects in the volume ztos-d2s-build. Nothing here
# talks to a phone. Out: build/d2s/{Image, exynos9825-d2s.dtb, config, kernel.release,
# modules/}.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=https://github.com/omnipha/linux-samsung-s10-exynos9820.git
COMMIT=22e96f29e7457062783236bfe80ccbeab5aa1d9d
JOBS=
[ "${1:-}" = -j ] && JOBS=${2:?-j N}

if [ "${IN_CONTAINER:-}" = 1 ]; then
	W=/work; DEST=/out
else
	ROOT=$(cd "$HERE/../../.." && pwd)
	W=$ROOT/build/d2s-work; DEST=$ROOT/build/d2s
fi

if [ "$(uname -s)" != Linux ]; then
	docker info > /dev/null 2>&1 || { echo "kernel: Docker is not running" >&2; exit 1; }
	mkdir -p "$DEST"
	exec docker run --rm -v ztos-d2s-build:/work -v "$HERE:/d2s:ro" -v "$DEST:/out" \
		-e JOBS="$JOBS" -e IN_CONTAINER=1 debian:trixie bash -c '
		set -e
		export DEBIAN_FRONTEND=noninteractive
		apt-get update -qq
		apt-get install -y -qq --no-install-recommends ca-certificates git make gcc libc6-dev clang lld llvm \
			flex bison bc python3 perl libssl-dev libelf-dev kmod cpio zstd xz-utils pahole rsync > /dev/null
		exec bash /d2s/build-kernel.sh ${JOBS:+-j "$JOBS"}'
fi

SRC=$W/src
OUT=$W/out
mkdir -p "$SRC" "$OUT" "$DEST"
JOBS=${JOBS:-$(nproc)}

# git checks what it fetches against the commit's own hash
[ -d "$SRC/.git" ] || git init -q "$SRC"
if [ "$(git -C "$SRC" rev-parse -q --verify HEAD 2> /dev/null || true)" != "$COMMIT" ]; then
	echo "kernel: fetching ${COMMIT:0:12}"
	git -C "$SRC" fetch -q --depth 1 "$REPO" "$COMMIT"
fi
git -C "$SRC" checkout -q -f "$COMMIT"

# the S Pen: its model in the Wacom driver, and the clocks of its two buses
git -C "$SRC" apply "$HERE/pen.patch"
# the graphics chip: used only at the clock the bootloader set
git -C "$SRC" apply "$HERE/gpu.patch"
# Wi-Fi: say which maker the module is from
git -C "$SRC" apply "$HERE/wifi.patch"
# sound: the S10's driver on this phone, powered up only when it is loaded
git -C "$SRC" apply "$HERE/audio.patch"
# cameras: let the S10's drivers run on this phone; its own main camera program
git -C "$SRC" apply "$HERE/camera.patch"

DTS=$SRC/arch/arm64/boot/dts/exynos
cp "$HERE/exynos9825-d2s.dts" "$DTS/"
# a line of its own at the end: no need to edit the tree's list
echo 'dtb-$(CONFIG_ARCH_EXYNOS) += exynos9825-d2s.dtb' >> "$DTS/Makefile"

M=(make -C "$SRC" O="$OUT" ARCH=arm64 LLVM=1 KBUILD_BUILD_USER=ztos KBUILD_BUILD_HOST=ztos)
"${M[@]}" -s beyond2lte_defconfig
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$OUT" "$OUT/.config" "$HERE/d2s.config" > /dev/null
"${M[@]}" -s olddefconfig

bad=0
while IFS= read -r line; do
	case $line in
	CONFIG_*=*) grep -qxF "$line" "$OUT/.config" || { echo "kernel: config lost: $line" >&2; bad=1; } ;;
	"# CONFIG_"*" is not set")
		sym=${line#\# }; sym=${sym%% *}
		if grep -q "^$sym=" "$OUT/.config"; then echo "kernel: should be off: $sym" >&2; bad=1; fi ;;
	esac
done < "$HERE/d2s.config"
[ "$bad" = 0 ] || exit 1

echo "kernel: building with $JOBS jobs"
"${M[@]}" -s -j"$JOBS" Image exynos/exynos9825-d2s.dtb
cp "$OUT/arch/arm64/boot/Image" "$OUT/arch/arm64/boot/dts/exynos/exynos9825-d2s.dtb" "$DEST/"
MODS=(drivers/soc/samsung/exynos9820-g3d.ko drivers/gpu/drm/scheduler/gpu-sched.ko drivers/gpu/drm/panfrost/panfrost.ko
	drivers/pci/controller/dwc/pcie-exynos9820.ko drivers/net/wireless/broadcom/brcm80211/brcmutil/brcmutil.ko
	drivers/net/wireless/broadcom/brcm80211/brcmfmac/brcmfmac.ko drivers/net/wireless/broadcom/brcm80211/brcmfmac/wcc/brcmfmac-wcc.ko
	drivers/firmware/cirrus/cs_dsp.ko sound/soc/codecs/snd-soc-wm-adsp.ko sound/soc/codecs/snd-soc-cs35l41-lib.ko
	sound/soc/codecs/snd-soc-cs35l41.ko sound/soc/codecs/snd-soc-cs35l41-i2c.ko
	sound/soc/samsung/s10-abox-session.ko sound/soc/samsung/snd-soc-s10-abox.ko
	drivers/iio/adc/exynos_adc.ko drivers/thermal/thermal-generic-adc.ko
	drivers/mux/mux-gpio.ko
	drivers/media/common/videobuf2/videobuf2-common.ko drivers/media/common/videobuf2/videobuf2-memops.ko
	drivers/media/common/videobuf2/videobuf2-v4l2.ko drivers/media/common/videobuf2/videobuf2-dma-contig.ko)
for m in s10-isppre-clock s10-cis-clock s10-cam-bus s10-s2mpb02 s10-s2mpb03 ak7374 s5k-cis exynos9820-csis s10-ois-mcu; do
	MODS+=("drivers/media/platform/samsung/exynos9820-camera/$m.ko")
done
"${M[@]}" -s -j"$JOBS" "${MODS[@]}"
mkdir -p "$DEST/modules"
for m in "${MODS[@]}"; do cp "$OUT/$m" "$DEST/modules/"; done
# the battery level: a module of our own, outside the tree
mkdir -p "$W/gauge"
cp "$HERE/gauge/d2s-gauge.c" "$HERE/gauge/Makefile" "$W/gauge/"
"${M[@]}" -s M="$W/gauge" modules
cp "$W/gauge/d2s-gauge.ko" "$DEST/modules/"
# the charger's "still here" signal: likewise
mkdir -p "$W/charge"
cp "$HERE/charge/d2s-charge.c" "$HERE/charge/Makefile" "$W/charge/"
"${M[@]}" -s M="$W/charge" modules
cp "$W/charge/d2s-charge.ko" "$DEST/modules/"
cp "$OUT/.config" "$DEST/config"
cp "$OUT/include/config/kernel.release" "$DEST/kernel.release"
echo "kernel: $(cat "$DEST/kernel.release") in $DEST (next: boot/build-boot.sh)"
