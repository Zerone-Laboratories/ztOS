#!/bin/bash
# Runs only in the private BOOT workflow. Never access a connected phone.
set -euo pipefail
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
B=${CROWN_BOOT_BUILD:?set a new kernel build directory}
INPUT=${CROWN_BOOT_ARCHIVE:?set the private input archive}
KERNEL_COMMIT=8cd9520d35a6c38db6567e97dd93b1f11f185dc6 # torvalds/linux v7.1
[ "$(uname -m)" = aarch64 ] || { echo 'Use a native ARM64 runner'; exit 1; }
[ ! -e "$B" ] || { echo 'Kernel build output must be new'; exit 1; }
mkdir -p "$B"
python3 "$REPO/scripts/ci/crown-boot-inputs.py" unpack --archive "$INPUT" --destination "$B/private"
git init -q "$B/linux-7.1"
git -C "$B/linux-7.1" fetch --depth 1 https://github.com/torvalds/linux.git "$KERNEL_COMMIT"
git -C "$B/linux-7.1" checkout -q --detach FETCH_HEAD
[ "$(git -C "$B/linux-7.1" rev-parse HEAD)" = "$KERNEL_COMMIT" ]
cp /bin/busybox "$B/busybox-arm64"
python3 - "$REPO" "$B/busybox-arm64" <<'PY'
import importlib.util,sys
from pathlib import Path
spec=importlib.util.spec_from_file_location('busybox_check',Path(sys.argv[1])/'third_party/s9plus/scripts/build/fetch_busybox.py')
module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module)
module.check_static_arm64(Path(sys.argv[2]).read_bytes())
PY
export ZTOS_BUILD_DIR="$B" ZTOS_JOBS=4 CROSS_COMPILE=aarch64-linux-gnu-
export ZTOS_BOOT_REFERENCE="$B/private/reference.img"
export ZTOS_CROWN_FIRMWARE="$B/private/firmware"
export BUILD_IMG=
bash "$REPO/scripts/build-boot.sh" crownlte-ci --device crownlte --fallback recovery \
    --crown-stage radios --touch --gpu --power --wlan --crown-persistent --crown-state --waydroid
python3 "$REPO/scripts/verify-crownlte-waydroid.py" "$REPO/out/crownlte-ci.config"
# Generated configuration and exported symbols let the device's private drivers
# be rebuilt against this exact kernel without distributing a whole build tree.
cp "$B/linux-7.1/out/vmlinux.symvers" "$B/linux-7.1/out/Module.symvers"
tar -czf "$REPO/out/crownlte-ci-kbuild.tar.gz" -C "$B/linux-7.1/out" \
    .config Module.symvers include/config include/generated arch/arm64/include/generated
python3 "$REPO/scripts/verify-crownlte.py" \
    --stock-dtb "$B/private/stock.dtb" --reference "$B/private/reference.img" \
    --dtb "$REPO/out/crownlte-ci.dtb" --image "$REPO/out/crownlte-ci.img" \
    --stage radios --persistent --writable-state > "$REPO/out/crownlte-ci.verification.json"
python3 - "$REPO" "$KERNEL_COMMIT" <<'PY'
import json,os,sys
from pathlib import Path
repo=Path(sys.argv[1])
info={'device':'crownlte','model':'SM-N960F','source_commit':os.environ.get('CROWN_SOURCE_REF'),
      'kernel_commit':sys.argv[2],'stage':'radios','persistent':True,'writable_state':True,
      'fallback':'recovery','waydroid_kernel_support':True,'hardware_tested':False,'matched_peripheral_kit_included':False,
      'note':'Experimental BOOT; rebuilt matching peripheral modules and physical acceptance are required.'}
(repo/'out/crownlte-ci.build-info.json').write_text(json.dumps(info,indent=2)+'\n')
PY
echo 'CROWN_CI_BOOT_VERIFIED_NOT_FLASHED'
