#!/bin/bash
# Extend the already verified radios kit with validated live media audio and
# modem startup. This only writes host build outputs, never phone partitions.
set -euo pipefail
B=${1:?native build directory required}
FW=${2:?private Crown audio firmware directory required}
REPO=$(cd "$(dirname "$0")/.." && pwd)
KIT="$B/connectivity-kit"
[ "$(cat "$KIT/usr/local/lib/crownlte/kit-version")" = crownlte-radios-v1 ]
python3 - "$FW" <<'PY'
import hashlib, pathlib, sys
p = pathlib.Path(sys.argv[1])
expected = {
 'calliope_sram.bin': 'b24bf5fa2385dfddc34da0f301151db3ecea44285cd5300b8f4391e883be2bce',
 'calliope_dram.bin': '2c26b1c4d40a6d7dc485aa98342424a504697adcdfdc714e48fc1ed31cf50bdb',
 'calliope_iva.bin': '238fac89ea42c3bf2da78200d0c795f3b9d70c6ef9794e48096839faf5f22428',
}
for name, digest in expected.items():
    if hashlib.sha256((p / name).read_bytes()).hexdigest() != digest:
        raise SystemExit(f'Crown firmware mismatch: {name}')
PY
gpg --homedir "$B/rootfs-inputs/gnupg" --status-fd 1 --verify \
 "$B/audio-packages/lsp-plugins-ladspa-1.2.35-1-aarch64.pkg.tar.xz.sig" \
 "$B/audio-packages/lsp-plugins-ladspa-1.2.35-1-aarch64.pkg.tar.xz" 2>/dev/null | \
 grep -q 'VALIDSIG 68B3537F39A313B3E574D06777193F152BDBE6A6'
mkdir -p "$KIT/usr/local/lib/crownlte/audio" "$KIT/usr/lib/ladspa"
install -m644 "$B/crown-audio-modules/"*.ko "$KIT/usr/local/lib/crownlte/audio/"
install -m644 "$FW/"calliope*.bin "$KIT/usr/lib/firmware/"
install -m644 "$B/audio-userspace/usr/lib/ladspa/lsp-plugins-ladspa.so" "$KIT/usr/lib/ladspa/"
cp -a "$REPO/devices/samsung-crownlte/overlay/etc/." "$KIT/etc/"
mkdir -p "$KIT/usr/local/share/applications" "$KIT/usr/local/bin"
cp -a "$REPO/devices/samsung-crownlte/overlay/usr/local/share/applications/." "$KIT/usr/local/share/applications/"
install -m644 "$REPO/ztmetro/settings/ztsettings.desktop" "$REPO/ztmetro/devtest/zrndevtest.desktop" "$KIT/usr/local/share/applications/"
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-media.py" "$KIT/usr/local/bin/crown-media"
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-sensors.py" "$KIT/usr/local/bin/crown-sensors"
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-nfc.py" "$KIT/usr/local/bin/crown-nfc"
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-sim.py" "$KIT/usr/local/bin/crown-sim"
PYTHONPATH="$REPO/sdk" python3 - "$REPO" "$KIT" <<'PY'
from pathlib import Path
import shutil,sys
from ztos_sdk import cli
repo,kit=map(Path,sys.argv[1:])
project=cli.Project(repo/'apps/sim-toolkit')
binary=cli.build(project,'aarch64')
destination=kit/'usr/local/lib/ztos/apps'/project.id
destination.parent.mkdir(parents=True,exist_ok=True)
shutil.copyfile(binary,destination);destination.chmod(0o755)
icon=kit/'usr/local/share/icons/hicolor/scalable/apps'/f'{project.id}.svg'
icon.parent.mkdir(parents=True,exist_ok=True)
shutil.copyfile(project.root/project.icon,icon);icon.chmod(0o644)
PY
mkdir -p "$KIT/etc/systemd/user/default.target.wants"
ln -sfn /etc/systemd/user/crown-sim-watch.service "$KIT/etc/systemd/user/default.target.wants/crown-sim-watch.service"
# Preserve the installed ARM64 browser; the Crown launcher only changes its
# buffer-layout environment. Never replace this payload with a host executable.
(cd "$B/crown-browser" && sha256sum -c superscan.bin.sha256)
python3 - "$B/crown-browser/superscan.bin" <<'PY'
import pathlib, sys
header = pathlib.Path(sys.argv[1]).read_bytes()[:20]
if header[:4] != b'\x7fELF' or header[18:20] != b'\xb7\x00':
    raise SystemExit('Crown browser payload is not an ARM64 ELF')
