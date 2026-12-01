"""System SIM dashboard and explicit user-controlled SIM operations."""
import os
from pathlib import Path
import sys
import time

from PySide6.QtCore import QEvent, QTimer, Qt
from PySide6.QtGui import QColor, QPainter, QPainterPath, QPen
from PySide6.QtNetwork import QLocalServer, QLocalSocket
from PySide6.QtWidgets import QGridLayout, QPushButton, QWidget
import ztos
import sim_api as api
from model import SignalHistory, number, rssi_text

SIM = {'ready': 'Deblocat', 'pin': 'PIN necesar', 'puk': 'PUK necesar',
       'absent': 'Nedetectat', 'error': 'Eroare SIM'}
REG = {'home': 'Înregistrat', 'roaming': 'Roaming', 'searching': 'Caută rețea',
       'denied': 'Refuzat de rețea', 'none': 'Neînregistrat'}


class SignalGraph(QWidget):
    def __init__(self, history):
        super().__init__()
        self.history = history
        self.setMinimumHeight(145)

    def paintEvent(self, event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.Antialiasing)
        w, h = self.width(), self.height() - 18
        painter.setPen(QColor('#404040'))
        for level in range(6):
            y = int(h - 5 - level * (h - 10) / 5)
            painter.drawLine(18, y, w - 4, y)
            painter.drawText(0, y + 4, str(level))
        samples = self.history.samples[-120:]
        if not samples:
            painter.setPen(QColor('#aaaaaa'))
            painter.drawText(self.rect(), Qt.AlignCenter, 'Se așteaptă primul eșantion')
            return
        first, last = samples[0]['t'], samples[-1]['t']
        span = max(60, last - first)
        path, previous = QPainterPath(), None
        for sample in samples:
            x = 20 + (sample['t'] - first) / span * max(1, w - 28)
            y = h - 5 - sample['bars'] * (h - 10) / 5
            if previous is None or sample['t'] - previous > 45:
                path.moveTo(x, y)
            else:
                path.lineTo(x, y)
            painter.setPen(QPen(ztos.accent(), 3))
            painter.drawPoint(int(x), int(y))
            previous = sample['t']
        painter.setPen(QPen(ztos.accent(), 2))
        painter.drawPath(path)
        painter.setPen(QColor('#aaaaaa'))
        painter.drawText(18, self.height() - 1, time.strftime('%H:%M', time.localtime(first)))
        painter.drawText(max(18, w - 42), self.height() - 1, time.strftime('%H:%M', time.localtime(last)))


