#!/usr/bin/python3
"""Keep the transient Crown call route out of ALSA's saved mixer state.

This changes only the saved file, never the running mixer or modem. Used
before alsactl restore and after alsactl store; media controls are retained.
"""
import os
from pathlib import Path
import re
import stat
import tempfile


def sanitize(text):
    cards = list(re.finditer(r'^state\.ZrnAbox \{\n.*?^\}\n?', text, re.M | re.S))
    if not cards:
        if 'state.ZrnAbox' in text:
            raise ValueError('unrecognized Crown card state layout')
        return text
    if len(cards) != 1:
        raise ValueError('duplicate Crown card state')
    card = cards[0]
    controls = list(re.finditer(r'^\tcontrol\.\d+ \{\n.*?^\t\}\n', card[0], re.M | re.S))
    targets = [c for c in controls if re.search(r"^\t\tname 'Voice Call'$", c[0], re.M)]
    if len(targets) > 1:
        raise ValueError('duplicate Crown call control')
    if not targets:
        if "name 'Voice Call'" in card[0]:
            raise ValueError('unrecognized Crown call control layout')
        return text
    target = targets[0]
    start, end = card.start() + target.start(), card.start() + target.end()
    return text[:start] + text[end:]


def sanitize_file(path):
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
    except FileNotFoundError:
        return False
    with os.fdopen(fd, 'rb') as source:
        info = os.fstat(source.fileno())
        if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
            raise ValueError('expected an unshared regular ALSA state file')
        if info.st_size > 1024 * 1024:
            raise ValueError('ALSA state file exceeds size limit')
        original = source.read()
    updated = sanitize(original.decode('utf-8')).encode('utf-8')
    if updated == original:
        return False
    fd, temporary = tempfile.mkstemp(prefix='.crown-state-', dir=path.parent)
    try:
        with os.fdopen(fd, 'wb') as output:
            os.fchmod(output.fileno(), stat.S_IMODE(info.st_mode))
            os.fchown(output.fileno(), info.st_uid, info.st_gid)
            output.write(updated)
            output.flush()
            os.fsync(output.fileno())
        current = path.stat(follow_symlinks=False)
        fields = ('st_dev', 'st_ino', 'st_size', 'st_mtime_ns', 'st_ctime_ns')
        if any(getattr(current, field) != getattr(info, field) for field in fields):
            raise ValueError('ALSA state changed concurrently')
        os.replace(temporary, path)
        directory = os.open(path.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(directory)
        finally:
            os.close(directory)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)
    return True


if __name__ == '__main__':
    if b'samsung,crownlte' not in Path('/proc/device-tree/compatible').read_bytes().split(b'\0'):
        raise SystemExit('Crown ALSA state guard requires samsung,crownlte')
    changed = sanitize_file(Path('/var/lib/alsa/asound.state'))
    print('Crown saved call route removed' if changed else 'Crown saved state has no call route')
