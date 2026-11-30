#!/usr/bin/python3
"""A live sensor panel and relative spirit level for the Crown OSIAL backend."""
from collections import deque
import json
import math
from pathlib import Path
import queue
import sys
import time

SENSORS = {'accelerometer': 3, 'light': 1, 'proximity-near': 1,
           'gyroscope-raw': 3, 'pressure-raw': 3}


def values_for(name, values):
    if name not in SENSORS or len(values) != SENSORS[name]:
        raise ValueError('Incomplete sensor reading')
    result = tuple(float(v) for v in values)
    if not all(math.isfinite(v) for v in result):
        raise ValueError('Invalid sensor reading')
    if name == 'proximity-near' and result[0] not in (0, 1):
        raise ValueError('Invalid proximity flag')
    return result


class Level:
    """Angles in the sensor's screen plane; zeroing needs a stationary surface."""
    def __init__(self):
        self.samples = deque(maxlen=6)
        self.zero = (0., 0.)

    def add(self, values, now):
        values = values_for('accelerometer', values)
        if not .5 * 9.80665 <= math.hypot(*values) <= 1.5 * 9.80665:
            self.samples.clear()
            raise ValueError('Keep the phone still')
        while self.samples and now - self.samples[0][0] > 2:
            self.samples.popleft()
        self.samples.append((now, values))

    def fresh(self, now):
        return bool(self.samples) and 0 <= now - self.samples[-1][0] <= 2

    @staticmethod
    def angles(values):
        x, y, z = values
        return math.degrees(math.atan2(x, abs(z))), math.degrees(math.atan2(y, abs(z)))

    def tilt(self, now):
        if not self.fresh(now):
            raise ValueError('Waiting for a fresh motion reading')
        angles = self.angles(self.samples[-1][1])
        return tuple(a - b for a, b in zip(angles, self.zero))

    def calibrate(self, now):
        if not self.fresh(now) or len(self.samples) < 4:
            raise ValueError('Hold still on a surface for one second')
        if self.samples[-1][0] - self.samples[0][0] < .6:
            raise ValueError('Hold still on a surface for one second')
        vectors = [v for _, v in self.samples]
        mean = tuple(sum(v[i] for v in vectors) / len(vectors) for i in range(3))
        if abs(math.hypot(*mean) - 9.80665) > .8:
            raise ValueError('Keep the phone still while setting zero')
        if max(math.hypot(*(v[i] - mean[i] for i in range(3))) for v in vectors) > .3:
            raise ValueError('The phone is moving; try again on a surface')
        self.zero = self.angles(mean)
        return self.zero


def sensor_bus():
    import gi
    gi.require_version('Gio', '2.0')
    from gi.repository import Gio, GLib
    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)

    def call(method, value):
        args = GLib.Variant('(b)' if method == 'SetAutoBrightness' else '(s)', (value,))
        result = bus.call_sync('org.ztos.ial', '/org/ztos/ial/Sensors',
                              'org.ztos.ial.Sensors1', method, args, None,
                              Gio.DBusCallFlags.NONE, 1500, None)
        return result.unpack()[0] if method == 'Read' else None
    return call


