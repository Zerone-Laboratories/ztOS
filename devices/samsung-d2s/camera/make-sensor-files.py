#!/usr/bin/env python3
"""The cameras' register programs, from Samsung's published kernel source.

  make-sensor-files.py SOURCE-FOLDER OUTPUT-FOLDER

SOURCE-FOLDER holds fimc-is-cis-{2l4-setB,3p9-setA,3j1-setA}.h of Samsung's
Note 10 kernel (drivers/media/platform/exynos/fimc-is2/sensor/module_framework/
cis). Out: s5k*.s5k for /lib/firmware/samsung/s10, in the format of the kernel's
s5k-fw.h, and their hashes for s5k-fw-manifest.h.
"""
import hashlib
import re
import struct
import sys
from pathlib import Path

DELAY, BURST = 0xffff, 0xfffe
B = 'sensor_2l4_setfile_B_'
MODELS = {
    # name: (model, revision, source, global, modes, master)
    's5k2l4': (0x20c4, 0xa102, '2l4-setB', [B + 'Reset_TnP', B + 'Global'],
               # full size: the lower link clock, and no interleaved WDR readout
               [[B + '4032x3024_30fps', B + 'mipi_FULL_923_mhz',
                 (0xfcfc, 0x4000, 2), (0x021e, 0, 2)],
                [B + '2016x1512_30fps'],
                # the fast ones; 4K needs its own, higher link clock (1088.75 MHz)
                [B + '2016x1134_240fps_mode2', B + 'mipi_FULL_923_mhz'],
                [B + '4032x2268_60fps', B + 'mipi_4K2K_1088_mhz',
                 (0xfcfc, 0x4000, 2), (0x021e, 0, 2)]], None),
    's5k3p9': (0x3109, 0xa101, '3p9-setA', ['sensor_3p9_setfile_A_Global'],
               [['sensor_3p9_setfile_A_4608x3456_30fps'],
                ['sensor_3p9_setfile_A_2304x1728_60fps'],
                ['sensor_3p9_setfile_A_1152x864_112fps']],
               ['sensor_3p9_setfile_A_dualsync_Master']),
    's5k3j1': (0x30a1, 0xa101, '3j1-setA', ['sensor_3j1_setfile_A_Global'],
               [['sensor_3j1_setfile_A_3648x2736_30fps_nonPD'],
                ['sensor_3j1_setfile_A_1824x1368_30fps_nonPD'],
                # 1988 wide, but the receiver wants a multiple of 8
                ['sensor_3j1_setfile_A_1988x1120_240fps', (0x034c, 1984, 2)]],
               [(0x0a70, 1, 2), (0x0a72, 0x0100, 2)]),
}


def table(text, name, bursts):
    m = re.search(r'const u32 ' + name + r'\[\] = \{(.*?)\n\};', text, re.S)
    if not m:
        sys.exit(f'{name}: not found')
    body = re.sub(r'/\*.*?\*/|//[^\n]*', '', m[1], flags=re.S)
    words = [w.strip() for w in body.split(',') if w.strip()]
    if len(words) % 3:
        sys.exit(f'{name}: not in threes')
    ops, burst = [], None
    for reg, val, width in zip(*[iter(words)] * 3):
        val, width = int(val, 0), int(width, 0)
        if reg == 'I2C_MODE_BURST_DATA':
            if burst is None or width != 2:
                sys.exit(f'{name}: burst data without an address')
            burst += struct.pack('>H', val)
            continue
        burst = None
        if reg == 'I2C_MODE_DELAY':
            ops.append((DELAY, val, 0))
        elif reg == 'I2C_MODE_BURST_ADDR':
            burst = bytearray(struct.pack('>H', val))
            ops.append((BURST, len(bursts), 0))
            bursts.append(burst)
        else:
            reg = int(reg, 0)
            if width not in (1, 2) or reg >= BURST or val >> (8 * width):
                sys.exit(f'{name}: bad line {reg:#x} {val:#x} {width}')
            ops.append((reg, val, width))
    return ops


def build(text, model, revision, parts):
    bursts, tables = [], []
    for ident, names in parts:
        ops = []
        for n in names:
            ops += [n] if isinstance(n, tuple) else table(text, n, bursts)
        tables.append((ident, ops))
    pos = 24 + 12 * len(tables) + 8 * len(bursts)
    head, data = b'', b''
    for ident, ops in tables:
        head += struct.pack('<HHII', ident, 0, pos + len(data), len(ops))
        data += b''.join(struct.pack('<HHB', *o) for o in ops)
    for b in bursts:
        head += struct.pack('<II', pos + len(data), len(b))
        data += bytes(b)
    return struct.pack('<8s6HI', b'S10S5K1\0', 1, model, revision, len(tables),
                       len(bursts), 0, pos + len(data)) + head + data, tables


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = Path(sys.argv[1]), Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    for name, (model, rev, f, glob, modes, master) in MODELS.items():
        text = (src / f'fimc-is-cis-{f}.h').read_text()
        parts = [(0, glob)] + [(0x100 + i, m) for i, m in enumerate(modes)]
        if master:
            parts.append((1, master))
        blob, tables = build(text, model, rev, parts)
        (out / f'{name}.s5k').write_bytes(blob)
        print(f'#define {name.upper()}_FW_SHA256 "{hashlib.sha256(blob).hexdigest()}"')
        for ident, ops in tables:
            if ident >= 0x100:      # timing, to check against the driver's mode list
                last = {r: v for r, v, w in ops if w == 2}
                print(f'  {name} mode {ident - 0x100}: ' + ' '.join(
                    f'{r:04x}={last[r]:#x}' for r in (0x0340, 0x0342, 0x034c, 0x034e) if r in last), file=sys.stderr)


main()