class Home(ztos.Pivot):
    def __init__(self, controller):
        self.controller = controller
        self.fields = {}
        overview, network, history, options = [ztos.Page(s) for s in ('stare', 'rețea', 'semnal', 'opțiuni')]
        overview.section('SIM TOOLKIT')
        for key, title in (('sim', 'SIM'), ('operator', 'Operator'), ('registered', 'Înregistrare'),
                           ('tech', 'Tehnologie'), ('data', 'Date mobile'), ('apn', 'APN activ')):
            self.fields[key] = overview.entry(title, '…')
        overview.entry('Administrare PIN', 'Deblocare, activare, dezactivare sau schimbare', lambda: controller.open('pin'))
        overview.entry('Puncte de acces', 'Profil automat și APN-uri din lista sistemului', lambda: controller.open('apn'))
        network.section('REȚEAUA RAPORTATĂ DE MODEM')
        for key, title in (('cs', 'Voce / CS'), ('ps', 'Date / PS'), ('eps', 'LTE / EPS'),
                           ('area', 'LAC / TAC'), ('cell', 'Identificator celulă'), ('cell_age', 'Actualizarea celulei'),
                           ('source', 'Sursa APN'), ('carrier', 'Rețeaua profilului')):
            self.fields[key] = network.entry(title, '…')
        network.text('Informațiile celulei sunt afișate când modemul le raportează. Nu sunt salvate în istoric.', size=13)
        history.section('ISTORIC LOCAL')
        self.fields['signal'] = history.entry('Semnal raportat', '…')
        self.graph = history.add(SignalGraph(controller.history))
        self.history_note = history.text('', size=13)
        history.text('Un eșantion la 15 secunde cât timp aplicația este deschisă. Se păstrează cel mult 720 de eșantioane.', size=13)
        history.entry('Șterge istoricul', 'Elimină doar eșantioanele locale de semnal', self.clear_history)
        options.section('CONEXIUNE')
        self.data_button = options.button('…', lambda: self.confirm_action('data'))
        self.airplane_button = options.button('…', lambda: self.confirm_action('airplane'))
        options.entry('Reînregistrare în rețea', 'Solicită selectarea automată; conexiunea poate fi întreruptă', lambda: self.confirm_action('register'))
        options.entry('Setări APN', 'Profilul utilizat de datele mobile', lambda: controller.open('apn'))
        options.entry('Securitate SIM', 'Operațiile necesită PIN-ul introdus de tine', lambda: controller.open('pin'))
        self.notice = options.text('', size=14)
        super().__init__([overview, network, history, options])
        self.bar(ztos.RoundButton('refresh', 'actualizează', controller.refresh))

    def clear_history(self):
        def result(index):
            if index == 1:
                self.controller.history.clear()
                self.controller.refresh()
                self.graph.update()
        ztos.message('Istoric semnal', 'Ștergi istoricul local al semnalului?', ['Anulează', 'Șterge'], result)

    def confirm_action(self, kind):
        state = self.controller.state
        command = kind
        if kind in ('data', 'airplane'):
            field = 'data_on' if kind == 'data' else 'airplane'
            command += ' off' if state.get(field) == '1' else ' on'
        messages = {'data': 'Modifici conexiunea de date mobile?',
                    'airplane': 'Modifici modul avion? Rețeaua mobilă va fi întreruptă sau repornită.',
                    'register': 'Soliciți reînregistrarea automată în rețeaua mobilă?'}
        def result(index):
            if index != 1:
                return
            try:
                api.action(command)
                self.notice.setText('Cererea a fost trimisă. Așteptăm răspunsul modemului.')
            except (OSError, ValueError, RuntimeError) as error:
                self.notice.setText(str(error))
        ztos.message('Conexiune mobilă', messages[kind], ['Anulează', 'Continuă'], result)

    def refresh(self, state):
        now = time.monotonic()
        seen = number(state.get('cell_updated_ms'), 0) / 1000
        age = max(0, int(now - seen)) if seen else None
        data = 'Oprite' if state.get('data_on') != '1' else 'Conectate' if state.get('data') == '1' else 'Pornite; fără sesiune activă'
        values = {'sim': SIM.get(state.get('sim'), 'Se verifică' if state else 'Serviciu indisponibil'),
                  'operator': state.get('operator') or 'Neraportat', 'registered': REG.get(state.get('registered'), 'Indisponibil'),
                  'tech': state.get('tech') or 'Indisponibil', 'data': data, 'apn': state.get('apn') or 'Neraportat încă',
                  'cs': REG.get(state.get('registered_cs'), 'Neraportat'), 'ps': REG.get(state.get('registered_ps'), 'Neraportat'),
                  'eps': REG.get(state.get('registered_eps'), 'Neraportat'), 'area': state.get('cell_area') or 'Neraportat',
                  'cell': state.get('cell_id') or 'Neraportat', 'cell_age': f'Acum {age} secunde' if age is not None else 'Neraportată',
                  'source': {'automatic': 'Lista sistemului (SIM)', 'manual': 'Profil manual'}.get(state.get('apn_source'), 'Neraportată'),
                  'carrier': state.get('apn_network') or 'Neraportată',
                  'signal': f"{state.get('bars')}/5 · {rssi_text(state.get('signal_rssi'))}" if 0 <= number(state.get('bars')) <= 5 else 'Indisponibil'}
        for key, value in values.items():
            self.fields[key].set_detail(value)
        self.data_button.setText('Oprește datele mobile' if state.get('data_on') == '1' else 'Pornește datele mobile')
        self.airplane_button.setText('Dezactivează modul avion' if state.get('airplane') == '1' else 'Activează modul avion')
        self.data_button.setEnabled(bool(state) and state.get('call') == 'idle')
        self.airplane_button.setEnabled(bool(state) and state.get('call') == 'idle')
        self.history_note.setText(f'{len(self.controller.history.samples)} eșantioane păstrate')