PY
mkdir -p "$KIT/usr/local/lib/crownlte/browser"
install -m755 "$B/crown-browser/superscan.bin" "$KIT/usr/local/lib/crownlte/browser/"
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-superscan" "$KIT/usr/local/bin/superscan"
for name in crown-audio crown-modem-prepare crown-modem-boot crown-modem-check crown-sensorhub crown-sensord crown-haptic crown-led crown-torch crown-score crown-peripheral-load crown-nfc-load crown-spen crown-gpu-runtime; do
    install -m755 "$REPO/devices/samsung-crownlte/tools/$name" "$KIT/usr/local/sbin/$name"
done
# Optional normal-mode modules, prepared against the original Crown DT and
# tested natively. The loaders reject any other kernel configuration/release.
for name in nfc spen torch; do
    case "$name" in nfc) module=${CROWN_NFC_MODULE:-} ;; spen) module=${CROWN_SPEN_MODULE:-} ;; torch) module=${CROWN_TORCH_MODULE:-} ;; esac
    if [ -n "$module" ]; then
        install -Dm644 "$module" "$KIT/usr/local/lib/crownlte/peripherals/crown-$name.ko"
        python3 - "$B/linux-7.1/out/.config" "$KIT/usr/local/lib/crownlte/peripherals/crown-$name.ko" <<'PY'
import hashlib,json,subprocess,sys
from pathlib import Path
config,module=map(Path,sys.argv[1:])
canonical='\n'.join(sorted(line for line in config.read_text().splitlines() if line.startswith('CONFIG_')))+'\n'
metadata={'release':subprocess.check_output(['modinfo','-F','vermagic',str(module)],text=True).split()[0],
          'config_sha256':hashlib.sha256(canonical.encode()).hexdigest(),
          'module_sha256':hashlib.sha256(module.read_bytes()).hexdigest()}
module.with_suffix('.build.json').write_text(json.dumps(metadata,indent=2)+'\n')
PY
        ln -sfn "/etc/systemd/system/crown-$name.service" "$KIT/etc/systemd/system/multi-user.target.wants/crown-$name.service"
    fi
done
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-diagnose.py" "$KIT/usr/local/sbin/crown-diagnose"
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-sanitize-alsa-state.py" "$KIT/usr/local/sbin/crown-sanitize-alsa-state"
mkdir -p "$KIT/vendor/ztos/ial"
install -m644 "$REPO/devices/samsung-crownlte/vendor/ztos/manifest.toml" "$KIT/vendor/ztos/manifest.toml"
install -m644 "$REPO/devices/samsung-crownlte/vendor/ztos/ial/crownlte.py" "$KIT/vendor/ztos/ial/crownlte.py"

