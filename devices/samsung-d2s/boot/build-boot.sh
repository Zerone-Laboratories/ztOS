#!/bin/bash
# The Galaxy Note 10+ (Exynos: SM-N975F, d2s) test BOOT image: uniLoader,
# with the kernel and device tree of kernel/build-kernel.sh and rescue-init in
# it. It makes a file; nothing here talks to a phone.
#
#   devices/samsung-d2s/boot/build-boot.sh          the test system (rescue-init)
#   devices/samsung-d2s/boot/build-boot.sh ztos     ztOS, from USERDATA (init)
#
# In: build/d2s/{Image, exynos9825-d2s.dtb}. Out: build/d2s/boot-stage3.img or boot-ztos.img
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
UNILOADER=https://github.com/ivoszbg/uniLoader.git
COMMIT=ebfce2a040b120ff16d232f30978816c8c9c1317
case "${1:-test}" in
test) INIT=rescue-init NAME=boot-stage3.img ;;
ztos) INIT=init NAME=boot-ztos.img ;;
*) echo "boot: build-boot.sh [ztos]" >&2; exit 2 ;;
esac
export NAME

if [ "${IN_CONTAINER:-}" != 1 ]; then
	OUT=$(cd "$HERE/../../.." && pwd)/build/d2s
	[ -s "$OUT/Image" ] && [ -s "$OUT/exynos9825-d2s.dtb" ] || { echo "boot: run kernel/build-kernel.sh first" >&2; exit 1; }
	docker info > /dev/null 2>&1 || { echo "boot: Docker is not running" >&2; exit 1; }
	exec docker run --rm -v "$HERE:/d2s:ro" -v "$OUT:/out" -e IN_CONTAINER=1 debian:trixie bash -c '
		set -e
		export DEBIAN_FRONTEND=noninteractive
		apt-get update -qq
		apt-get install -y -qq --no-install-recommends ca-certificates git make gcc libc6-dev flex bison \
			python3 cpio gzip device-tree-compiler busybox-static > /dev/null
		exec bash /d2s/build-boot.sh "$1"' - "${1:-test}"
fi

W=$(mktemp -d)
cd "$W"

# Where things go. All three have to miss every region the device tree
# reserves; the check below reads them from the tree itself. (uniLoader's S10
# setting, 0x90000000, would put this kernel across Samsung's 0x91200000.)
RAMDISK=0x84000000
LOADER=0x89000000
KERNEL=0xa0000000

# --- the initramfs ------------------------------------------------------------
mkdir -p root/bin
cp /usr/bin/busybox root/bin/busybox
ln -s busybox root/bin/sh
install -m 755 "/d2s/$INIT" root/init
(cd root && find . | LC_ALL=C sort | cpio -o -H newc --quiet -R 0:0) | gzip -9n > ramdisk
RSIZE=$(stat -c %s ramdisk)

# --- the device tree, told where the initramfs is -------------------------------
cp /out/exynos9825-d2s.dtb dtb
fdtput -t x dtb /chosen linux,initrd-start 0 "$RAMDISK"
fdtput -t x dtb /chosen linux,initrd-end 0 "$(printf '%#x' $((RAMDISK + RSIZE)))"
fdtput -t s dtb /chosen bootargs "console=tty0 loglevel=7 panic=10 clk_ignore_unused pd_ignore_unused regulator_ignore_unused"

# --- uniLoader ------------------------------------------------------------------
git init -q uni
git -C uni fetch -q --depth 1 "$UNILOADER" "$COMMIT"
git -C uni checkout -q FETCH_HEAD
python3 -I - "$KERNEL" <<'E'
import re, sys
from pathlib import Path

