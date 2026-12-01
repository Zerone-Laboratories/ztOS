import importlib.util
from pathlib import Path
import unittest

p = Path(__file__).resolve().parents[1] / 'tools/crown-sim.py'
s = importlib.util.spec_from_file_location('sim_ui', p)
m = importlib.util.module_from_spec(s); s.loader.exec_module(m)


class PromptTests(unittest.TestCase):
    def test_locked_sim_boot_repeated_report_and_unlocked_state(self):
        pin = {'sim': 'pin', 'pin_interface': '1'}
        previous, show = m.prompt_step(pin, 1, None, True)
        self.assertTrue(show)
        self.assertFalse(m.prompt_step(pin, 1, previous, True)[1])
        self.assertTrue(m.prompt_step(pin, 2, previous, True)[1])
        self.assertFalse(m.prompt_step({'sim':'ready','pin_interface':'1'}, 3, previous, True)[1])
        self.assertFalse(m.prompt_step({'sim':'absent','pin_interface':'1'}, 3, previous, True)[1])

    def test_wait_for_graphical_session_and_puk(self):
        pin = {'sim':'pin','pin_interface':'1'}
        self.assertEqual(m.prompt_step(pin, 1, None, False), (None, False))
        self.assertTrue(m.prompt_step(pin, 1, None, True)[1])
        self.assertTrue(m.prompt_step({'sim':'puk','pin_interface':'1'}, 2, None, True)[1])
        self.assertFalse(m.prompt_step({'sim':'pin'}, 2, None, True)[1])


if __name__ == '__main__': unittest.main()
