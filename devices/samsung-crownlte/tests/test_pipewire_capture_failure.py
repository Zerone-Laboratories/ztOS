"""Exercise the real Crown config with a nonexistent card in a private server.

Run as the desktop user on a Linux system with PipeWire installed. No real
capture device is opened; neither the session server nor its sockets change.
"""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time
import unittest

CONTEXT = '''
context.properties = { core.daemon = true core.name = crown-isolation-test }
context.spa-libs = {
    support.* = support/libspa-support
    audio.convert.* = audioconvert/libspa-audioconvert
    api.alsa.* = alsa/libspa-alsa
}
context.modules = [
    { name = libpipewire-module-protocol-native }
    { name = libpipewire-module-spa-node-factory }
    { name = libpipewire-module-adapter }
]
'''


@unittest.skipUnless(shutil.which('pipewire') and os.environ.get('XDG_RUNTIME_DIR'), 'requires a Linux PipeWire user session')
class CaptureFailureTests(unittest.TestCase):
    def test_microphone_error_does_not_stop_server(self):
        path = Path(__file__).parents[1] / 'overlay/etc/pipewire/pipewire.conf.d/60-crown-microphone.conf'
        microphone = path.read_text()
        self.assertEqual(microphone.count('hw:ZrnAbox,2'), 1)
        microphone = microphone.replace('hw:ZrnAbox,2', 'hw:999,999')
        microphone = microphone.replace('crown-microphone', 'unavailable-test-input')
        mandatory = re.sub(r'flags\s*=\s*\[\s*nofail\s*\]', '', microphone)
        with tempfile.TemporaryDirectory(prefix='crown-audio-test-', dir=os.environ['XDG_RUNTIME_DIR']) as directory:
            for optional, fragment in ((False, mandatory), (True, microphone)):
                with self.subTest(optional=optional):
                    case = Path(directory) / str(optional)
                    case.mkdir(mode=0o700)
                    config = case / 'test.conf'
                    config.write_text(CONTEXT + fragment)
                    env = dict(os.environ, PIPEWIRE_RUNTIME_DIR=str(case), PIPEWIRE_CONFIG_DIR=str(case))
                    with (case / 'test.log').open('w+') as log:
                        process = subprocess.Popen(['pipewire', '-c', str(config)], env=env, stdout=log, stderr=subprocess.STDOUT)
                        try:
                            deadline = time.monotonic() + 2
                            while process.poll() is None and time.monotonic() < deadline:
                                time.sleep(.1)
                            running = process.poll() is None
                            log.seek(0)
                            output = log.read()
                            self.assertIn('capture open failed', output)
                            if optional:
                                self.assertTrue(running, output)
                                self.assertTrue((case / 'crown-isolation-test').is_socket())
                            else:
                                self.assertFalse(running, 'mandatory-input control must reproduce the startup failure')
                                self.assertNotEqual(process.returncode, 0)
                        finally:
                            if process.poll() is None:
                                process.terminate()
                            try:
                                process.wait(timeout=3)
                            except subprocess.TimeoutExpired:
                                process.kill()
                                process.wait(timeout=3)


if __name__ == '__main__':
    unittest.main()
