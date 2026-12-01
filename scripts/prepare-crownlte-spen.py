#!/usr/bin/env python3
"""Check the original Crown DT before preparing a W9018 module build."""
import argparse
import importlib.util
from pathlib import Path
import shutil

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--stock-dtb', type=Path, required=True)
ap.add_argument('--output', type=Path, required=True)
a = ap.parse_args()
repo = Path(__file__).resolve().parents[1]
s = importlib.util.spec_from_file_location('verify', repo / 'scripts/verify-crownlte.py')
v = importlib.util.module_from_spec(s); s.loader.exec_module(v)
t = v.fdt(a.stock_dtb.read_bytes())
v.require(b'Crown' in t['/'].get('model', b''), 'not Crown')
ph = {v.cells(p['phandle'])[0]: name for name, p in t.items() if 'phandle' in p}
pen = t['/hsi2c@10910000/wacom@56']
v.require(v.cells(pen['reg']) == [0x56], 'S Pen address differs')
def pin(node, key):
    value = v.cells(node[key]); return ph[value[0]], value[1]
for key, expected in (
    ('wacom,irq-gpio', ('/pinctrl@14050000/gpa3', 3)),
    ('wacom,pdct-gpio', ('/pinctrl@14050000/gpa3', 7)),
    ('wacom,fwe-gpio', ('/pinctrl@14220000/gpm41', 0)),
):
    v.require(pin(pen, key) == expected, 'S Pen pin differs: ' + key)
for key, index in (('gpio_scl', 6), ('gpio_sda', 7)):
    v.require(pin(t['/hsi2c@10910000'], key) == ('/pinctrl@10830000/gpp5', index), 'I2C pins differ')
supply = t[ph[v.cells(pen['vddo-supply'])[0]]]
v.require(pin(supply, 'gpio') == ('/pinctrl@14220000/gpm42', 0), 'S Pen supply differs')
v.require('enable-active-high' in supply, 'S Pen supply polarity differs')
for key in ('regulator-min-microvolt', 'regulator-max-microvolt'):
    v.require(v.cells(supply[key]) == [3300000], 'S Pen supply voltage differs')
for key, value in (('wacom,max_coords', [14563, 7085]), ('wacom,max_pressure', [4095]), ('wacom,invert', [1, 0, 1])):
    v.require(v.cells(pen[key]) == value, 'S Pen calibration differs: ' + key)
v.require(not a.output.exists(), 'output already exists')
a.output.mkdir(parents=True)
for name in ('crown-spen.c', 'packet.h', 'Makefile'):
    shutil.copy2(repo / 'devices/samsung-crownlte/modules/spen' / name, a.output / name)
print('Crown S Pen wiring, stock 3.3 V switch and coordinate ranges checked')
