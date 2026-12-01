"""Private CI input extraction must never write unapproved archive paths."""
import importlib.util
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('ci_inputs', Path(__file__).parents[3] / 'scripts/ci/crown-boot-inputs.py')
inputs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(inputs)


class InputArchiveTests(unittest.TestCase):
    def reject(self, change):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            archive = root / 'inputs.tar.gz'
            payload = {name: b'x' for name in inputs.LIMITS}
            payload['manifest.json'] = json.dumps({'private_only': True, 'files': {}}).encode()
            with tarfile.open(archive, 'w:gz') as tar:
                for name, data in payload.items():
                    member = tarfile.TarInfo(name)
                    member.size = len(data)
                    change(member)
                    tar.addfile(member, io.BytesIO(data) if member.isfile() else None)
            destination = root / 'output'
            with self.assertRaises(ValueError):
                inputs.unpack(archive, destination)
            self.assertFalse(destination.exists())
            self.assertFalse((root / 'escaped').exists())

    def test_path_traversal_rejected(self):
        def change(member):
            if member.name == 'reference.img':
                member.name = '../escaped'
        self.reject(change)

    def test_symlink_rejected(self):
        def change(member):
            if member.name == 'stock.dtb':
                member.type, member.linkname, member.size = tarfile.SYMTYPE, '../escaped', 0
        self.reject(change)

    def test_duplicate_entry_rejected(self):
        def change(member):
            if member.name == 'stock.dtb':
                member.name = 'reference.img'
        self.reject(change)

    def test_manifest_mismatch_rejected(self):
        self.reject(lambda member: None)


if __name__ == '__main__':
    unittest.main()
