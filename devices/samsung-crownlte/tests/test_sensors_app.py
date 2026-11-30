"""Validate level calibration and stale/invalid readings without Qt or hardware."""
import importlib.util
from pathlib import Path
import unittest

path = Path(__file__).resolve().parents[1] / 'tools/crown-sensors.py'
spec = importlib.util.spec_from_file_location('sensor_panel', path)
panel = importlib.util.module_from_spec(spec)
spec.loader.exec_module(panel)


class LevelTests(unittest.TestCase):
    def test_unavailable_is_not_level_and_stale_samples_cannot_calibrate(self):
        level = panel.Level()
        with self.assertRaises(ValueError):
            level.tilt(10)
        for n in range(6):
            level.add((0, 0, -9.80665), n * .25)
        self.assertEqual(level.tilt(1.5), (0, 0))
        with self.assertRaises(ValueError):
            level.calibrate(5)
        with self.assertRaises(ValueError):
            level.tilt(5)
        level.add((0, 0, -9.80665), 10)
        with self.assertRaises(ValueError):
            level.calibrate(10.1)  # resuming needs new stationary samples

    def test_calibration_uses_a_stable_surface_and_reset_is_absolute(self):
        level = panel.Level()
        for n in range(6):
            level.add((1, 0, -9.75), n * .25)
        self.assertGreater(level.tilt(1.3)[0], 5)
        level.calibrate(1.3)
        self.assertAlmostEqual(level.tilt(1.3)[0], 0)
        level.add((2, 0, -9.6), 1.5)
        self.assertGreater(level.tilt(1.5)[0], 5)
        level.zero = (0, 0)
        self.assertGreater(level.tilt(1.5)[0], 10)

    def test_moving_freefall_and_invalid_payloads_cannot_set_zero(self):
        level = panel.Level()
        for n in range(6):
            level.add((1 if n % 2 else -1, 0, -9.75), n * .25)
        with self.assertRaises(ValueError):
            level.calibrate(1.3)
        with self.assertRaises(ValueError):
            level.add((0, 0, 0), 1.5)
        self.assertFalse(level.fresh(1.6))
        for values in ((float('nan'), 0, 9.8), (1, 2), (1, 2, float('inf'))):
            with self.assertRaises(ValueError):
                level.add(values, 2)

    def test_raw_channels_and_binary_proximity_keep_their_meaning(self):
        self.assertEqual(panel.values_for('pressure-raw', [12045, 63, 3254]), (12045, 63, 3254))
        self.assertEqual(panel.values_for('light', [0]), (0,))
        with self.assertRaises(ValueError):
            panel.values_for('proximity-near', [100])


if __name__ == '__main__':
    unittest.main()
