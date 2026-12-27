import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from test_installer_package_slice import build_synthetic_pe
import verify_native_msvc_runtime as v


class RuntimeAuditTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = pathlib.Path(self.tmp.name).resolve(strict=True)
        for name in v.PRODUCTION + v.FIXTURE:
            self.write(name)

    def write(self, name, arch="x64", imports=None, delay=None):
        (self.root / name).write_bytes(build_synthetic_pe(
            arch, imports=imports or ["kernel32.dll"], delay_imports=delay or []))

    def test_exact_production_and_fixture_sets(self):
        for fixture in (False, True):
            report = v.audit_components(self.root, fixture)
            self.assertTrue(report["direct_and_delay_msvc_runtime_imports_absent"])
            self.assertFalse(report["loader_closure_verified"])
            self.assertEqual([c["name"] for c in report["components"]],
                             list(v.PRODUCTION + (v.FIXTURE if fixture else ())))
        self.assertTrue(v.dynamic_msvc_import("MSVCP140_1.DLL"))
        self.assertTrue(v.dynamic_msvc_import("vcruntime140_1.dll"))
        self.assertTrue(v.dynamic_msvc_import("msvcp140d.dll"))
        self.assertTrue(v.dynamic_msvc_import("ucrtbased.dll"))
        self.assertFalse(v.dynamic_msvc_import("ucrtbase.dll"))
        self.assertFalse(v.dynamic_msvc_import("api-ms-win-crt-runtime-l1-1-0.dll"))

    def test_dynamic_direct_and_delay_rejected(self):
        for name in v.PRODUCTION:
            self.write(name, imports=["msvcp140.dll"])
            with self.assertRaisesRegex(ValueError, "dynamic MSVC runtime import"):
                v.audit_components(self.root)
            self.write(name, delay=["vcruntime140_1.dll"])
            with self.assertRaisesRegex(ValueError, "dynamic MSVC runtime import"):
                v.audit_components(self.root)
            self.write(name)

    def test_fixture_cannot_pass_with_production_only(self):
        self.write(v.FIXTURE[0], imports=["concrt140.dll"])
        v.audit_components(self.root)
        with self.assertRaisesRegex(ValueError, "dynamic MSVC runtime import"):
            v.audit_components(self.root, fixture=True)

    def test_missing_and_wrong_arch_rejected(self):
        self.write(v.PRODUCTION[0], arch="x86")
        with self.assertRaisesRegex(ValueError, "must be x64"):
            v.audit_components(self.root)
        (self.root / v.PRODUCTION[0]).unlink()
        with self.assertRaises(OSError):
            v.audit_components(self.root)


if __name__ == "__main__":
    unittest.main()
