#!/bin/bash
# The ztOS system for the Galaxy Note 10+ (d2s), on a computer that is not
# Linux: the installer's own build, in a Debian container (Docker).
#
#   devices/samsung-d2s/build-system.sh
#
# The working tree is the Docker volume ztos-d2s-system. Nothing here talks to
# a phone. Out: build/d2s/system/root.img (ext4, ZR_ARCH) and root.img.sha256.
# The account: ZTOS_USER and ZTOS_PASSWORD, else ztos and ztos.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=$ROOT/build/d2s/system
MIN_FREE_GB=4

docker info > /dev/null 2>&1 || { echo "system: Docker is not running" >&2; exit 1; }
[ -s "$ROOT/build/d2s/modules/panfrost.ko" ] || { echo "system: run kernel/build-kernel.sh first" >&2; exit 1; }
mkdir -p "$OUT"
export ZTOS_USER=${ZTOS_USER:-ztos} ZTOS_PASSWORD=${ZTOS_PASSWORD:-ztos}

# The build unpacks a root and mounts into it, in a namespace of its own:
# CAP_SYS_ADMIN and no seccomp filter, but not --privileged (no devices).
docker run --rm --name ztos-d2s-system --cap-add SYS_ADMIN \
	--security-opt seccomp=unconfined --security-opt apparmor=unconfined \
	-v "$ROOT:/repo:ro" -v ztos-d2s-system:/work -v "$OUT:/out" \
	-e ZTOS_USER -e ZTOS_PASSWORD debian:trixie bash -c '
	set -euo pipefail
	export DEBIAN_FRONTEND=noninteractive
	apt-get update -qq
	apt-get install -y -qq --no-install-recommends ca-certificates curl git rsync util-linux uidmap \
		libarchive-tools dosfstools mtools e2fsprogs fdisk xz-utils zstd python3 python3-pip qt6-base-dev-tools gcc libc6-dev > /dev/null
	mkdir -p /work/src
	rsync -a --delete --exclude /build --exclude /.git /repo/ /work/src/
	cp -r /repo/build/d2s/modules /work/src/devices/samsung-d2s/gpu/modules
	cp /repo/build/d2s/kernel.release /work/src/devices/samsung-d2s/gpu/modules/
	gcc -O3 -mcpu=cortex-a75 -fopenmp -shared -fPIC /repo/devices/samsung-d2s/camera/d2scam.c \
		-o /work/src/devices/samsung-d2s/gpu/modules/libd2scam.so
	# made by camera/make-sensor-files.py; without them there are no cameras
	[ ! -d /repo/build/d2s/sensors ] || cp -r /repo/build/d2s/sensors /work/src/devices/samsung-d2s/gpu/modules/
	mkdir -p /work/src/build
	cd /work/src
	exec python3 - <<PY
import os, sys
sys.path.insert(0, "installer")
from ztos_installer import build as b
s = b.Settings(target="d2s", user=os.environ["ZTOS_USER"], password=os.environ["ZTOS_PASSWORD"], size_gb=8)
s.dir.mkdir(parents=True, exist_ok=True)
# the image goes straight to the computer: the volume has no room for both
b.STAGE = "export ROOTIMG=/out/root.img\n" + b.STAGE
try:
    b.check_host(s.machine)
    b.fetch_tarball(s.machine)
    b.run_stage(s, s.dir / "build.log")
except b.Fail as e:
    sys.exit(f"system: {e}")
PY
' &
run=$!
trap 'docker stop -t 5 ztos-d2s-system > /dev/null 2>&1 || true' INT TERM

# never fill this computer's disk
while kill -0 "$run" 2> /dev/null; do
	free=$(df -k "$OUT" | awk 'NR==2 {print int($4 / 1048576)}')
	if [ "$free" -lt "$MIN_FREE_GB" ]; then
		echo "system: only $free GB free on this computer: stopping" >&2
		docker stop -t 5 ztos-d2s-system > /dev/null 2>&1 || true
		wait "$run" || true
		exit 1
	fi
	sleep 5
done
wait "$run"
(cd "$OUT" && shasum -a 256 root.img > root.img.sha256 && cat root.img.sha256)