class PinOptions(ztos.Page):
    def __init__(self, controller):
        super().__init__('securitate SIM')
        self.controller = controller
        self.info = self.text('Se verifică starea SIM…')
        self.unlock = self.button('Deblochează SIM', lambda: controller.push(PinPage(controller, 'unlock')))
        self.buttons = []
        for operation, title in (('change', 'Schimbă PIN-ul'), ('enable', 'Activează cererea PIN'), ('disable', 'Dezactivează cererea PIN')):
            self.buttons.append((operation, self.button(title, lambda checked=False, op=operation: controller.push(PinPage(controller, op)))))
        self.text('Codul nu este salvat. Fiecare încercare este trimisă numai după apăsarea butonului de confirmare.', size=13)

    def shown(self):
        try:
            if self.controller.state.get('sim') == 'ready':
                api.action('pin-settings')
        except (OSError, ValueError, RuntimeError) as error:
            self.info.setText(str(error))
        self.refresh(self.controller.state)

    def refresh(self, state):
        lock = {'1': 'activată', '0': 'dezactivată'}.get(state.get('pin_enabled'), 'necunoscută')
        self.info.setText(f"SIM: {SIM.get(state.get('sim'), 'indisponibil')}. Cerere PIN: {lock}.")
        self.unlock.setEnabled(state.get('sim') == 'pin' and state.get('pin_pending') != '1')
        ready = state.get('sim') == 'ready' and state.get('pin_settings') == '1' and state.get('pin_pending') != '1'
        for operation, button in self.buttons:
            button.setEnabled(ready and not (operation == 'enable' and lock == 'activată' or operation == 'disable' and lock == 'dezactivată'))


