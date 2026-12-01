#!/usr/bin/env python3
"""Verify SM-N960F stock NFC wiring before preparing the normal-NCI module."""
import argparse
import importlib.util
from pathlib import Path
import shutil

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--stock-dtb', type=Path, required=True)
ap.add_argument('--output', type=Path, required=True)
a = ap.parse_args()
repo = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('verify', repo / 'scripts/verify-crownlte.py')
v = importlib.util.module_from_spec(spec); spec.loader.exec_module(v)
t = v.fdt(a.stock_dtb.read_bytes())
v.require(b'Crown' in t['/'].get('model', b''), 'not Crown')
ph = {v.cells(p['phandle'])[0]: name for name, p in t.items() if 'phandle' in p}
bus = t['/hsi2c@108E0000']
nfc = t['/hsi2c@108E0000/sec-nfc@27']
v.require(v.cells(nfc['reg']) == [0x27], 'NFC address differs')
def pin(node, prop):
    value = v.cells(node[prop])
    return ph[value[0]], value[1]
for prop, expected in (
    ('sec-nfc,ven-gpio', ('/hsi2c@10930000/pcal6524@22', 11)),
    ('sec-nfc,firm-gpio', ('/hsi2c@10930000/pcal6524@22', 9)),
    ('sec-nfc,irq-gpio', ('/pinctrl@14050000/gpa1', 2)),
    ('sec-nfc,clk_req-gpio', ('/pinctrl@14050000/gpa2', 6)),
):
    v.require(pin(nfc, prop) == expected, 'NFC wiring differs: ' + prop)
for prop, index in (('gpio_scl', 0), ('gpio_sda', 1)):
    v.require(pin(bus, prop) == ('/pinctrl@10830000/gpp5', index), 'NFC I2C pins differ')
v.require(v.cells(nfc['clocks'])[1] == 920, 'NFC is not stock OSC_NFC/CLKOUT1')
ldo = t['/speedy@141C0000/s2mps18mfd@00/regulators/LDO38']
v.require(ldo['regulator-name'] == b'VDD_NFC_1P8\0', 'NFC regulator differs')
for prop in ('regulator-min-microvolt', 'regulator-max-microvolt'):
    v.require(v.cells(ldo[prop]) == [1800000], 'NFC voltage differs')
v.require(not a.output.exists(), 'output already exists')
a.output.mkdir(parents=True)
for name in ('crown-nfc.c', 'Makefile'):
    shutil.copy2(repo / 'devices/samsung-crownlte/modules/nfc' / name, a.output / name)
print('Crown NFC wiring, LDO38 1.8 V and stock CLKOUT1 checked; normal NCI only')
