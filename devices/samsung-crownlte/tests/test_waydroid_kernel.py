"""A produced BOOT must retain the complete resolved Android kernel contract."""
import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).parents[3]
spec = importlib.util.spec_from_file_location('waydroid_kernel', ROOT / 'scripts/verify-crownlte-waydroid.py')
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)
REQUIRED = (ROOT / 'kernel/crownlte-waydroid.config').read_text()


class AndroidKernelContract(unittest.TestCase):
    def test_resolved_configuration_accepts_unrelated_flags(self):
        module.verify('# Generated configuration\nCONFIG_EXYNOS=y\n' + REQUIRED, REQUIRED)

    def test_module_binder_is_rejected_for_builtin_only_kernel(self):
        with self.assertRaisesRegex(ValueError, 'ANDROID_BINDER_IPC'):
            module.verify(REQUIRED.replace('CONFIG_ANDROID_BINDER_IPC=y', 'CONFIG_ANDROID_BINDER_IPC=m'), REQUIRED)

    def test_missing_network_dependency_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'CONFIG_BRIDGE:'):
            module.verify(REQUIRED.replace('CONFIG_BRIDGE=y', '# CONFIG_BRIDGE is not set'), REQUIRED)

    def test_wrong_binder_device_set_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'ANDROID_BINDER_DEVICES'):
            module.verify(REQUIRED.replace('"binder,hwbinder,vndbinder"', '"binder"'), REQUIRED)

    def test_native_32bit_vendor_service_support_is_required(self):
        with self.assertRaisesRegex(ValueError, 'CONFIG_COMPAT:'):
            module.verify(REQUIRED.replace('CONFIG_COMPAT=y', '# CONFIG_COMPAT is not set'), REQUIRED)


if __name__ == '__main__':
    unittest.main()