# Only the Crown-patched hub module is accepted: never ship the STAR default.
PERIPHERALS="$B/crown-peripherals-v2/sensorhub"
grep -q 'crown_patch.inc' "$PERIPHERALS/bbd.c"
mkdir -p "$KIT/usr/local/lib/crownlte/peripherals"
install -m644 "$PERIPHERALS/zrn-bbd.ko" "$KIT/usr/local/lib/crownlte/peripherals/"
install -m644 "$B/crown-peripherals/haptic/crown-haptic.ko" "$KIT/usr/local/lib/crownlte/peripherals/"
install -m644 "$B/crown-lights/crown-led.ko" "$KIT/usr/local/lib/crownlte/peripherals/"
install -m644 "$B/crown-peripherals-userspace/libhardware_legacy.so" "$KIT/usr/local/lib/crownlte/peripherals/"
install -m755 "${CROWN_SENSORD_BINARY:?set the tested 0.2.3 native sensor-daemon path}" "$KIT/usr/local/sbin/ztoscsf-sensord"
# Firmware stays in the private kit. crown-score repeats configuration, clock,
# firmware and arithmetic checks at boot; merely loading a module is insufficient.
SCORE_FW=${CROWN_SCORE_FIRMWARE:?set the private Crown camera1 SCORE firmware directory}
mkdir -p "$KIT/usr/local/lib/crownlte/score" "$KIT/usr/lib/firmware/crownlte/score/camera1"
(cd "$SCORE_FW" && sha256sum -c "$B/crown-score/firmware.sha256")
install -m644 "$B/crown-score/crown-score.ko" "$B/crown-score/firmware.sha256" \
 "$B/crown-score/kernel-config.sha256" "$KIT/usr/local/lib/crownlte/score/"
install -m755 "$B/crown-score/scoremm" "$KIT/usr/local/lib/crownlte/score/"
for name in score_mc_pmw.bin score_mc_dmb.bin score_kc1_pmw.bin score_kc1_dmb.bin; do
 install -m644 "$SCORE_FW/$name" "$KIT/usr/lib/firmware/crownlte/score/camera1/"
done
cat > "$KIT/etc/systemd/system/crown-audio.service" <<'UNIT'
[Unit]
Description=Crown media audio with MAX98512 revision detection
Before=greetd.service
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/crown-audio
RemainAfterExit=yes
TimeoutStartSec=30
[Install]
WantedBy=multi-user.target
UNIT
cat > "$KIT/etc/systemd/system/crown-modem-prepare.service" <<'UNIT'
[Unit]
Description=Crown modem runtime and RAM calibration copy
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/crown-modem-prepare
RemainAfterExit=yes
TimeoutStartSec=60
UNIT
cat > "$KIT/etc/systemd/system/crown-modem-boot.service" <<'UNIT'
[Unit]
Description=Crown CP secure firmware boot
Requires=crown-modem-prepare.service
After=crown-modem-prepare.service
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/crown-modem-boot
RemainAfterExit=yes
TimeoutStartSec=50
UNIT
cat > "$KIT/etc/systemd/system/crown-network.service" <<'UNIT'
[Unit]
Description=Crown modem networking daemon
Requires=crown-modem-boot.service
After=crown-modem-boot.service
[Service]
ExecStart=/usr/local/sbin/ztoscorenetworkingd
ExecStartPost=/usr/local/sbin/crown-network-select
Restart=no
[Install]
WantedBy=multi-user.target
UNIT
install -m755 "$REPO/devices/samsung-crownlte/tools/crown-network-select" "$KIT/usr/local/sbin/crown-network-select"
for name in crown-audio crown-network crown-modem-check crown-sensorhub crown-sensord crown-haptic crown-led crown-score crown-gpu-runtime; do
    ln -sfn "/etc/systemd/system/$name.service" "$KIT/etc/systemd/system/multi-user.target.wants/$name.service"
done
# DrvFS source checkouts may report 0777. Configuration must not inherit that.
find "$KIT/etc" -type d -exec chmod 755 {} +
find "$KIT/etc" -type f -exec chmod 644 {} +
find "$KIT/usr/local/share/applications" -type f -exec chmod 644 {} +
find "$KIT/usr/local/share/applications" -type d -exec chmod 755 {} +
tar --owner=0 --group=0 --numeric-owner -czf "$B/crownlte-connectivity-kit-next.tar.gz" -C "$KIT" .
(cd "$B" && sha256sum crownlte-connectivity-kit-next.tar.gz > crownlte-connectivity-kit-next.sha256)
echo CROWN_EXTENDED_KIT_READY
