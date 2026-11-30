#!/usr/bin/env python3
"""A pty hub checks event-state validity across watch, screen and hub resets."""
import importlib.util
import os
from pathlib import Path
import pty
import signal
import struct
import subprocess
import tempfile
import time
import tty

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('queue_test', HERE / 'test-sensord-queue.py')
queue_test = importlib.util.module_from_spec(spec)
spec.loader.exec_module(queue_test)


def wait_for(test):
    until = time.monotonic() + 2
    while time.monotonic() < until:
        if test():
            return
        time.sleep(.01)
    raise AssertionError('Timed out waiting for proximity state')


def main():
    with tempfile.TemporaryDirectory(prefix='sensord-prox-') as tmp:
        d = Path(tmp)
        exe = d / 'sensord'
        subprocess.run(['cc', '-O2', '-std=c11', '-Wall', '-Wno-unused-parameter', '-Werror',
                        '-o', str(exe), str(HERE / 'ztoscsf-sensord.c'), '-lm'], check=True)
        root = d / 'root'
        (root / 'run/user/1000').mkdir(parents=True)
        (root / 'var/lib').mkdir(parents=True)
        seq = d / 'resume'; seq.write_text('0\n')
        master, slave = pty.openpty()
        tty.setraw(master); tty.setraw(slave)
        env = dict(os.environ, ZTOSCSF_ROOT=str(root), ZTOSCSF_SSP=os.ttyname(slave),
                   ZTOSCSF_RESUME_SEQ=str(seq))
        hub = queue_test.Hub(master)
        ctl = root / 'run/ztoscsf-sensord.ctl'
        generation = root / 'run/ztoscsf-sensors/prox-generation'
        current = root / 'run/ztoscsf-sensors/prox-current'

        def say(command):
            fd = os.open(ctl, os.O_WRONLY | os.O_NONBLOCK)
            try: os.write(fd, (command + '\n').encode())
            finally: os.close(fd)

        def ack(command, sensor):
            kind, head, _ = queue_test.header(hub)
            while kind == 'time':
                kind, head, _ = queue_test.header(hub)
            assert kind == 'header' and head[0] == command
            hub.echo(head)
            packet = hub.token(1)
            assert packet and packet[0] == 'payload' and packet[1][0] == sensor

        with (d / 'stderr').open('w') as err:
            proc = subprocess.Popen([str(exe)], env=env, stderr=err, stdout=err)
            try:
                ack(0xa1, 9)
                assert generation.read_text().strip() == '0'
                say('watch prox 200'); ack(0xa1, 7)
                first = int(generation.read_text())
                assert first > 0
                hub.frame(struct.pack('<BBBBQ', 0x37, 7, 1, 99, 0))
                wait_for(current.exists)
                assert current.read_text().split() == [str(first), '1', '99']
                say('watch prox 200')
                time.sleep(.05)
                assert int(generation.read_text()) == first, 'renewal preserves the last event'
                say('unwatch prox'); ack(0xa2, 7)
                assert generation.read_text().strip() == '0'
                say('watch prox 200'); ack(0xa1, 7)
                second = int(generation.read_text())
                assert second != first and second > 0
                assert int(current.read_text().split()[0]) != second, 'old event must be rejected'
                hub.frame(struct.pack('<BBBBQ', 0x37, 7, 0, 101, 0))
                wait_for(lambda: int(current.read_text().split()[0]) == second)
                hub.frame(bytes([0x0a]))
                ack(0xa1, 9); ack(0xa1, 7)
                assert int(generation.read_text()) not in (0, first, second), 'hub reset starts a new interval'
                say('screen off'); ack(0xa2, 9); ack(0xa2, 7)
                assert generation.read_text().strip() == '0'
                proc.send_signal(signal.SIGTERM); proc.wait(3)
                assert proc.returncode == 0
            finally:
                if proc.poll() is None:
                    proc.kill(); proc.wait()
                os.close(master); os.close(slave)
        print('PASS: proximity event lifetime, renewals, disable, re-enable, hub reset and screen-off')


if __name__ == '__main__':
    main()
