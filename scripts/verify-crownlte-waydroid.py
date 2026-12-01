#!/usr/bin/env python3
"""Reject a kernel whose resolved configuration drops a Crown Android requirement."""
from pathlib import Path
import argparse


def verify(config, requirements):
    actual = dict(line.split('=', 1) for line in config.splitlines()
                  if line.startswith('CONFIG_') and '=' in line)
    missing = []
    for line in requirements.splitlines():
        if not line.startswith('CONFIG_'):
            continue
        key, value = line.split('=', 1)
        if actual.get(key) != value:
            missing.append(f'{key}: expected {value}, got {actual.get(key, "disabled")}')
    if missing:
        raise ValueError('\n'.join(missing))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('config', type=Path)
    args = parser.parse_args()
    fragment = Path(__file__).resolve().parents[1] / 'kernel/crownlte-waydroid.config'
    try:
        verify(args.config.read_text(), fragment.read_text())
    except ValueError as error:
        parser.exit(1, str(error) + '\n')
    print('CROWN_WAYDROID_KERNEL_REQUIREMENTS_VERIFIED')
