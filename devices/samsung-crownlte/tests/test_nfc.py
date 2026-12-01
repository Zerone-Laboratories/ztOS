import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch
import threading

path = Path(__file__).resolve().parents[1] / 'tools/crown-nfc.py'
spec = importlib.util.spec_from_file_location('nfc', path)
nfc = importlib.util.module_from_spec(spec); spec.loader.exec_module(nfc)


class NdefTests(unittest.TestCase):
    def test_text_uri_and_no_execution(self):
        self.assertEqual(nfc.ndef_records(bytes.fromhex('d101085402656e68656c6c6f')),
                         [{'type': 'Text', 'text': 'hello'}])
        self.assertEqual(nfc.ndef_records(bytes.fromhex('d1010c55046578616d706c652e636f6d'))[0]['text'],
                         'https://example.com')
        payload = b'\0javascript:alert(1)'
        raw = b'\xd1\x01' + bytes((len(payload),)) + b'U' + payload
        # A URI is returned as inert text; there is no launcher or link opener.
        self.assertEqual(nfc.ndef_records(raw)[0]['type'], 'URI')

    def test_every_truncation_and_invalid_framing(self):
        data = bytes.fromhex('d101085402656e68656c6c6f')
        for length in range(1, len(data)):
            with self.subTest(length=length), self.assertRaises(ValueError):
                nfc.ndef_records(data[:length])
        for data in (b'\x51\0\0', b'\xf1\0\0', b'\xd7\0\0', b'\xd0\0\x01X',
                     b'\xd1\x01\x01T\x3f', b'\xd1\x01\x01U\xff'):
            with self.subTest(data=data), self.assertRaises(ValueError):
                nfc.ndef_records(data)

    def test_tlv_bounds_and_skipping(self):
        self.assertEqual(nfc.type2_ndef(b'\0\x01\x02ab\x03\x03xyz\xfe'), b'xyz')
        self.assertEqual(nfc.type2_ndef(b'\x03\xff\0\x03xyz'), b'xyz')
        for data in (b'\x03', b'\x03\xff\0', b'\x03\x03xy', b'\x01\x03xy'):
            with self.subTest(data=data), self.assertRaises(ValueError):
                nfc.type2_ndef(data)


class TransportTests(unittest.TestCase):
    def test_credit_notification_releases_next_read(self):
        n = nfc.NCI(threading.Event(), 1)
        n.fd = 123; n.max_payload = 32; n.interface = 1
        class Poll:
            def poll(self, timeout): return [(123, 1)]
        n.poll = Poll()
        packets = [bytes.fromhex('600603010001'), b'\0\0\x11' + b'A' * 16 + b'\0']
        with patch.object(nfc.os, 'read', side_effect=packets), patch.object(nfc.os, 'write') as write:
            self.assertEqual(n.exchange(b'\x30\0'), b'A' * 16)
        write.assert_called_once_with(123, b'\0\0\x02\x30\0')
        self.assertEqual(n.credits, 0)

    def test_cancel_before_waiting_for_hardware(self):
        cancel = threading.Event(); cancel.set()
        n = nfc.NCI(cancel, 30)
        with self.assertRaises(InterruptedError): n.receive()


if __name__ == '__main__':
    unittest.main()