def create_window(app, smoke=False):
    from PySide6.QtCore import QSettings, QThread, QTimer, Qt, Signal
    from PySide6.QtGui import QColor, QPainter, QPen
    from PySide6.QtWidgets import (QCheckBox, QFrame, QHBoxLayout, QLabel,
        QPushButton, QScrollArea, QVBoxLayout, QWidget)

    class Reader(QThread):
        sample = Signal(str, object)
        failed = Signal(str, str)
        controlled = Signal(bool, bool)

        def __init__(self, parent):
            super().__init__(parent)
            self.active = True
            self.commands = queue.SimpleQueue()

        def run(self):
            call = None
            slow_at = 0
            while not self.isInterruptionRequested():
                try:
                    if call is None:
                        call = sensor_bus()
                    try:
                        desired = self.commands.get_nowait()
                    except queue.Empty:
                        pass
                    else:
                        try:
                            call('SetAutoBrightness', desired)
                            self.controlled.emit(desired, True)
                        except Exception as error:
                            self.controlled.emit(desired, False)
                            self.failed.emit('brightness', str(error))
                    if self.active:
                        names = list(SENSORS) if time.monotonic() >= slow_at else ['accelerometer']
                        if len(names) > 1:
                            slow_at = time.monotonic() + 1
                        for name in names:
                            if self.isInterruptionRequested() or not self.active:
                                break
                            try:
                                self.sample.emit(name, values_for(name, call('Read', name)))
                            except Exception as error:
                                self.failed.emit(name, str(error))
                    self.msleep(250)
                except Exception as error:
                    self.failed.emit('sensors', str(error))
                    call = None
                    self.msleep(1000)

    class Bubble(QWidget):
        def __init__(self, parent):
            super().__init__(parent)
            self.tilt = None
            self.setMinimumHeight(160)

        def paintEvent(self, event):
            p = QPainter(self)
            p.setRenderHint(QPainter.Antialiasing)
            radius = min(self.width(), self.height()) * .43
            center = self.rect().center()
            p.setPen(QPen(QColor('#555555'), 1.5))
            p.drawEllipse(center, radius, radius)
            p.drawEllipse(center, radius * .22, radius * .22)
            p.drawLine(int(center.x() - radius), center.y(), int(center.x() + radius), center.y())
            p.drawLine(center.x(), int(center.y() - radius), center.x(), int(center.y() + radius))
            if self.tilt is not None:
                x, y = (max(-1., min(1., v / 20)) for v in self.tilt)
                length = math.hypot(x, y)
                if length > 1:
                    x, y = x / length, y / length
                p.setPen(Qt.NoPen)
                p.setBrush(QColor('#6ccf7c' if max(abs(v) for v in self.tilt) < .5 else '#33b5e5'))
                p.drawEllipse(int(center.x() + x * radius * .78 - 10),
                              int(center.y() + y * radius * .78 - 10), 20, 20)

    class Panel(QWidget):
        def __init__(self):
            super().__init__()
            self.setWindowTitle('Note9 Sensors')
            self.resize(360, 672)
            self.level = Level()
            self.frozen = False
            self.received = {}
            self.updated = {}
            self.notice_until = 0
            self.settings = None if smoke else QSettings('Zerone', 'Note9Sensors')
            if self.settings:
                try:
                    saved = tuple(float(self.settings.value(k, 0)) for k in ('zero_x', 'zero_y'))
                    if all(math.isfinite(v) and abs(v) <= 90 for v in saved):
                        self.level.zero = saved
                except (TypeError, ValueError):
                    pass
            outer = QVBoxLayout(self)
            title = QLabel('note9 sensors')
            title.setStyleSheet('font-size:30px;font-weight:300;')
            outer.addWidget(title)
            scroll = QScrollArea()
            scroll.setWidgetResizable(True)
            scroll.setFrameShape(QFrame.NoFrame)
            body = QWidget()
            content = QVBoxLayout(body)
            content.setContentsMargins(0, 0, 0, 0)
            self.bubble = Bubble(body)
            content.addWidget(self.bubble)
            self.angles = QLabel('Waiting for motion sensor…')
            self.angles.setAlignment(Qt.AlignCenter)
            content.addWidget(self.angles)
            row = QHBoxLayout()
            self.zero = QPushButton('Set level zero')
            self.zero.clicked.connect(self.set_zero)
            reset = QPushButton('Reset zero')
            reset.clicked.connect(self.reset_zero)
            row.addWidget(self.zero); row.addWidget(reset)
            content.addLayout(row)
            hint = QLabel('Relative level • set zero on a still surface')
            hint.setWordWrap(True)
            hint.setStyleSheet('color:#aaaaaa;font-size:13px;')
            content.addWidget(hint)
            self.labels = {}
            for name in ('light', 'proximity-near', 'gyroscope-raw', 'pressure-raw'):
                label = QLabel('Waiting for ' + name + '…')
                label.setWordWrap(True)
                content.addWidget(label)
                self.labels[name] = label
            self.auto = QCheckBox('Automatic software dimming')
            self.auto.setChecked('auto=on' in self.sensor_status())
            self.auto.clicked.connect(self.set_auto)
            content.addWidget(self.auto)
            self.pause = QPushButton('Pause readings')
            self.pause.clicked.connect(self.toggle_pause)
            content.addWidget(self.pause)
            self.status = QLabel('Connecting to OSIAL…')
            self.status.setWordWrap(True)
            content.addWidget(self.status)
            content.addStretch()
            scroll.setWidget(body); outer.addWidget(scroll)
            self.reader = Reader(self)
            self.reader.sample.connect(self.sample)
            self.reader.failed.connect(self.failed)
            self.reader.controlled.connect(self.auto_done)
            app.applicationStateChanged.connect(self.active_changed)
            self.timer = QTimer(self)
            self.timer.timeout.connect(self.refresh)
            self.timer.start(500)
            self.reader.start()

        @staticmethod
        def sensor_status():
            try:
                return Path('/run/ztoscsf-sensors/status').read_text()
            except OSError:
                return ''

        def active_changed(self, state):
            self.reader.active = not self.frozen and (smoke or state == Qt.ApplicationActive)
            self.refresh()

        def sample(self, name, values):
            if self.frozen:
                return
            self.received[name] = values
            self.updated[name] = time.monotonic()
            if name == 'accelerometer':
                try:
                    self.level.add(values, self.updated[name])
                except ValueError as error:
                    self.notice(str(error))
            elif name == 'light':
                self.labels[name].setText(f'Light  {values[0]:g} lux')
            elif name == 'proximity-near':
                self.labels[name].setText('Proximity  ' + ('Near' if values[0] else 'Far'))
            else:
                label = 'Gyroscope' if name == 'gyroscope-raw' else 'Pressure'
                self.labels[name].setText(label + ' raw  ' + ', '.join(f'{v:g}' for v in values))
            self.refresh()

        def failed(self, name, error):
            if name in self.labels:
                self.labels[name].setText(name + ' unavailable')
            self.notice('Sensor unavailable. Check OSIAL / Devices and Services.'
                        if name != 'brightness' else 'Could not change automatic dimming.')

        def notice(self, text):
            self.notice_until = time.monotonic() + 4
            self.status.setText(text)

        def refresh(self):
            now = time.monotonic()
            try:
                tilt = self.level.tilt(self.level.samples[-1][0] if self.frozen and self.level.samples else now)
            except ValueError:
                tilt = None
            self.bubble.tilt = tilt if self.reader.active or self.frozen else None
            self.bubble.update()
            self.zero.setEnabled(bool(tilt is not None and self.reader.active))
            self.angles.setText(f'X {tilt[0]:+.1f}°    Y {tilt[1]:+.1f}°' if tilt is not None
                                else 'Waiting for a fresh motion reading…')
            for name, label in self.labels.items():
                if name in self.updated and now - self.updated[name] > 3 and not self.frozen:
                    label.setText(name + ' • no fresh reading')
            if self.frozen:
                self.status.setText('Paused • values are a snapshot')
            elif now < self.notice_until:
                pass
            elif not self.reader.active:
                self.status.setText('Readings stop while this app is in the background')
            elif tilt is not None:
                self.status.setText('Live • gyro and pressure values are unscaled')

        def save_zero(self):
            if self.settings:
                for key, value in zip(('zero_x', 'zero_y'), self.level.zero):
                    self.settings.setValue(key, value)

        def set_zero(self):
            try:
                self.level.calibrate(time.monotonic())
                self.save_zero(); self.refresh(); self.notice('Level zero saved')
            except ValueError as error:
                self.notice(str(error))

        def reset_zero(self):
            self.level.zero = (0., 0.)
            self.save_zero(); self.refresh()

        def toggle_pause(self):
            self.frozen = not self.frozen
            self.pause.setText('Resume readings' if self.frozen else 'Pause readings')
            self.active_changed(app.applicationState())

        def set_auto(self, desired):
            self.auto.setEnabled(False)
            self.reader.commands.put(desired)

        def auto_done(self, desired, success):
            self.auto.setChecked(desired if success else not desired)
            self.auto.setEnabled(True)

        def closeEvent(self, event):
            self.timer.stop()
            self.reader.requestInterruption()
            # One D-Bus request is bounded to 1.5 seconds, then the loop exits.
            if not self.reader.wait(3000):
                event.ignore()
                QTimer.singleShot(500, self.close)
                return
            event.accept()

    return Panel()


