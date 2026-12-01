#!/usr/bin/python3
"""Read-only S3NRN82 tag reader and NFC Tags UI. No firmware/tag writes.

NCI framing and structures: Linux v7.1 include/net/nfc/nci.h and net/nfc/nci/.
Only Type 2 READ and Type 4 SELECT/READ BINARY are sent to tags. Results stay
in RAM, belong to their D-Bus caller and are cleared on the next scan.
"""
from collections import deque
import json
import os
from pathlib import Path
import threading
import time

NAME = 'org.ztos.CrownNFC'
IFACE = NAME + '1'
OBJECT = '/org/ztos/CrownNFC'
LIMIT = 4096


def shell_state(value):
    # Contains no tag data. Readable by the graphical session, writable by root.
    directory = Path('/run/crown-nfc')
    directory.mkdir(mode=0o755, exist_ok=True)
    temporary = directory / 'status.new'
    temporary.write_text(value + '\n'); temporary.chmod(0o644)
    os.replace(temporary, directory / 'status')


def ndef_records(data):
    records, pos, ended = [], 0, False
    while pos < len(data):
        if ended or len(records) >= 32 or pos + 2 > len(data):
            raise ValueError('Malformed NDEF message')
        flags, type_len = data[pos:pos + 2]; pos += 2
        if bool(flags & 0x80) != (not records) or flags & 0x20 or flags & 7 >= 6:
            raise ValueError('Unsupported NDEF record framing')
        width = 1 if flags & 0x10 else 4
        if pos + width > len(data):
            raise ValueError('Truncated NDEF length')
        size = int.from_bytes(data[pos:pos + width], 'big'); pos += width
        id_len = 0
        if flags & 8:
            if pos == len(data):
                raise ValueError('Truncated NDEF identifier')
            id_len = data[pos]; pos += 1
        if size > LIMIT or pos + type_len + id_len + size > len(data):
            raise ValueError('Truncated or oversized NDEF payload')
        kind = data[pos:pos + type_len]; pos += type_len + id_len
        payload = data[pos:pos + size]; pos += size
        if flags & 7 == 0 and (type_len or id_len or size):
            raise ValueError('Invalid empty NDEF record')
        text = payload[:128].hex(' ')
        label = kind.decode('ascii', 'replace') or 'Empty'
        if flags & 7 == 1 and kind == b'T' and payload:
            language = payload[0] & 0x3f
            if 1 + language > len(payload):
                raise ValueError('Truncated NDEF text language')
            text = payload[1 + language:].decode('utf-16' if payload[0] & 0x80 else 'utf-8', 'replace')
            label = 'Text'
        elif flags & 7 == 1 and kind == b'U' and payload:
            prefixes = ('', 'http://www.', 'https://www.', 'http://', 'https://',
                        'tel:', 'mailto:', 'ftp://anonymous:anonymous@', 'ftp://ftp.',
                        'ftps://', 'sftp://', 'smb://', 'nfs://', 'ftp://', 'dav://',
                        'news:', 'telnet://', 'imap:', 'rtsp://', 'urn:', 'pop:',
                        'sip:', 'sips:', 'tftp:', 'btspp://', 'btl2cap://', 'btgoep://',
                        'tcpobex://', 'irdaobex://', 'file://', 'urn:epc:id:',
                        'urn:epc:tag:', 'urn:epc:pat:', 'urn:epc:raw:', 'urn:epc:', 'urn:nfc:')
            if payload[0] >= len(prefixes):
                raise ValueError('Unknown NDEF URI prefix')
            label = 'URI'; text = prefixes[payload[0]] + payload[1:].decode('utf-8', 'replace')
        records.append({'type': label, 'text': text})
        ended = bool(flags & 0x40)
    if records and not ended:
        raise ValueError('Missing NDEF message end')
    return records


def type2_ndef(memory):
    pos = 0
    while pos < len(memory):
        kind = memory[pos]; pos += 1
        if kind == 0xfe:
            return b''
        if kind == 0:
            continue
        if pos == len(memory):
            raise ValueError('Truncated tag TLV')
        length = memory[pos]; pos += 1
        if length == 255:
            if pos + 2 > len(memory):
                raise ValueError('Truncated tag TLV length')
            length = int.from_bytes(memory[pos:pos + 2], 'big'); pos += 2
        if pos + length > len(memory):
            raise ValueError('Truncated tag TLV value')
        if kind == 3:
            return memory[pos:pos + length]
        pos += length
    return b''


