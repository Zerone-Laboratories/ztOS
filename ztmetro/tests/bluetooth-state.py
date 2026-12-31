"""The earbuds' protocol in ztos-bt-state, on packets of real earbuds."""
from pathlib import Path
import runpy
import unittest

ROOT = Path(__file__).resolve().parents[2]
bt = runpy.run_path(str(ROOT / 'os/overlay/usr/local/bin/ztos-bt-state'))
MODEL = bt['SC_MODELS']['0cf12d31-fac3-4553-bd80-d6832e7b3947']

# a Liberty 4 NC, firmware 07.59 (the serial number's end zeroed)
STATE = bytes.fromhex(
    '00010505010130372e353930372e353933393437303030303030303030303030302e312e3600007878787878'
    '7878787878ffffffffffffffffffffff00000000000000000000000000000000000000000000000000000000'
    '00000000000000000000000000000000000000001211661166113211331144114400ff00ff33025000000000'
    '0000000000ffff04310000000100000100005a00000101020101ff')


class Bluetooth(unittest.TestCase):
    def test_packet(self):
        self.assertEqual(bt['sc_packet'](b'\x01\x03').hex(), '08ee00000001030a0004')

    def test_split(self):
        a = bt['sc_packet'](b'\x01\x03', b'\x05\x05\x04', bt['SC_IN'])
        b = bt['sc_packet'](b'\x01\x04', b'\x01\x01', bt['SC_IN'])
        self.assertEqual(a.hex(), '09ff00000101030d0005050428')     # as they sent it
        packets, rest = bt['sc_split'](b'\x00junk' + a + b[:6])
        self.assertEqual(packets, [(b'\x01\x03', b'\x05\x05\x04')])
        self.assertEqual(bt['sc_split'](rest + b[6:])[0], [(b'\x01\x04', b'\x01\x01')])
        bad = a[:-1] + b'\x00'
        self.assertEqual(bt['sc_split'](bad + b)[0], [(b'\x01\x04', b'\x01\x01')])

    def test_state(self):
        got = bt['sc_read'](MODEL, b'\x01\x01', STATE)
        self.assertEqual((got['left'], got['right'], got['case'], got['charging']), (100, 100, 80, 'lr'))
        self.assertEqual(bt['sc_mode_name'](got['modes']), 'normal')
        self.assertEqual(got['taps'], 'none')
        volume = bytearray(STATE)
        volume[122], volume[124] = 0x11, 0x00
        self.assertEqual(bt['sc_read'](MODEL, b'\x01\x01', bytes(volume))['taps'], 'volume')
        volume[122] = 0x66
        self.assertEqual(bt['sc_read'](MODEL, b'\x01\x01', bytes(volume))['taps'], 'other')

    def test_short_state(self):
        self.assertEqual(bt['sc_read'](MODEL, b'\x01\x01', STATE[:50]), {})

    def test_battery(self):
        self.assertEqual(bt['sc_read'](MODEL, b'\x01\x03', b'\x03\x04\x02'),
                         {'left': 60, 'right': 80, 'case': 40})
        self.assertEqual(bt['sc_read'](MODEL, b'\x01\x04', b'\x00\x01'), {'charging': 'r'})

    def test_low(self):
        low, told = bt['low_news'], set()
        self.assertIsNone(low(told, {'left': 40, 'right': None}))
        self.assertEqual(low(told, {'left': 20, 'right': 40}), 'Left earbud 20%')
        self.assertIsNone(low(told, {'left': 20, 'right': 40}))         # once
        self.assertIsNone(low(told, {'left': 0, 'right': 40}))          # per charge
        self.assertEqual(low(told, {'left': 0, 'right': 20}), 'Right earbud 20%')
        self.assertIsNone(low(told, {'left': 60, 'right': 60}, 'lr'))   # charged again
        self.assertEqual(low(told, {'left': 20, 'right': 20}), 'Both earbuds 20%')
        self.assertIsNone(low(set(), {'left': 0, 'right': 100}, 'l'))   # charging: no news
        self.assertEqual(low(set(), {'battery': 15}), 'Battery 15%')


if __name__ == '__main__':
    unittest.main()
