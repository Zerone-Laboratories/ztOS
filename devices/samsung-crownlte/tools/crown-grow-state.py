#!/usr/bin/env python3
"""Grow Crown's mounted ext4 state image; never resize a phone partition."""
import argparse
import json
import os
from pathlib import Path
import stat
import subprocess

IMAGE = Path('/run/ztos-host/unencrypted/ztos/crownlte-state.img')
MOUNT = Path('/run/ztos-state')
GIB = 1024 ** 3


def command(*args):
    return subprocess.check_output(args, text=True).strip()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--size-gib', type=int, required=True)
    ap.add_argument('--apply', action='store_true', help='perform the validated online growth')
    args = ap.parse_args()
    if os.geteuid() != 0:
        raise SystemExit('Administrator access is required')
    if not 8 <= args.size_gib <= 64:
        raise SystemExit('Supported target range: 8 through 64 GiB')
    if b'samsung,crownlte' not in Path('/proc/device-tree/compatible').read_bytes().split(b'\0'):
        raise SystemExit('This tool requires samsung,crownlte')
    if IMAGE.is_symlink() or IMAGE.resolve() != IMAGE or not IMAGE.is_file():
        raise SystemExit('Unexpected state image path')
    image_stat = IMAGE.stat()
    if image_stat.st_nlink != 1 or not stat.S_ISREG(image_stat.st_mode):
        raise SystemExit('State image must be a regular file with one link')
    if (MOUNT / '.ztos-state-version').read_text().strip() != 'crownlte-overlay-v1':
        raise SystemExit('Unexpected writable state format')
    device, filesystem, options = command('findmnt', '-n', str(MOUNT), '-o', 'SOURCE,FSTYPE,OPTIONS').split()
    if not device.startswith('/dev/loop') or filesystem != 'ext4' or 'rw' not in options.split(','):
        raise SystemExit('Writable state is not a mounted read/write ext4 loop image')
    loop = json.loads(command('losetup', '--json', '--output', 'NAME,BACK-FILE,OFFSET,SIZELIMIT,RO', device))['loopdevices']
    if len(loop) != 1:
        raise SystemExit('Ambiguous loop mapping')
    mapping = loop[0]
    if (Path(mapping['back-file']) != IMAGE or mapping['offset'] != 0 or
            mapping['sizelimit'] != 0 or mapping['ro']):
        raise SystemExit('Loop device does not map the complete writable state image')
    host_device, host_fs, host_options = command('findmnt', '-n', '-T', str(IMAGE), '-o', 'SOURCE,FSTYPE,OPTIONS').split()
    if host_device != '/dev/sda25' or host_fs != 'f2fs' or 'rw' not in host_options.split(','):
        raise SystemExit('Unexpected USERDATA backing filesystem')
    if 'PARTNAME=USERDATA' not in Path('/sys/class/block/sda25/uevent').read_text().splitlines():
        raise SystemExit('USERDATA partition identity differs')
    target = args.size_gib * GIB
    current = image_stat.st_size
    if target < current:
        raise SystemExit('Shrinking is unsupported')
    available = os.statvfs(IMAGE.parent)
    available = available.f_bavail * available.f_frsize
    if available < target - current + 8 * GIB:
        raise SystemExit('Growth must leave at least 8 GiB free on USERDATA')
    print(json.dumps({'current_bytes': current, 'target_bytes': target,
                      'host_available_bytes': available, 'loop_device': device,
                      'operation': 'grow state file and mounted ext4; no partition changes'}), flush=True)
    if not args.apply:
        return
    # Allocate the new space before exposing the enlarged device to ext4.
    # On a later failure leave the enlarged image intact; never shrink it back.
    if target > current:
        subprocess.run(['fallocate', '--length', str(target), str(IMAGE)], check=True)
        with IMAGE.open('rb') as stream:
            os.fsync(stream.fileno())
    subprocess.run(['losetup', '--set-capacity', device], check=True)
    if int(command('blockdev', '--getsize64', device)) != target:
        raise SystemExit('Loop capacity did not reach target; image retained for diagnosis')
    subprocess.run(['resize2fs', device], check=True)
    os.sync()
    volume = os.statvfs(MOUNT)
    total = volume.f_blocks * volume.f_frsize
    if total < target * 0.9:
        raise SystemExit('Filesystem growth not confirmed; enlarged image retained')
    record = {'image_bytes': IMAGE.stat().st_size, 'filesystem_bytes': total,
              'available_bytes': volume.f_bavail * volume.f_frsize,
              'boot_id': Path('/proc/sys/kernel/random/boot_id').read_text().strip()}
    Path('/run/crown-state-growth.json').write_text(json.dumps(record, indent=2) + '\n')
    print('STATE_GROWTH_CONFIRMED', json.dumps(record), flush=True)


if __name__ == '__main__':
    main()
