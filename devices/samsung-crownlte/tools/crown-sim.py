#!/usr/bin/python3
"""SIM PIN keypad. One submission per explicit action; no PIN storage/logging."""
import os
from pathlib import Path
import stat
import subprocess
import sys
import time

STATUS = Path('/run/ztoscorenetworking/status')
CONTROL = '/run/ztoscorenetworking.ctl'
FIELDS = {'sim', 'registered', 'tech', 'pin_interface', 'pin_pending', 'pin_result'}


def status():
    try:
        return {k: v for line in STATUS.read_text().splitlines() if '=' in line
                for k, v in [line.split('=', 1)] if k in FIELDS}
    except OSError:
        return {}


def submit(pin):
    if not 4 <= len(pin) <= 8 or any(c not in '0123456789' for c in pin):
        raise ValueError('PIN-ul trebuie să conțină 4–8 cifre.')
    current = status()
    if current.get('pin_interface') != '1' or current.get('sim') != 'pin':
        raise RuntimeError('Modemul nu cere acum PIN-ul SIM.')
    if current.get('pin_pending') == '1':
        raise RuntimeError('O cerere de deblocare este deja în curs.')
    fd = os.open(CONTROL, os.O_WRONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if not stat.S_ISFIFO(info.st_mode) or info.st_uid != 0:
            raise RuntimeError('Canalul de deblocare nu este disponibil.')
        data = ('pin ' + pin + '\n').encode('ascii')
        if os.write(fd, data) != len(data):
            raise RuntimeError('Cererea nu a fost transmisă complet.')
    finally:
        os.close(fd)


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


def application():
    from PySide6.QtCore import QTimer, Qt
    from PySide6.QtNetwork import QLocalServer, QLocalSocket
    from PySide6.QtWidgets import QApplication, QGridLayout, QLabel, QLineEdit, QPushButton, QVBoxLayout, QWidget
    class Window(QWidget):
        def __init__(self):
            super().__init__(); self.submitted = False; self.sent_at = 0; self.notice = ''
            self.setWindowTitle('SIM PIN'); self.resize(400, 720)
            self.setStyleSheet('QWidget{background:#101010;color:white;font-size:19px} QPushButton{min-height:48px;border:2px solid #309dd5;font-size:24px} QPushButton:disabled{color:#777;border-color:#444} QLineEdit{font-size:30px;border:2px solid #888;padding:12px}')
            layout = QVBoxLayout(self)
            title = QLabel('Deblocare SIM'); title.setStyleSheet('font-size:32px'); layout.addWidget(title)
            self.label = QLabel(); self.label.setWordWrap(True); layout.addWidget(self.label)
            self.code = QLineEdit(); self.code.setReadOnly(True); self.code.setMaxLength(8)
            self.code.setEchoMode(QLineEdit.EchoMode.Password); self.code.setAlignment(Qt.AlignmentFlag.AlignCenter)
            layout.addWidget(self.code)
            grid = QGridLayout(); self.keys = []
            for i, caption in enumerate(['1','2','3','4','5','6','7','8','9','Șterge','0','⌫']):
                button = QPushButton(caption); button.clicked.connect(lambda checked=False, value=caption: self.key(value))
                grid.addWidget(button, i // 3, i % 3); self.keys.append(button)
            layout.addLayout(grid)
            self.button = QPushButton('Deblochează'); self.button.clicked.connect(self.send); layout.addWidget(self.button)
            note = QLabel('Introdu PIN-ul cartelei SIM.\nCodul nu este salvat. Nu există reîncercări automate.'); note.setWordWrap(True); layout.addWidget(note)
            self.timer = QTimer(self); self.timer.timeout.connect(self.refresh); self.timer.start(300); self.refresh()
        def key(self, value):
            self.notice = ''
            if value == 'Șterge': self.code.clear()
            elif value == '⌫': self.code.setText(self.code.text()[:-1])
            elif len(self.code.text()) < 8: self.code.setText(self.code.text() + value)
            self.refresh()
        def send(self):
            try: submit(self.code.text())
            except Exception as e:
                self.notice = str(e); self.label.setText(self.notice); self.code.clear(); return
            self.code.clear(); self.submitted = True; self.sent_at = time.monotonic(); self.refresh()
        def refresh(self):
            current = status(); sim = current.get('sim', '')
            enabled = current.get('pin_interface') == '1' and sim == 'pin' and not self.submitted
            if sim == 'ready':
                self.label.setText('SIM deblocat. ' + ('Înregistrat în rețea.' if current.get('registered') in ('home','roaming') else 'Înregistrare în rețea în curs…'))
                self.code.clear()
            elif sim == 'puk':
                self.label.setText('Cartela cere PUK. Obține codul de la operator.'); self.code.clear()
            elif sim in ('absent', 'error'):
                self.submitted = False; self.code.clear()
                self.label.setText('Modemul nu detectează cartela SIM.' if sim == 'absent' else 'Modemul raportează o eroare SIM sau un alt tip de blocare.')
            elif self.submitted:
                result = current.get('pin_result')
                if result in ('rejected','transport-error','timeout') and current.get('pin_pending') != '1':
                    self.submitted = False
                    self.notice = 'PIN respins. Verifică PIN-ul cartelei.' if result == 'rejected' else 'Modemul nu a confirmat deblocarea.'
                    self.label.setText(self.notice)
                    enabled = sim == 'pin'
                else:
                    self.label.setText('Se verifică PIN-ul…' if time.monotonic()-self.sent_at < 30 else 'Încă așteptăm modemul. Codul nu este retrimis.')
            elif sim == 'pin' and current.get('pin_interface') == '1': self.label.setText(self.notice or 'Cartela SIM este blocată cu PIN.')
            else: self.label.setText('Se așteaptă inițializarea cartelei și a serviciului SIM…')
            for key in self.keys: key.setEnabled(enabled)
            self.button.setEnabled(enabled and 4 <= len(self.code.text()) <= 8)
        def closeEvent(self, event):
            self.code.clear(); event.accept()
    app = QApplication([]); app.setApplicationName('SIM PIN')
    address = str(Path(os.environ.get('XDG_RUNTIME_DIR', f'/run/user/{os.getuid()}'))/'crown-sim-ui.sock')
    server = QLocalServer(); server.setSocketOptions(QLocalServer.SocketOption.UserAccessOption)
    if not server.listen(address):
        peer = QLocalSocket(); peer.connectToServer(address)
        if peer.waitForConnected(250):
            peer.write(b'show\n'); peer.waitForBytesWritten(250); peer.disconnectFromServer(); return 0
        QLocalServer.removeServer(address)
        if not server.listen(address): raise RuntimeError('Interfața SIM nu poate fi deschisă.')
    window = Window()
    def show_existing():
        connection = server.nextPendingConnection()
        if connection:
            connection.close(); connection.deleteLater()
        window.showNormal(); window.raise_(); window.activateWindow()
    server.newConnection.connect(show_existing)
    window.show(); return app.exec()


if __name__ == '__main__':
    if sys.argv[1:] == ['--watch']:
        watch()
    elif sys.argv[1:] == ['--submit-stdin']:
        value = sys.stdin.readline(32).rstrip('\r\n')
        try: submit(value)
        except Exception as e: raise SystemExit(str(e))
        finally: value = ''
        print('SIM_PIN_REQUEST_SENT_ONCE')
    elif not sys.argv[1:]: raise SystemExit(application())
    else: raise SystemExit('Usage: crown-sim [--watch|--submit-stdin]')
