#!/usr/bin/python3
"""SIM Toolkit compatibility command and locked-SIM watcher; no stored PINs."""
import os
from pathlib import Path
import stat
import subprocess
import sys
import time

STATUS = Path('/run/ztoscorenetworking/status')
CONTROL = '/run/ztoscorenetworking.ctl'
FIELDS = {'sim', 'registered', 'tech', 'pin_interface', 'pin_pending', 'pin_result',
          'pin_settings', 'pin_enabled', 'pin_operation', 'pin_request'}


def status():
    try:
        return {k: v for line in STATUS.read_text().splitlines() if '=' in line
                for k, v in [line.split('=', 1)] if k in FIELDS}
    except OSError:
        return {}


def write_control(command):
    fd = os.open(CONTROL, os.O_WRONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if not stat.S_ISFIFO(info.st_mode) or info.st_uid != 0:
            raise RuntimeError('Canalul de deblocare nu este disponibil.')
        data = (command + '\n').encode('ascii')
        if os.write(fd, data) != len(data):
            raise RuntimeError('Cererea nu a fost transmisă complet.')
    finally:
        os.close(fd)


def valid_pin(pin):
    return 4 <= len(pin) <= 8 and all(c in '0123456789' for c in pin)


def submit(pin):
    if not valid_pin(pin): raise ValueError('PIN-ul trebuie să conțină 4–8 cifre.')
    current = status()
    if current.get('pin_interface') != '1' or current.get('sim') != 'pin':
        raise RuntimeError('Modemul nu cere acum PIN-ul SIM.')
    if current.get('pin_pending') == '1':
        raise RuntimeError('O cerere de deblocare este deja în curs.')
    baseline = int(current.get('pin_request', '0'))
    write_control('pin ' + pin)
    return baseline


def settings_action(operation, current_pin, new_pin=''):
    if not valid_pin(current_pin) or operation == 'change' and not valid_pin(new_pin):
        raise ValueError('PIN-ul trebuie să conțină 4–8 cifre.')
    current = status()
    if current.get('sim') != 'ready' or current.get('pin_settings') != '1':
        raise RuntimeError('Deblochează mai întâi cartela SIM.')
    if current.get('pin_pending') == '1':
        raise RuntimeError('O operație SIM este deja în curs.')
    commands = {'enable': 'pin-lock on ', 'disable': 'pin-lock off ', 'change': 'pin-change '}
    if operation not in commands: raise ValueError('Operație SIM necunoscută.')
    baseline = int(current.get('pin_request', '0'))
    write_control(commands[operation] + current_pin + (' ' + new_pin if operation == 'change' else ''))
    return baseline


def prompt_step(current, revision, previous, display_ready):
    if not display_ready:
        return None, False
    key = (current.get('sim'), revision)
    show = key != previous and current.get('pin_interface') == '1' and key[0] in ('pin', 'puk')
    return key, show


def watch():
    # Only the configured graphical user owns the phone's prompt. An SSH
    # administrator's separate user manager must not launch another dialog.
    uid = 1000
    try:
        for line in Path('/etc/ztos/user.conf').read_text().splitlines():
            if line.startswith('ZTOS_UID='): uid = int(line.split('=', 1)[1].strip('"\''))
    except (OSError, ValueError): pass
    if os.getuid() != uid:
        return
    runtime = Path(os.environ.get('XDG_RUNTIME_DIR', f'/run/user/{uid}'))
    previous = None
    while True:
        try: revision = STATUS.stat().st_mtime_ns
        except OSError: revision = 0
        previous, show = prompt_step(status(), revision, previous, (runtime/'wayland-0').is_socket())
        if show:
            subprocess.run(['systemctl', '--user', 'start', 'crown-sim-ui.service'],
                           check=False, timeout=5, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(1)


def application(settings_mode=False):
    """Legacy command delegates to the system SDK application."""
    binary = '/usr/local/lib/ztos/apps/com.zerone.simtoolkit'
    os.execv(binary, [binary] + (['--pin'] if settings_mode else []))


if __name__ == '__main__':
    if sys.argv[1:] == ['--watch']:
        watch()
    elif sys.argv[1:] == ['--submit-stdin']:
        value = sys.stdin.readline(32).rstrip('\r\n')
        try: submit(value)
        except Exception as error: raise SystemExit(str(error))
        finally: value = ''
        print('SIM_PIN_REQUEST_SENT_ONCE')
    elif sys.argv[1:] == ['--settings']:
        application(settings_mode=True)
    elif not sys.argv[1:]:
        application()
    else:
        raise SystemExit('Usage: crown-sim [--watch|--submit-stdin|--settings]')
