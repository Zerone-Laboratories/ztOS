#!/usr/bin/env python3
"""Package/extract an explicit Crown BOOT build allowlist, for private CI only."""
import argparse
import gzip
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import tarfile

REPO = Path(__file__).resolve().parents[2]
LIMITS = {'reference.img': 96 * 1024**2, 'stock.dtb': 2 * 1024**2,
          'firmware/bcm4361B2_semco.hcd': 2 * 1024**2,
          'firmware/bcmdhd_sta.bin_b2': 4 * 1024**2,
          'firmware/bcmdhd_clm.blob': 1024**2,
          'firmware/nvram.txt_r02b_b2': 128 * 1024}


def sha(data):
    return hashlib.sha256(data).hexdigest()


def validate(payload):
    if set(payload) != set(LIMITS):
        raise ValueError('unexpected or missing private build input')
    for name, data in payload.items():
        if not 0 < len(data) <= LIMITS[name]:
            raise ValueError('invalid input size: ' + name)
    if payload['reference.img'][:8] != b'ANDROID!':
        raise ValueError('reference must be an Android boot container')
    spec = importlib.util.spec_from_file_location('crown_verify', REPO / 'scripts/verify-crownlte.py')
    verify = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(verify)
    board = verify.fdt(payload['stock.dtb'])
    if b'Crown' not in board['/'].get('model', b'') or sum(x[2] for x in verify.memory(board)) <= 5 * 1024**3:
        raise ValueError('expected the verified 6 GB Crown board')
    expected = {
        'bcm4361B2_semco.hcd': '11f8161603ad77228b3f6f7c85427d09bc0f0c19518687181e8717590bf426ea',
        'bcmdhd_sta.bin_b2': 'e3c66440a4a6c3d30918f922c20ccd0fbecaa1aaa0460b4458b48e202473f452',
        'bcmdhd_clm.blob': '1c1477864b0858bd0ad8700a766318c2f7220e4766dba0e8ee15d8bf13435356',
        'nvram.txt_r02b_b2': '68cb903937a5c2af055bee36141047df9cf5e7d79a23a24a0677e2faf85ccba2'}
    for name, digest in expected.items():
        if sha(payload['firmware/' + name]) != digest:
            raise ValueError('firmware differs from the verified Crown input: ' + name)


def unpack(archive, destination):
    if destination.exists():
        raise ValueError('input destination already exists')
    with tarfile.open(archive, 'r:gz') as source:
        members = source.getmembers()
        allowed = set(LIMITS) | {'manifest.json'}
        if len(members) != len(allowed) or {m.name for m in members} != allowed:
            raise ValueError('archive contains duplicate, missing or unapproved files')
        payload = {}
        for member in members:
            if not member.isfile() or not 0 < member.size <= LIMITS.get(member.name, 65536):
                raise ValueError('links, directories or oversized inputs are not accepted')
            payload[member.name] = source.extractfile(member).read()
    manifest = json.loads(payload.pop('manifest.json'))
    if manifest.get('private_only') is not True or manifest.get('files') != {n: sha(d) for n, d in payload.items()}:
        raise ValueError('private input checksum manifest mismatch')
    validate(payload)
    destination.mkdir(mode=0o700, parents=True)
    for name, data in payload.items():
        path = destination / name
        path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        with path.open('xb') as stream:
            path.chmod(0o600)
            stream.write(data)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='command', required=True)
    pack = commands.add_parser('pack')
    pack.add_argument('--reference', type=Path, required=True)
    pack.add_argument('--stock-dtb', type=Path, required=True)
    pack.add_argument('--firmware', type=Path, required=True)
    pack.add_argument('--output', type=Path, required=True)
    extract = commands.add_parser('unpack')
    extract.add_argument('--archive', type=Path, required=True)
    extract.add_argument('--destination', type=Path, required=True)
    args = parser.parse_args()
    if args.command == 'unpack':
        unpack(args.archive, args.destination)
    else:
        payload = {'reference.img': args.reference.read_bytes(), 'stock.dtb': args.stock_dtb.read_bytes()}
        payload.update({name: (args.firmware / Path(name).name).read_bytes() for name in LIMITS if name.startswith('firmware/')})
        validate(payload)
        manifest = {'device': 'crownlte', 'private_only': True, 'files': {n: sha(d) for n, d in payload.items()}}
        payload['manifest.json'] = (json.dumps(manifest, indent=2) + '\n').encode()
        with args.output.open('xb') as stream, gzip.GzipFile(fileobj=stream, mode='wb', mtime=0) as compressed, tarfile.open(fileobj=compressed, mode='w') as archive:
            for name, data in sorted(payload.items()):
                member = tarfile.TarInfo(name)
                member.size, member.mode = len(data), 0o600
                archive.addfile(member, io.BytesIO(data))
    print('Private Crown build inputs validated; no EFS, calibration or account files included')


if __name__ == '__main__':
    main()