def main():
    if '--live-check' in sys.argv:
        call = sensor_bus()
        print(json.dumps({name: values_for(name, call('Read', name)) for name in SENSORS}))
        return
    from PySide6.QtCore import QTimer
    from PySide6.QtWidgets import QApplication
    app = QApplication(sys.argv)
    app.setDesktopFileName('com.zerone.crownsensors')
    app.setStyleSheet('QWidget {background:#101010;color:white;font-size:16px;} '
                     'QPushButton {background:#242424;border:1px solid #555;padding:10px;font-size:14px;} '
                     'QPushButton:pressed {background:#007aaf;} QPushButton:disabled {color:#777;} '
                     'QCheckBox {padding:10px 0;} QCheckBox::indicator {width:26px;height:26px;}')
    smoke = '--smoke' in sys.argv
    win = create_window(app, smoke)
    win.show()
    if smoke:
        def check():
            try:
                assert set(win.received) == set(SENSORS), sorted(win.received)
                win.level.calibrate(time.monotonic())
                win.refresh()
                assert win.grab().save(sys.argv[sys.argv.index('--smoke') + 1])
                print('CROWN_SENSOR_PANEL_LIVE_SMOKE_OK', json.dumps(win.received), flush=True)
            except Exception as error:
                print('CROWN_SENSOR_PANEL_SMOKE_FAILED', str(error), file=sys.stderr, flush=True)
                app.exit(1)
            finally:
                win.close()
        QTimer.singleShot(4500, check)
    sys.exit(app.exec())


if __name__ == '__main__':
    main()
