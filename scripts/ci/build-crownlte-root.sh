#!/bin/bash
# Public Crown userspace CI. No phone, private stock dump, firmware or flashing.
set -euo pipefail
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
B=${CROWN_BUILD_ROOT:?set an empty native build directory}
ASSETS=${CROWN_ARTIFACTS:?set an empty artifact directory}
KEY=68B3537F39A313B3E574D06777193F152BDBE6A6
MIRROR=https://ca.us.mirror.archlinuxarm.org/os
[ "$(uname -m)" = aarch64 ] || { echo 'Use a native ARM64 runner'; exit 1; }
[ "$(id -u)" = 0 ] || { echo 'Run inside the build runner with sudo'; exit 1; }
[ ! -e "$B" ] && [ ! -e "$ASSETS" ] || { echo 'Build and artifact outputs must be new'; exit 1; }
install -d -m 0755 "$B/rootfs-inputs" "$ASSETS"
install -d -m 0700 "$B/rootfs-inputs/gnupg"
available=$(df -PB1 "$B" | awk 'NR==2 {print $4}')
[ "$available" -ge 15032385536 ] || { echo 'Need at least 14 GiB free for this build'; exit 1; }

fetch() {
    curl --fail --location --proto '=https' --proto-redir '=https' \
      --retry 3 --connect-timeout 30 --max-time 1800 --output "$2" "$1"
}
fetch "$MIRROR/ArchLinuxARM-aarch64-latest.tar.gz" "$B/rootfs-inputs/alarm.tar.gz"
fetch "$MIRROR/ArchLinuxARM-aarch64-latest.tar.gz.sig" "$B/rootfs-inputs/alarm.tar.gz.sig"
fetch "https://keyserver.ubuntu.com/pks/lookup?op=get&search=0x$KEY" "$B/rootfs-inputs/build-key.asc"
gpg --homedir "$B/rootfs-inputs/gnupg" --batch --import "$B/rootfs-inputs/build-key.asc"
# build-crownlte-root.py verifies this exact signer before extraction. It also
# checks every package signature through pacman inside the isolated root.
# This is the same public initial login as the upstream CI images. Never
# use a developer's saved login, SSH keys or device backups in a public job.
python3 - "$B" <<'PY'
import json,os,sys
from pathlib import Path
path=Path(sys.argv[1])/'crownlte-login.json'
with os.fdopen(os.open(path,os.O_WRONLY|os.O_CREAT|os.O_EXCL,0o600),'w') as stream:
    json.dump({'user':'zerone','password':'toor'},stream)
PY
python3 "$REPO/scripts/build-crownlte-root.py" --build-root "$B" --size-gb 10 --jobs 4 --fresh
bash "$REPO/scripts/prepare-crownlte-image.sh" "$B"
mv "$B/crownlte-root.img.gz" "$ASSETS/crownlte-root.img.gz"
python3 - "$REPO" "$B" "$ASSETS" <<'PY'
import hashlib,json,os,sys
from pathlib import Path
repo,work,assets=map(Path,sys.argv[1:])
def sha(path):
    with path.open('rb') as stream:return hashlib.file_digest(stream,'sha256').hexdigest()
info={'device':'samsung-crownlte','model':'SM-N960F','version':(repo/'VERSION').read_text().strip(),
      'source_commit':os.environ.get('GITHUB_SHA'),'repository':os.environ.get('GITHUB_REPOSITORY'),
      'workflow_run':os.environ.get('GITHUB_RUN_ID'),'architecture':'aarch64',
      'artifact_kind':'experimental-userspace-rootfs','root_image_bytes':10737418240,
      'root_image_sha256':(work/'crownlte-root.sha256').read_text().split()[0],
      'arch_input_sha256':sha(work/'rootfs-inputs/alarm.tar.gz'),
      'arch_signer':'68B3537F39A313B3E574D06777193F152BDBE6A6',
      'boot_image_included':False,'private_hardware_kit_included':False,'hardware_tested':False}
(assets/'BUILD-INFO.json').write_text(json.dumps(info,indent=2)+'\n')
(assets/'README.txt').write_text('''ztOS Samsung Galaxy Note9 SM-N960F (crownlte) - experimental userspace image

This is the 10 GiB base system, not an installer or a BOOT partition image.
It requires the separately matched Crown BOOT and private hardware kit.
It does not include stock firmware, calibration, EFS or saved user data.
Keep the existing writable state separate; this artifact contains no state image.
Initial public CI login: zerone / toor. Change it after installation.
Successful compilation and filesystem checks do not establish hardware stability.
Nothing in this workflow installs or flashes the image on a phone.
''')
with (assets/'SHA256SUMS').open('w') as stream:
    for path in sorted(assets.iterdir()):
        if path.name!='SHA256SUMS':stream.write(sha(path)+'  '+path.name+'\n')
PY
echo 'CROWN_CI_ROOTFS_VERIFIED'