b = Path("uni/board/samsung/board-beyond1lte.c")
s = b.read_text()
# The way back, before anything can hang: the next start is the recovery
# (INFORM2/3), and the cluster 0 watchdog resets the phone after 30 s. The
# values are the S10 ports' (ztOS-beyond1lte, omonullos-beyondx).
anchor = "\t/* Allow framebuffer to be written to */\n"
assert s.count(anchor) == 1 and s.count('"samsung-beyond1lte"') == 1
s = s.replace(anchor, """\t*(volatile unsigned int *)0x15860808 = 0x12345678;
\t*(volatile unsigned int *)0x1586080c = 0x12345674;
\t*(volatile unsigned int *)0x15861244 |= 1u << 2;
\t*(volatile unsigned int *)0x10050000 = 0;
\t*(volatile unsigned int *)0x10050004 = 23805;
\t*(volatile unsigned int *)0x10050008 = 23805;
\t*(volatile unsigned int *)0x10050000 = 0xff39;

""" + anchor).replace('"samsung-beyond1lte"', '"samsung-d2s"')
b.write_text(s)
c = Path("uni/configs/beyond1lte_defconfig")
t, n = re.subn(r"(?m)^CONFIG_PAYLOAD_ENTRY=.*$", f"CONFIG_PAYLOAD_ENTRY={sys.argv[1]}", c.read_text())
assert n == 1
c.write_text(t)
E
grep -qx "CONFIG_RAMDISK_ENTRY=$RAMDISK" uni/configs/beyond1lte_defconfig
grep -qx "CONFIG_TEXT_BASE=$LOADER" uni/configs/beyond1lte_defconfig
mkdir -p uni/blob
cp /out/Image uni/blob/Image
cp dtb uni/blob/dtb
cp ramdisk uni/blob/ramdisk
{ make -C uni ARCH=aarch64 CROSS_COMPILE= beyond1lte_defconfig && make -C uni ARCH=aarch64 CROSS_COMPILE= -j"$(nproc)"; } > uni.log 2>&1 ||
	{ tail -n 30 uni.log >&2; exit 1; }
grep -qx "CONFIG_PAYLOAD_ENTRY=$KERNEL" uni/.config

# --- checks, then the Android header ----------------------------------------------
dtc -q -I dtb -O dts -o tree.dts dtb
python3 -I - "$RAMDISK" "$LOADER" "$KERNEL" <<'E'
import hashlib, os, re, struct, sys
from pathlib import Path

rd, ld, kn = (int(a, 16) for a in sys.argv[1:4])
image, uni = Path("/out/Image").read_bytes(), Path("uni/uniLoader").read_bytes()
ramdisk, dtb = Path("ramdisk").read_bytes(), Path("dtb").read_bytes()
for name, blob in (("kernel", image), ("device tree", dtb), ("initramfs", ramdisk)):
    if uni.count(blob) != 1:
        sys.exit(f"boot: the {name} is not in uniLoader once, whole")
if image[56:60] != b"ARMd":
    sys.exit("boot: Image is not an arm64 kernel")
runtime = struct.unpack_from("<Q", image, 16)[0]	# with its bss

def regs(block):
    c = [int(x, 16) for x in re.findall(r"0x[0-9a-f]+", block)]
    return [((c[i] << 32) | c[i + 1], c[i + 2]) for i in range(0, len(c), 3)]

tree = Path("tree.dts").read_text()
ram = regs(re.search(r"\n\tmemory@80000000 \{.*?reg = <(.*?)>;", tree, re.S)[1])
body = re.search(r"\n\treserved-memory \{\n(.*?)\n\t\};", tree, re.S)[1]
reserved = [r for m in re.findall(r"reg = <(.*?)>;", body) for r in regs(m)]
if len(reserved) < 20:
    sys.exit("boot: could not read the reserved memory")
# 0x80080000: where Samsung's bootloader puts a kernel on this chip
used = [("bootloader's copy", 0x80080000, len(uni)), ("initramfs", rd, len(ramdisk)),
        ("uniLoader", ld, len(uni) + 0x100000), ("kernel", kn, runtime)]
for i, (n, a, s) in enumerate(used):
    if not any(m <= a and a + s <= m + l for m, l in ram):
        sys.exit(f"boot: {n} is outside the memory")
    for m, l in reserved + [(x, y) for _, x, y in used[:i]]:
        if a < m + l and m < a + s:
            sys.exit(f"boot: {n} {a:#x}+{s:#x} runs into {m:#x}+{l:#x}")
    print(f"boot: {n:18} {a:#x}-{a + s:#x}")

# Header version 1; the addresses are LineageOS's for this phone
page, base = 2048, 0x10000000
sha = hashlib.sha1()
for part in (uni, b"", b"", b""):
    sha.update(part + struct.pack("<I", len(part)))
FMT = "<8sIIIIIIIIII16s512s32s1024sIQI"
head = struct.pack(FMT, b"ANDROID!", len(uni), base + 0x8000, 0, base + 0x1000000, 0, base + 0xf00000,
                   base + 0x100, page, 1, 0, b"", b"", sha.digest(), b"", 0, 0, struct.calcsize(FMT))
pad = lambda b: b + b"\0" * (-len(b) % page)
out = pad(head) + pad(uni)
Path("/out", os.environ["NAME"]).write_bytes(out)
print(f"boot: {os.environ['NAME']}, {len(out)} bytes, sha256 {hashlib.sha256(out).hexdigest()}")
E
