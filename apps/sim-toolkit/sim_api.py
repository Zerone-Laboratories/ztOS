"""Ordinary-user client. No stored credentials and no automatic PIN attempts."""
import os
from pathlib import Path
import stat
import re

STATUS = Path('/run/ztoscorenetworking/status')
CONTROL = '/run/ztoscorenetworking.ctl'
APN_FILE = Path('/etc/ztoscorenetworking/apn')
APNS_FILE = Path('/usr/share/ztoscorenetworking/apns')
FIELDS = {'sim','operator','registered','registered_cs','registered_ps','registered_eps',
          'tech','bars','airplane','data','data_on','apn','apn_network','apn_source','call',
          'pin_interface','pin_settings','pin_pending','pin_result','pin_enabled',
          'pin_operation','pin_request','signal_rssi','signal_ber','cell_area','cell_id',
          'cell_domain','cell_updated_ms','daemon_pid'}

def daemon_alive(pid):
    try:
        return pid.isdecimal() and (Path('/proc')/pid/'comm').read_text().strip() == 'ztoscorenetworkingd'[:15]
    except OSError:
        return False


def status():
    try:
        if STATUS.stat().st_size > 16384: return {}
        values = {k:v[:256] for line in STATUS.read_text().splitlines() if '=' in line
                  for k,v in [line.split('=',1)] if k in FIELDS}
        pid = values.get('daemon_pid')
        if pid and not daemon_alive(pid): return {}
        return values
    except OSError:
        return {}

def write_control(command):
    fd = os.open(CONTROL, os.O_WRONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if not stat.S_ISFIFO(info.st_mode) or info.st_uid != 0:
            raise RuntimeError('Serviciul SIM nu este disponibil.')
        data = (command+'\n').encode('ascii')
        if os.write(fd,data) != len(data): raise RuntimeError('Cererea nu a fost transmisă complet.')
    finally:
        os.close(fd)

def valid_pin(value):
    return 4 <= len(value) <= 8 and all(c in '0123456789' for c in value)

def request(operation, current_pin, new_pin=''):
    if not valid_pin(current_pin) or operation=='change' and not valid_pin(new_pin):
        raise ValueError('PIN-ul trebuie să conțină 4–8 cifre.')
    current = status()
    required = 'pin' if operation=='unlock' else 'ready'
    if current.get('sim') != required or current.get('pin_interface') != '1':
        raise RuntimeError('Starea SIM s-a schimbat. Verifică mai întâi cartela.')
    if current.get('pin_pending')=='1': raise RuntimeError('O operație SIM este deja în curs.')
    if current.get('call') != 'idle': raise RuntimeError('Încheie apelul înainte de a modifica securitatea SIM.')
    commands={'unlock':'pin ','enable':'pin-lock on ','disable':'pin-lock off ','change':'pin-change '}
    if operation not in commands: raise ValueError('Operație SIM necunoscută.')
    if operation!='unlock' and current.get('pin_settings')!='1':
        raise RuntimeError('Serviciul nu oferă încă administrarea PIN-ului.')
    baseline=int(current.get('pin_request','0'))
    write_control(commands[operation]+current_pin+(' '+new_pin if operation=='change' else ''))
    return baseline


def action(command):
    current = status()
    if not current:
        raise RuntimeError('Serviciul modemului nu este disponibil.')
    if command not in ('pin-settings', 'data on', 'data off', 'airplane on', 'airplane off', 'register'):
        raise ValueError('Operație SIM necunoscută.')
    if current.get('call', 'idle') != 'idle' and command != 'pin-settings':
        raise RuntimeError('Încheie apelul înainte de a modifica rețeaua.')
    if command in ('pin-settings', 'register') and current.get('sim') != 'ready':
        raise RuntimeError('Deblochează mai întâi cartela SIM.')
    if command == 'register' and (current.get('data') == '1' or current.get('airplane') == '1'):
        raise RuntimeError('Oprește datele mobile și modul avion înainte de reînregistrare.')
    write_control(command)


def apn_profiles(network=''):
    """Use the installed carrier list; no guessed or downloaded APNs."""
    profiles = []
    if not re.fullmatch(r'\d{5,6}', network):
        return profiles
    try:
        if APNS_FILE.stat().st_size > 256000:
            return profiles
        for line in APNS_FILE.read_text().splitlines():
            fields = line.split()
            if len(fields) != 2 or not re.fullmatch(r'\d{5,6}', fields[0]):
                continue
            if network and not fields[0].startswith(network[:3]):
                continue
            if re.fullmatch(r'[A-Za-z0-9._-]{1,101}', fields[1]):
                profiles.append((fields[0], fields[1]))
    except OSError:
        pass
    return list(dict.fromkeys(profiles))


def apn_settings():
    try:
        if APN_FILE.stat().st_size > 4096:
            return {}
        values = {key.strip(): value.strip() for line in APN_FILE.read_text().splitlines()
                if '=' in line and not line.lstrip().startswith('#')
                for key, value in [line.split('=', 1)] if key.strip() in ('apn', 'user', 'password', 'auth', 'network')}
        network = status().get('apn_network', '')
        if values.get('network') and network and values['network'] != network:
            return {}
        return values
    except OSError:
        return {}


def save_apn(apn='', user='', password='', auth='none'):
    current = status()
    if current.get('sim') != 'ready' or current.get('call') != 'idle':
        raise RuntimeError('APN-ul poate fi schimbat numai cu SIM deblocat și fără apel activ.')
    if apn and not re.fullmatch(r'[A-Za-z0-9._-]{1,101}', apn):
        raise ValueError('APN invalid: folosește litere, cifre, punct, cratimă sau underscore.')
    if auth not in ('none', 'pap', 'chap'):
        raise ValueError('Autentificare APN invalidă.')
    for value in (user, password):
        if len(value) > 32 or any(ord(c) < 32 or ord(c) > 126 or c in '"\\' for c in value):
            raise ValueError('Datele de autentificare APN conțin caractere neacceptate.')
    network = current.get('apn_network', '')
    if apn and not re.fullmatch(r'\d{5,6}', network):
        raise RuntimeError('Așteaptă identificarea operatorului înainte de a salva un APN manual.')
    if not apn:
        user = password = network = ''
        auth = 'none'
    data = (f'# SIM Toolkit: manual profile applies only to this SIM network\napn = {apn}\n'
            f'user = {user}\npassword = {password}\nauth = {auth}\nnetwork = {network}\nprofile = {0 if apn else 1}\n').encode()
    fd = os.open(APN_FILE, os.O_WRONLY | os.O_NOFOLLOW)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != 0 or info.st_nlink != 1:
            raise RuntimeError('Fișierul APN al sistemului nu este disponibil.')
        os.ftruncate(fd, 0)
        offset = 0
        while offset < len(data):
            written = os.write(fd, data[offset:])
            if written <= 0:
                raise OSError('APN-ul nu a putut fi scris complet.')
            offset += written
        os.fsync(fd)
    finally:
        os.close(fd)
    write_control('apn')