class PinPage(ztos.Page):
    def __init__(self, controller, operation='unlock', automatic=False):
        super().__init__({'unlock': 'deblocare SIM', 'change': 'schimbare PIN', 'enable': 'activare PIN', 'disable': 'dezactivare PIN'}[operation])
        self.controller, self.operation, self.automatic = controller, operation, automatic
        self.baseline = None
        self.sent_at = 0
        self.owner = None
        self.close_scheduled = False
        self.info = self.text('')
        self.current = self.textbox('PIN curent', password=True)
        self.fields = [self.current]
        if operation == 'change':
            self.new = self.textbox('PIN nou', password=True)
            self.confirm = self.textbox('Repetă PIN-ul nou', password=True)
            self.fields += [self.new, self.confirm]
        for index, box in enumerate(self.fields):
            box.field.setReadOnly(True)
            box.field.setFocusPolicy(Qt.NoFocus)
            box.field.setProperty('pinIndex', index)
            box.field.installEventFilter(self)
            box.field.setMaxLength(8)
        self.active_field = 0
        self.stage = self.button('PIN curent selectat', self.next_field) if operation == 'change' else None
        keypad = QWidget()
        grid = QGridLayout(keypad)
        for index, key in enumerate(('1', '2', '3', '4', '5', '6', '7', '8', '9', 'Șterge', '0', '⌫')):
            button = QPushButton(key)
            button.setMinimumHeight(46)
            button.clicked.connect(lambda checked=False, value=key: self.key(value))
            grid.addWidget(button, index // 3, index % 3)
        self.keypad = self.add(keypad)
        self.submit_button = self.button('Confirmă o singură dată', self.submit)
        self.text('4–8 cifre. Codul nu este salvat sau retrimis automat. După deblocare, această pagină se închide singură.', size=13)
        self.refresh(controller.state)

    def next_field(self):
        self.active_field = (self.active_field + 1) % len(self.fields)
        self.stage.setText(('PIN curent', 'PIN nou', 'Repetare PIN nou')[self.active_field] + ' selectat')

    def eventFilter(self, watched, event):
        if event.type() == QEvent.MouseButtonPress and watched.property('pinIndex') is not None:
            self.active_field = int(watched.property('pinIndex'))
            if self.stage:
                self.stage.setText(('PIN curent', 'PIN nou', 'Repetare PIN nou')[self.active_field] + ' selectat')
            return True
        return super().eventFilter(watched, event)

    def key(self, value):
        field = self.fields[self.active_field]
        text = field.text()
        field.set_text('' if value == 'Șterge' else text[:-1] if value == '⌫' else text + value if len(text) < 8 else text)
        self.refresh(self.controller.state)

    def clear_codes(self):
        for field in self.fields:
            field.set_text('')

    def submit(self):
        if self.baseline is not None:
            return
        try:
            new = self.new.text() if self.operation == 'change' else ''
            if self.operation == 'change' and new != self.confirm.text():
                raise ValueError('Cele două coduri PIN noi nu coincid.')
            self.owner = self.controller.state.get('daemon_pid')
            self.baseline = api.request(self.operation, self.current.text(), new)
            self.sent_at = time.monotonic()
            self.info.setText('Cerere trimisă. Se așteaptă confirmarea modemului…')
        except (OSError, ValueError, RuntimeError) as error:
            self.info.setText(str(error))
        finally:
            self.clear_codes()
        self.refresh(self.controller.state)

    def refresh(self, state):
        sim = state.get('sim')
        if self.operation == 'unlock' and sim == 'ready':
            self.info.setText('SIM deblocat. Se închide…')
            self.clear_codes()
            if not self.close_scheduled:
                self.close_scheduled = True
                QTimer.singleShot(800, self.finish_unlock)
        elif sim == 'puk':
            self.baseline = None
            self.info.setText('Cartela cere PUK. Obține codul de la operator; aici nu sunt trimise încercări PUK.')
            self.clear_codes()
        elif sim not in ('ready', 'pin'):
            self.baseline = None
            self.info.setText('Cartela SIM nu este disponibilă.')
            self.clear_codes()
        elif self.baseline is not None:
            if self.owner != state.get('daemon_pid') or not state:
                self.baseline = None
                self.info.setText('Serviciul modemului a repornit. Cererea nu este retrimisă; verifică starea SIM.')
            elif number(state.get('pin_request'), 0) > self.baseline and state.get('pin_pending') != '1':
                result = state.get('pin_result')
                if result in ('rejected', 'transport-error', 'timeout'):
                    self.baseline = None
                    self.info.setText('Operație respinsă. Verifică PIN-ul și starea SIM înainte de altă încercare.' if result == 'rejected' else 'Modemul nu a confirmat operația. Nu am retrimis codul.')
                elif result == 'accepted' and self.operation != 'unlock':
                    self.baseline = None
                    self.info.setText('Operația PIN a fost acceptată de modem.')
            elif state.get('pin_pending') != '1' and time.monotonic() - self.sent_at > 35:
                self.baseline = None
                self.info.setText('Modemul nu a preluat cererea. Codul nu a fost retrimis; verifică starea SIM.')
        elif not self.info.text():
            self.info.setText('Introdu codul PIN al cartelei.')
        allowed = (sim == 'pin' if self.operation == 'unlock' else sim == 'ready' and state.get('pin_settings') == '1')
        allowed = allowed and self.baseline is None and state.get('pin_pending') != '1'
        self.keypad.setEnabled(bool(allowed))
        if self.stage:
            self.stage.setEnabled(bool(allowed))
        valid = all(api.valid_pin(field.text()) for field in self.fields)
        self.submit_button.setEnabled(bool(allowed and valid))

    def finish_unlock(self):
        if self.controller.state.get('sim') != 'ready':
            self.close_scheduled = False
            return
        self.controller.app.close()

    def back(self):
        self.clear_codes()
        return False


class ApnPage(ztos.Page):
    def __init__(self, controller):
        super().__init__('punct de acces')
        self.controller = controller
        settings = api.apn_settings()
        self.active = self.text('')
        self.entry('Alege un profil', 'Automat (SIM) sau APN din lista sistemului', self.choose)
        self.apn = self.textbox('APN manual (gol = automat)', settings.get('apn', ''))
        self.user = self.textbox('Nume utilizator', settings.get('user', ''))
        self.password = self.textbox('Parolă APN', settings.get('password', ''), password=True)
        self.auth = settings.get('auth', 'none')
        if self.auth not in ('none', 'pap', 'chap'):
            self.auth = 'none'
        self.auth_row = self.entry('Autentificare', self.auth, self.cycle_auth)
        self.notice = self.text('', size=14)
        self.button('Salvează și reconectează', self.save)
        self.text('Profilul manual se aplică numai rețelei SIM curente. Schimbarea APN-ului poate întrerupe temporar datele mobile.', size=13)

    def cycle_auth(self):
        auths = ('none', 'pap', 'chap')
        self.auth = auths[(auths.index(self.auth) + 1) % 3]
        self.auth_row.set_detail(self.auth)

    def choose(self):
        page = ztos.Page('profil APN')
        def select(value):
            self.apn.set_text(value)
            self.user.set_text('')
            self.password.set_text('')
            self.auth = 'none'
            self.auth_row.set_detail(self.auth)
            self.controller.app.pop()
        page.entry('Automat (SIM)', 'Folosește lista sistemului pentru operatorul curent', lambda: select(''))
        profiles = api.apn_profiles(self.controller.state.get('apn_network', ''))
        for network, value in profiles:
            page.entry(value, 'Rețea ' + network, lambda v=value: select(v))
        if not profiles:
            page.text('Lista apare după identificarea rețelei SIM. Poți reveni la profilul automat.', size=14)
        self.controller.push(page)

    def save(self):
        def result(index):
            if index != 1:
                return
            try:
                api.save_apn(self.apn.text().strip(), self.user.text(), self.password.text(), self.auth)
                self.notice.setText('Profil salvat. Modemul reconectează datele mobile.')
            except (OSError, ValueError, RuntimeError) as error:
                self.notice.setText(str(error))
        ztos.message('APN', 'Salvezi profilul și reconectezi datele mobile?', ['Anulează', 'Salvează'], result)

    def refresh(self, state):
        self.active.setText('APN activ: ' + (state.get('apn') or 'neraportat') + '\nRețea: ' + (state.get('apn_network') or 'neidentificată'))

    def back(self):
        self.password.set_text('')
        return False


class Controller:
    def __init__(self, app):
        self.app, self.state = app, api.status()
        data = Path(os.environ.get('XDG_DATA_HOME', str(Path.home() / '.local/share')))
        self.history = SignalHistory(data / 'ztos/data/com.zerone.simtoolkit/signal-history.json')
        self.home = Home(self)
        self.timer = QTimer(app.window)
        self.timer.timeout.connect(self.refresh)
        self.timer.start(1000)
        app.qt.aboutToQuit.connect(self.flush)

    def push(self, page):
        self.app.push(page)
        if hasattr(page, 'refresh'):
            page.refresh(self.state)

    def open(self, mode):
        page = PinPage(self, automatic=True) if mode == 'unlock' else PinOptions(self) if mode == 'pin' else ApnPage(self) if mode == 'apn' else None
        if page:
            if mode == 'unlock' and isinstance(self.app.page, PinPage) and self.app.page.operation == 'unlock':
                return
            self.push(page)

    def refresh(self):
        self.state = api.status()
        if self.state.get('sim') == 'ready' and self.history.append(self.state):
            self.home.graph.update()
            if time.monotonic() - self.history.last_saved >= 60:
                self.flush()
        self.home.refresh(self.state)
        page = self.app.page
        if page is not self.home and hasattr(page, 'refresh'):
            page.refresh(self.state)

    def flush(self):
        try:
            self.history.save()
        except OSError:
            pass


def main():
    app = ztos.App()
    mode = 'unlock' if '--unlock' in sys.argv else 'pin' if '--pin' in sys.argv else 'apn' if '--apn' in sys.argv else 'home'
    runtime = Path(os.environ.get('XDG_RUNTIME_DIR', f'/run/user/{os.getuid()}'))
    socket_path = str(runtime / 'crown-sim-toolkit')
    client = QLocalSocket()
    client.connectToServer(socket_path)
    if client.waitForConnected(250):
        client.write(mode.encode())
        client.waitForBytesWritten(500)
        client.disconnectFromServer()
        return 0
    QLocalServer.removeServer(socket_path)
    server = QLocalServer()
    server.setSocketOptions(QLocalServer.UserAccessOption)
    if not server.listen(socket_path):
        raise SystemExit('SIM Toolkit este deja deschis sau sesiunea nu este disponibilă.')
    controller = Controller(app)
    def receive():
        connection = server.nextPendingConnection()
        if connection is None:
            return
        connection.waitForReadyRead(500)
        requested = bytes(connection.readAll()).decode('ascii', errors='ignore')
        connection.close()
        connection.deleteLater()
        if requested in ('unlock', 'pin', 'apn'):
            controller.open(requested)
        app.window.showNormal()
        app.window.raise_()
        app.window.activateWindow()
    server.newConnection.connect(receive)
    first = PinPage(controller, automatic=True) if mode == 'unlock' else PinOptions(controller) if mode == 'pin' else ApnPage(controller) if mode == 'apn' else controller.home
    controller.refresh()
    try:
        return app.run(first)
    finally:
        controller.flush()
        server.close()


if __name__ == '__main__':
    raise SystemExit(main())
