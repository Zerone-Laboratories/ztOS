"""SIM Toolkit uses temporary files/mocked controls; never sends a real PIN."""
import importlib.util
import json
import os
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).parents[3]
sys.path.insert(0, str(ROOT / 'apps/sim-toolkit'))
import model
import sim_api as api

READY = {'sim': 'ready', 'call': 'idle', 'pin_interface': '1', 'pin_settings': '1',
         'pin_pending': '0', 'pin_request': '4', 'apn_network': '22605', 'data': '0', 'airplane': '0'}


class SimControls(unittest.TestCase):
    def test_explicit_pin_and_no_duplicate_pending_attempt(self):
        with patch.object(api, 'status', return_value={**READY, 'sim': 'pin'}), patch.object(api, 'write_control') as write:
            self.assertEqual(api.request('unlock', '4826'), 4)
            write.assert_called_once_with('pin 4826')
        with patch.object(api, 'status', return_value={**READY, 'sim': 'pin', 'pin_pending': '1'}), patch.object(api, 'write_control') as write:
            with self.assertRaises(RuntimeError): api.request('unlock', '4826')
            write.assert_not_called()

    def test_pin_management_validation_and_capability(self):
        with patch.object(api, 'status', return_value=READY), patch.object(api, 'write_control') as write:
            api.request('change', '4826', '9371')
            write.assert_called_once_with('pin-change 4826 9371')
        for value in ('123', '123456789', '12\n34', '１２３４'):
            with patch.object(api, 'write_control') as write:
                with self.assertRaises(ValueError): api.request('unlock', value)
                write.assert_not_called()
        with patch.object(api, 'status', return_value={**READY, 'pin_settings': '0'}), patch.object(api, 'write_control') as write:
            with self.assertRaises(RuntimeError): api.request('disable', '4826')
            write.assert_not_called()

    def test_network_operations_cannot_interrupt_a_call(self):
        with patch.object(api, 'status', return_value={**READY, 'call': 'active'}), patch.object(api, 'write_control') as write:
            for command in ('airplane on', 'data off', 'register'):
                with self.assertRaises(RuntimeError): api.action(command)
            write.assert_not_called()

    def test_apn_validation_precedes_file_access(self):
        with patch.object(api, 'status', return_value=READY), patch.object(api.os, 'open') as opened:
            for value in ('internet\napn=x', 'internet;AT', 'x"', 'x' * 102):
                with self.assertRaises(ValueError): api.save_apn(value)
            opened.assert_not_called()

    @unittest.skipUnless(hasattr(os, 'O_NOFOLLOW'), 'requires Linux file controls')
    def test_explicit_apn_write_is_scoped_and_automatic_clears_credentials(self):
        original_fstat = os.fstat
        def root_info(fd):
            info = original_fstat(fd)
            return SimpleNamespace(st_mode=info.st_mode, st_uid=0, st_nlink=info.st_nlink)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'apn'
            path.write_text('apn=previous\n')
            with patch.object(api, 'APN_FILE', path), patch.object(api, 'status', return_value=READY), patch.object(api, 'write_control') as write, patch.object(api.os, 'fstat', side_effect=root_info):
                api.save_apn('manual.internet', 'fixture-user', 'fixture-password', 'pap')
                self.assertIn('network = 22605\n', path.read_text())
                write.assert_called_once_with('apn')
                api.save_apn()
                self.assertIn('password = \n', path.read_text())
                self.assertIn('network = \n', path.read_text())

    @unittest.skipUnless(hasattr(os, 'O_NOFOLLOW'), 'requires Linux file controls')
    def test_control_regular_file_is_never_written(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'not-a-fifo'
            path.write_text('unchanged')
            with patch.object(api, 'CONTROL', str(path)):
                with self.assertRaises(RuntimeError): api.write_control('pin 4826')
            self.assertEqual(path.read_text(), 'unchanged')

    def test_apn_profiles_come_from_bundled_current_country(self):
        with tempfile.TemporaryDirectory() as directory:
            table = Path(directory) / 'apns'
            table.write_text('# carrier list\n22605 internet\n22601 internet.vodafone.ro\n310260 fast.t-mobile.com\n22610 bad;AT\n')
            with patch.object(api, 'APNS_FILE', table):
                self.assertEqual(api.apn_profiles('22605'), [('22605', 'internet'), ('22601', 'internet.vodafone.ro')])
                self.assertEqual(api.apn_profiles(''), [])

    def test_other_network_saved_apn_is_not_offered_for_current_sim(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'apn'
            path.write_text('apn=old.profile\nnetwork=22601\npassword=not-the-current-profile\n')
            with patch.object(api, 'APN_FILE', path), patch.object(api, 'status', return_value=READY):
                self.assertEqual(api.apn_settings(), {})

    def test_status_filters_private_identifiers_and_dead_daemon(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'status'
            path.write_text('sim=ready\ndaemon_pid=123\nimei=private\ncall_number=private\nbars=3\n')
            with patch.object(api, 'STATUS', path), patch.object(api, 'daemon_alive', return_value=True):
                self.assertEqual(api.status(), {'sim': 'ready', 'daemon_pid': '123', 'bars': '3'})
            with patch.object(api, 'STATUS', path), patch.object(api, 'daemon_alive', return_value=False):
                self.assertEqual(api.status(), {})


class SignalHistoryTests(unittest.TestCase):
    def test_bounded_history_excludes_cell_and_credentials(self):
        with tempfile.TemporaryDirectory() as directory:
            history = model.SignalHistory(Path(directory) / 'history.json')
            for n in range(800):
                history.append({'bars': '3', 'signal_rssi': '19', 'tech': '4G', 'pin': 'secret', 'cell_id': 'private'}, now=1000 + n * 15)
            history.save()
            saved = json.loads(history.path.read_text())
            self.assertEqual(len(saved), 720)
            self.assertEqual(set(saved[0]), {'t', 'bars', 'rssi', 'tech'})
            self.assertEqual(len(model.SignalHistory(history.path).samples), 720)
            self.assertFalse(history.append({'bars': '4'}, now=history.samples[-1]['t'] + 1))
            history.clear()
            self.assertEqual(json.loads(history.path.read_text()), [])

    def test_unknown_signal_and_invalid_numbers_are_not_fabricated(self):
        self.assertIn('Indisponibil', model.rssi_text('99'))
        self.assertEqual(model.rssi_text('20'), '-73 dBm')
        self.assertEqual(model.number(float('inf')), -1)
        self.assertEqual(model.number(float('nan')), -1)
        self.assertIsNone(model.SignalHistory.clean({'t': 10, 'bars': 6, 'rssi': 20}))


if importlib.util.find_spec('PySide6'):
    os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
    sys.path.insert(0, str(ROOT / 'sdk/runtime'))
    import main as gui

    class SdkUiTests(unittest.TestCase):
        @classmethod
        def setUpClass(cls):
            os.environ['ZTOS_MANIFEST'] = json.dumps({'id': 'com.zerone.simtoolkit', 'name': 'SIM Toolkit', 'caps': 'SIM TOOLKIT'})
            cls.app = gui.ztos.App([])

        def setUp(self):
            self.directory = tempfile.TemporaryDirectory()
            self.data = patch.dict(os.environ, {'XDG_DATA_HOME': self.directory.name})
            self.data.start()
            self.status = patch.object(api, 'status', return_value=READY)
            self.status.start()
            self.controller = gui.Controller(self.app)
            self.controller.timer.stop()

        def tearDown(self):
            self.status.stop()
            self.data.stop()
            self.directory.cleanup()

        def test_pages_construct_and_render(self):
            with patch.object(api, 'apn_settings', return_value={}):
                pages = [self.controller.home, gui.PinOptions(self.controller), gui.PinPage(self.controller, 'change'), gui.ApnPage(self.controller)]
            for page in pages:
                page.resize(360, 640)
                page.refresh(READY)
                self.app.qt.processEvents()
                self.assertFalse(page.grab().isNull())

        def test_keypad_single_submission_and_stale_result(self):
            locked = {**READY, 'sim': 'pin', 'daemon_pid': '123'}
            self.controller.state = locked
            with patch.object(gui.QTimer, 'singleShot'):
                page = gui.PinPage(self.controller)
                for digit in '4826': page.key(digit)
                with patch.object(api, 'request', return_value=4) as request:
                    page.submit()
                    page.submit()
                    request.assert_called_once_with('unlock', '4826', '')
                self.assertEqual(page.current.text(), '')
                page.refresh({**locked, 'pin_result': 'rejected', 'pin_request': '4'})
                self.assertEqual(page.baseline, 4)
                page.refresh({**locked, 'pin_result': 'rejected', 'pin_request': '5', 'pin_pending': '0'})
                self.assertIsNone(page.baseline)
                self.assertIn('respins', page.info.text())

        def test_unlock_closes_only_after_sim_becomes_ready(self):
            locked = {**READY, 'sim': 'pin'}
            self.controller.state = locked
            with patch.object(gui.QTimer, 'singleShot') as schedule:
                page = gui.PinPage(self.controller, automatic=True)
                page.refresh(locked)
                schedule.assert_not_called()
                page.refresh(READY)
                schedule.assert_called_once()
                with patch.object(self.app, 'close') as close:
                    self.controller.state = READY
                    page.finish_unlock()
                    close.assert_called_once()

        def test_missing_ack_does_not_retry_and_puk_clears_the_form(self):
            locked = {**READY, 'sim': 'pin', 'daemon_pid': '123'}
            self.controller.state = locked
            with patch.object(gui.QTimer, 'singleShot'):
                page = gui.PinPage(self.controller)
                page.baseline, page.owner, page.sent_at = 4, '123', -100
                with patch.object(api, 'request') as request:
                    page.refresh(locked)
                    self.assertIsNone(page.baseline)
                    request.assert_not_called()
                for digit in '4826': page.key(digit)
                page.refresh({**locked, 'sim': 'puk'})
                self.assertEqual(page.current.text(), '')
                self.assertFalse(page.submit_button.isEnabled())


if __name__ == '__main__':
    unittest.main()
