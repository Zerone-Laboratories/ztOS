"""Stored call state must never change routing during a later media boot."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location('guard', Path(__file__).parents[1] / 'tools/crown-sanitize-alsa-state.py')
guard = importlib.util.module_from_spec(spec)
spec.loader.exec_module(guard)

VOLUME = "\tcontrol.1 {\n\t\tname 'Speaker Playback Volume'\n\t\tvalue 17\n\t}\n"
CALL = "\tcontrol.2 {\n\t\tiface MIXER\n\t\tname 'Voice Call'\n\t\tvalue Earpiece\n\t\tcomment {\n\t\t\ttype ENUMERATED\n\t\t\titem.0 Off\n\t\t\titem.1 Earpiece\n\t\t}\n\t}\n"


class SavedStateTests(unittest.TestCase):
    def test_removes_call_for_every_route_and_preserves_media_and_other_card(self):
        other = 'state.Other {\n' + CALL + '}\n'
        expected = other + 'state.ZrnAbox {\n' + VOLUME + '}\n'
        for route in ('Off', 'Earpiece', 'Speaker', '0', '1', '2'):
            source = other + 'state.ZrnAbox {\n' + VOLUME + CALL.replace('value Earpiece', 'value ' + route) + '}\n'
            self.assertEqual(guard.sanitize(source), expected)
            self.assertEqual(guard.sanitize(expected), expected)

    def test_missing_crown_card_unchanged(self):
        source = 'state.Other {\n' + CALL + '}\n'
        self.assertEqual(guard.sanitize(source), source)

    def test_ambiguous_call_control_rejected(self):
        with self.assertRaises(ValueError):
            guard.sanitize('state.ZrnAbox {\n' + CALL + CALL.replace('control.2', 'control.3') + '}\n')

    def test_unrecognized_call_layout_rejected(self):
        with self.assertRaises(ValueError):
            guard.sanitize("state.ZrnAbox {\n  name 'Voice Call'\n}\n")


if __name__ == '__main__':
    unittest.main()