class NCI:
    def __init__(self, cancel, seconds):
        self.cancel = cancel
        self.deadline = time.monotonic() + seconds
        self.pending = deque()
        self.credits = 0
        self.max_payload = 0
        self.fd = -1

    def __enter__(self):
        import fcntl
        import select
        self.fd = os.open('/dev/crown_nfc', os.O_RDWR | os.O_NONBLOCK)
        self.poll = select.poll(); self.poll.register(self.fd, select.POLLIN)
        try:
            fcntl.ioctl(self.fd, 0x4e01, 1)
        except BaseException:
            os.close(self.fd); self.fd = -1
            raise
        return self

    def __exit__(self, *exc):
        os.close(self.fd)  # driver restores power/clock/expander on every exit

    def receive(self, seconds=3):
        end = min(self.deadline, time.monotonic() + seconds)
        while time.monotonic() < end:
            if self.cancel.is_set():
                raise InterruptedError('Scan cancelled')
            if not self.poll.poll(max(1, min(250, int((end - time.monotonic()) * 1000)))):
                continue
            try:
                packet = os.read(self.fd, 258)
            except BlockingIOError:
                continue
            if len(packet) < 3 or len(packet) != packet[2] + 3:
                raise ValueError('Malformed NCI packet')
            if packet[:2] == b'\x60\x06':
                p = packet[3:]
                if not p or len(p) != 1 + 2 * p[0]:
                    raise ValueError('Malformed NCI credit notification')
                for i in range(p[0]):
                    if p[1 + 2 * i] == 0 and self.credits != 255:
                        self.credits += p[2 + 2 * i]
                return packet
            if packet[:2] in (b'\x60\x07', b'\x60\x08'):
                raise RuntimeError('NFC transport error ' + packet[3:].hex())
            return packet
        raise TimeoutError('No tag or NFC response before timeout')

    def command(self, gid, oid, payload=b''):
        os.write(self.fd, bytes((0x20 | gid, oid, len(payload))) + payload)
        while True:
            packet = self.receive()
            if packet[:2] == b'\x60\x06':
                continue
            if packet[:2] == bytes((0x40 | gid, oid)):
                if len(packet) < 4 or packet[3] != 0:
                    raise RuntimeError(f'NCI {gid:02x}/{oid:02x} rejected: ' + packet[3:].hex())
                return packet[3:]
            self.pending.append(packet)
            if len(self.pending) > 16:
                raise ValueError('Too many unexpected NCI packets')

    def activate(self):
        # Samsung N7+ startup, hal_nci_send_prop_fw_cfg; original Crown
        # libnfc-sec-vendor.conf specifies AP-direct 26 MHz / value 0x12.
        self.command(15, 0x28, b'\x12')
        reset = self.command(0, 0, b'\0')  # retain controller configuration
        if len(reset) > 1:
            version = reset[1]
        else:
            packet = self.receive()
            if packet[:2] != b'\x60\0' or len(packet) < 6:
                raise ValueError('Missing NCI reset notification')
            version = packet[5]
        self.command(0, 1, b'\0\0' if version & 0x20 else b'')
        self.command(1, 0, bytes.fromhex('02020101040102'))
        self.command(1, 3, bytes.fromhex('0200010101'))  # passive poll A and B
        targets = []
        while True:
            packet = self.pending.popleft() if self.pending else self.receive(30)
            if packet[:2] == b'\x61\x05':
                p = packet[3:]
                if len(p) < 7 or len(p) < 7 + p[6]:
                    raise ValueError('Truncated NFC activation')
                self.protocol = p[2]
                self.interface = p[1]
                self.max_payload, self.credits = p[4:6]
                uid = ''
                tech = p[7:7 + p[6]]
                if p[3] == 0 and len(tech) >= 3:
                    n = tech[2]
                    if n not in (0, 4, 7, 10) or len(tech) < 3 + n:
                        raise ValueError('Invalid NFC-A identifier')
                    uid = tech[3:3 + n].hex(':')
                return {'protocol': {2: 'Type 2', 4: 'Type 4'}.get(p[2], f'Protocol {p[2]}'), 'uid': uid}
            if packet[:2] == b'\x61\x03':
                p = packet[3:]
                if len(p) < 5 or len(p) != p[3] + 5:
                    raise ValueError('Truncated NFC discovery')
                if p[1] in (2, 4):
                    targets.append(p[:2])
                if p[-1] != 2 and targets:
                    target = targets[0]
                    self.command(1, 4, target + bytes((1 if target[1] == 2 else 2,)))

    def exchange(self, payload):
        if not payload or len(payload) > self.max_payload:
            raise ValueError('NFC command exceeds controller packet size')
        while self.credits == 0:
            packet = self.receive()
            if packet[:2] != b'\x60\x06':
                raise RuntimeError('Unexpected packet while waiting for NFC credit')
        os.write(self.fd, bytes((0, 0, len(payload))) + payload)
        if self.credits != 255:
            self.credits -= 1
        data = bytearray()
        while True:
            packet = self.receive()
            if packet[0] & 0xef != 0:
                if packet[:2] == b'\x61\x06':
                    raise RuntimeError('Tag removed')
                continue
            data.extend(packet[3:])
            if len(data) > LIMIT + 256:
                raise ValueError('Oversized NFC response')
            if not packet[0] & 0x10:
                break
        if self.interface == 1:
            if not data or data[-1] != 0:
                raise RuntimeError('NFC frame read failed')
            data = data[:-1]
        return bytes(data)

    def read_type2(self):
        first = self.exchange(b'\x30\0')
        if len(first) != 16 or first[12] != 0xe1:
            raise ValueError('Tag has no Type 2 NDEF capability container')
        size = first[14] * 8
        if not 0 < size <= LIMIT or first[15] >> 4 != 0:
            raise ValueError('NDEF memory is unavailable or access restricted')
        memory = bytearray()
        for offset in range(0, size, 16):
            block = self.exchange(bytes((0x30, 4 + offset // 4)))
            if len(block) != 16:
                raise ValueError('Incomplete Type 2 memory read')
            memory.extend(block)
        return type2_ndef(memory[:size])

    def apdu(self, payload):
        result = self.exchange(payload)
        if len(result) < 2 or result[-2:] != b'\x90\0':
            raise ValueError('Type 4 NDEF operation rejected')
        return result[:-2]

    def read_binary(self, offset, size):
        return self.apdu(bytes((0, 0xb0, offset >> 8, offset & 255, size)))

    def read_type4(self):
        self.apdu(bytes.fromhex('00a4040007d276000085010100'))
        self.apdu(bytes.fromhex('00a4000c02e103'))
        cc = self.read_binary(0, 15)
        if len(cc) != 15 or cc[7:9] != b'\x04\x06' or cc[13] != 0:
            raise ValueError('Unsupported Type 4 NDEF file or access policy')
        capacity = int.from_bytes(cc[11:13], 'big')
        self.apdu(bytes.fromhex('00a4000c02') + cc[9:11])
        nlen = self.read_binary(0, 2)
        if len(nlen) != 2:
            raise ValueError('Truncated Type 4 NDEF length')
        length = int.from_bytes(nlen, 'big')
        if length > LIMIT or length + 2 > capacity:
            raise ValueError('Oversized Type 4 NDEF message')
        chunk = min(128, int.from_bytes(cc[3:5], 'big') - 2, self.max_payload - 2)
        if chunk < 1:
            raise ValueError('Invalid Type 4 read limit')
        data = bytearray()
        while len(data) < length:
            size = min(chunk, length - len(data))
            block = self.read_binary(2 + len(data), size)
            if len(block) != size:
                raise ValueError('Incomplete Type 4 read')
            data.extend(block)
        return bytes(data)


def scan(cancel, seconds=25):
    with NCI(cancel, seconds) as nci:
        result = nci.activate()
        if nci.protocol == 2:
            data = nci.read_type2()
        elif nci.protocol == 4:
            data = nci.read_type4()
        else:
            result['notice'] = 'Tag detected; this protocol is not supported for NDEF reading.'
            data = b''
        result['records'] = ndef_records(data)
        return result


def service():
    import gi
    gi.require_version('Gio', '2.0')
    from gi.repository import Gio, GLib
    if b'samsung,crownlte' not in Path('/proc/device-tree/compatible').read_bytes().split(b'\0'):
        raise SystemExit('Not Crown')
    xml = f'''<node><interface name="{IFACE}">
    <method name="Scan"><arg type="u" direction="in"/><arg type="u" direction="out"/></method>
    <method name="Result"><arg type="u" direction="in"/><arg type="s" direction="out"/></method>
    <method name="Cancel"><arg type="u" direction="in"/></method>
    </interface></node>'''
    state = {'id': 0, 'owner': '', 'result': {}, 'thread': None, 'cancel': threading.Event()}
    lock = threading.Lock()
    def worker(seconds):
        try:
            result = {'state': 'done', 'tag': scan(state['cancel'], seconds)}
        except Exception as e:
            result = {'state': 'error', 'error': str(e)}
        with lock:
            state['result'] = result if state['owner'] else {}
        shell_state('ready')
    def call(bus, sender, path, interface, method, params, invocation):
        value = params.unpack()[0]
        if method == 'Scan':
            if not 1 <= value <= 30:
                invocation.return_dbus_error(IFACE + '.Invalid', 'Scan duration must be 1..30 seconds'); return
            if state['thread'] and state['thread'].is_alive():
                invocation.return_dbus_error(IFACE + '.Busy', 'Another scan is running'); return
            state.update(id=state['id'] + 1, owner=sender, result={'state': 'scanning'}, cancel=threading.Event())
            shell_state('scanning')
            state['thread'] = threading.Thread(target=worker, args=(value,), daemon=True)
            state['thread'].start()
            invocation.return_value(GLib.Variant('(u)', (state['id'],))); return
        if value != state['id'] or sender != state['owner']:
            invocation.return_dbus_error(IFACE + '.Invalid', 'No scan belongs to this caller'); return
        if method == 'Cancel':
            state['cancel'].set(); invocation.return_value(GLib.Variant('()', ())); return
        with lock:
            result = json.dumps(state['result'])
        invocation.return_value(GLib.Variant('(s)', (result,)))
    bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
    def owner_changed(bus, sender, path, interface, signal, params):
        name, old, new = params.unpack()
        if name == state['owner'] and old and not new:
            state['cancel'].set()
            with lock:
                state.update(owner='', result={})
    bus.signal_subscribe('org.freedesktop.DBus', 'org.freedesktop.DBus', 'NameOwnerChanged',
                         '/org/freedesktop/DBus', None, Gio.DBusSignalFlags.NONE, owner_changed)
    bus.register_object(OBJECT, Gio.DBusNodeInfo.new_for_xml(xml).interfaces[0], call, None, None)
    Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.NONE, None, None)
    shell_state('ready')
    GLib.MainLoop().run()


def application():
    from PySide6.QtCore import QThread, Signal, Qt
    from PySide6.QtWidgets import QApplication, QLabel, QPushButton, QTextEdit, QVBoxLayout, QWidget
    class Reader(QThread):
        result = Signal(object)
        def run(self):
            import gi
            gi.require_version('Gio', '2.0')
            from gi.repository import Gio, GLib
            bus = Gio.bus_get_sync(Gio.BusType.SYSTEM, None)
            def invoke(method, signature, value):
                return bus.call_sync(NAME, OBJECT, IFACE, method, GLib.Variant(signature, (value,)),
                                     None, Gio.DBusCallFlags.NONE, 1500, None).unpack()
            ident = None
            try:
                ident = invoke('Scan', '(u)', 25)[0]
                while not self.isInterruptionRequested():
                    result = json.loads(invoke('Result', '(u)', ident)[0])
                    if result['state'] != 'scanning':
                        self.result.emit(result); return
                    self.msleep(250)
            except Exception as e:
                self.result.emit({'state': 'error', 'error': str(e)})
            finally:
                if ident is not None:
                    try: invoke('Cancel', '(u)', ident)
                    except Exception: pass
    class Window(QWidget):
        def __init__(self):
            super().__init__(); self.reader = None
            self.setWindowTitle('NFC Tags'); self.resize(400, 720)
            self.setStyleSheet('QWidget{background:#101010;color:white;font-size:19px} QPushButton{padding:14px;border:2px solid #309dd5} QTextEdit{border:0}')
            layout = QVBoxLayout(self)
            title = QLabel('NFC Tags'); title.setStyleSheet('font-size:35px'); layout.addWidget(title)
            self.status = QLabel('Read an NFC tag. Hold it against the back of the phone.'); self.status.setWordWrap(True); layout.addWidget(self.status)
            self.text = QTextEdit(); self.text.setReadOnly(True); layout.addWidget(self.text)
            self.button = QPushButton('Scan tag'); self.button.clicked.connect(self.start); layout.addWidget(self.button)
            hint = QLabel('Read only · NFC stops after each scan\nTag contents stay in memory. Links are displayed as text.'); hint.setWordWrap(True); layout.addWidget(hint)
        def start(self):
            if self.reader and self.reader.isRunning():
                self.reader.requestInterruption(); return
            self.text.clear(); self.status.setText('Scanning for up to 25 seconds…'); self.button.setText('Cancel scan')
            self.reader = Reader(self); self.reader.result.connect(self.show_result)
            self.reader.finished.connect(lambda: self.button.setText('Scan tag')); self.reader.start()
        def show_result(self, result):
            if result['state'] == 'error':
                self.status.setText(result['error']); return
            tag = result['tag']; self.status.setText(tag['protocol'] + ' tag detected')
            lines = ['UID: ' + tag['uid']] if tag['uid'] else []
            for record in tag['records']:
                lines.extend((record['type'], record['text'], ''))
            if not tag['records']:
                lines.append(tag.get('notice', 'No NDEF records found.'))
            self.text.setPlainText('\n'.join(lines))
        def closeEvent(self, event):
            if self.reader and self.reader.isRunning():
                self.reader.requestInterruption()
                if not self.reader.wait(2200):
                    event.ignore(); return
            event.accept()
    app = QApplication([]); app.setApplicationName('NFC Tags')
    window = Window(); window.show(); return app.exec()


if __name__ == '__main__':
    import sys
    if sys.argv[1:] == ['--service']:
        service()
    elif not sys.argv[1:]:
        raise SystemExit(application())
    else:
        raise SystemExit('Usage: crown-nfc [--service]')
