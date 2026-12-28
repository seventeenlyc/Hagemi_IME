#!/usr/bin/env python3
"""Unit tests for scripts/preview_dependency_audit.py (pure Python stdlib unittest)."""

from __future__ import annotations

import json
import random
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT_DIR = Path(__file__).resolve().parents[1]
SCRIPTS_DIR = ROOT_DIR / "scripts"
sys.path.insert(0, str(SCRIPTS_DIR))

import preview_dependency_audit as audit  # noqa: E402


class PreviewDependencyAuditTests(unittest.TestCase):
    def test_valid_x86_and_x64_manifest_passes(self) -> None:
        manifest = {
            "assets": [
                {
                    "path": "bin/x64/hagemi_core.dll",
                    "arch": "x64",
                    "imports": ["kernel32.dll", "user32.dll"],
                    "delay_imports": ["winhttp.dll"],
                },
                {
                    "path": "bin/x64/hagemi_ime.dll",
                    "arch": "x64",
                    "imports": ["hagemi_core.dll", "api-ms-win-crt-runtime-l1-1-0.dll"],
                    "delay_imports": [],
                },
                {
                    "path": "bin/x86/hagemi_core.dll",
                    "arch": "x86",
                    "imports": ["KERNEL32.DLL"],
                    "delay_imports": [],
                },
                {
                    "path": "bin/x86/hagemi_ime.dll",
                    "arch": "x86",
                    "imports": ["HAGEMI_CORE.DLL"],
                    "delay_imports": [],
                },
            ]
        }
        report = audit.audit_manifest(manifest)
        self.assertEqual(report["status"], "pass")
        self.assertEqual(report["finding_count"], 0)
        self.assertEqual(report["asset_count"], 4)

    def test_actual_windows_system_imports_exact_names_and_no_shadowing(self) -> None:
        names = [
            "api-ms-win-shcore-scaling-l1-1-1.dll", "d2d1.dll", "d3d11.dll",
            "dbghelp.dll", "dcomp.dll", "dwrite.dll", "dxgi.dll", "msimg32.dll", "wininet.dll",
        ]
        for arch in ("x86", "x64"):
            with self.subTest(arch=arch):
                app = {"path": arch + "/app.dll", "arch": arch,
                       "imports": names[:5], "delay_imports": names[5:]}
                self.assertEqual(audit.audit_manifest({"assets": [app]})["status"], "pass")
                shadows = [{"path": arch + "/" + name, "arch": arch} for name in names + ["shcore.dll"]]
                result = audit.audit_manifest({"assets": [app] + shadows})
                self.assertEqual(sum(f["code"] == "SYSTEM_NAME_COLLISION" for f in result["findings"]), 10)
                host_only = dict(app, imports=["shcore.dll"], delay_imports=[])
                self.assertEqual(audit.audit_manifest({"assets": [host_only]})["status"], "fail")
                invalid = dict(app, imports=["api-ms-win-shcore-scaling-l1-1-9.dll", "d2d2.dll"])
                result = audit.audit_manifest({"assets": [invalid]})
                self.assertEqual(sum(f["code"] == "MISSING_DEPENDENCY" for f in result["findings"]), 2)

    def test_cross_arch_import_rejected(self) -> None:
        manifest = {
            "assets": [
                {"path": "x64/only64.dll", "arch": "x64", "imports": ["kernel32.dll"]},
                {"path": "x86/app32.dll", "arch": "x86", "imports": ["only64.dll"]},
            ]
        }
        report = audit.audit_manifest(manifest)
        self.assertEqual(report["status"], "fail")
        codes = [f["code"] for f in report["findings"]]
        self.assertIn("CROSS_ARCH_IMPORT", codes)

    def test_missing_dependency_and_unknown_apiset_rejected(self) -> None:
        manifest = {
            "assets": [
                {
                    "path": "x64/app.dll",
                    "arch": "x64",
                    "imports": ["missing_custom.dll", "api-ms-win-fake-l1-1-0.dll"],
                    "delay_imports": ["also_missing.dll"],
                }
            ]
        }
        report = audit.audit_manifest(manifest)
        self.assertEqual(report["status"], "fail")
        missing = [f for f in report["findings"] if f["code"] == "MISSING_DEPENDENCY"]
        self.assertEqual(len(missing), 3)

    def test_duplicate_assets_case_insensitive_detected(self) -> None:
        manifest = {
            "assets": [
                {"path": "x64/Core.dll", "arch": "x64", "imports": []},
                {"path": "x64/core.dll", "arch": "x64", "imports": []},
                {"path": "x64/alt/CORE.DLL", "arch": "x64", "imports": []},
            ]
        }
        report = audit.audit_manifest(manifest)
        self.assertEqual(report["status"], "fail")
        dups = [f for f in report["findings"] if f["code"] == "DUPLICATE_ASSET"]
        self.assertEqual(len(dups), 2)

    def test_file_conflicts_with_another_assets_parent_directory(self) -> None:
        assets = [
            {"path": "bin/rime.dll", "arch": "x64"},
            {"path": "BIN/RIME.DLL/plugins/helper.dll", "arch": "x86"},
            {"path": "bin/rime.dll.data/other.dll", "arch": "x86"},
        ]
        report = audit.audit_manifest({"assets": assets})
        self.assertEqual(report, audit.audit_manifest({"assets": list(reversed(assets))}))
        self.assertEqual(report["status"], "fail")
        self.assertEqual(
            [(f["code"], f["asset"]) for f in report["findings"]],
            [("PATH_TYPE_CONFLICT", "BIN/RIME.DLL/plugins/helper.dll")],
        )

    def test_illegal_paths_rejected(self) -> None:
        bad_paths = [
            "",
            "/abs/foo.dll",
            "C:/Windows/foo.dll",
            "C:\\Windows\\foo.dll",
            "\\\\server\\share\\foo.dll",
            "x64/../x86/foo.dll",
            "x64\\foo.dll",
            "x64//foo.dll",
            "x64/./foo.dll",
            "x64/bad?.dll",
        ]
        manifest = {"assets": [{"path": p, "arch": "x64", "imports": []} for p in bad_paths]}
        report = audit.audit_manifest(manifest)
        self.assertEqual(report["status"], "fail")
        invalid = [f for f in report["findings"] if f["code"] == "INVALID_PATH"]
        self.assertEqual(len(invalid), len(bad_paths))

    def test_import_and_delay_import_cycles_detected(self) -> None:
        manifest = {
            "assets": [
                {"path": "x64/a.dll", "arch": "x64", "imports": ["b.dll"]},
                {"path": "x64/b.dll", "arch": "x64", "imports": ["a.dll"]},
                {"path": "x86/c.dll", "arch": "x86", "imports": ["d.dll"]},
                {"path": "x86/d.dll", "arch": "x86", "delay_imports": ["c.dll"]},
            ]
        }
        report = audit.audit_manifest(manifest)
        self.assertEqual(report["status"], "fail")
        codes = {f["code"] for f in report["findings"]}
        self.assertIn("IMPORT_CYCLE", codes)
        self.assertIn("DELAY_IMPORT_CYCLE", codes)

    def test_byte_for_byte_determinism_across_reordering(self) -> None:
        a = {"path": "x64/a.dll", "arch": "x64", "imports": ["b.dll", "missing_z.dll"]}
        b = {"path": "x64/b.dll", "arch": "x64", "imports": ["a.dll"], "delay_imports": ["missing_a.dll"]}
        out1 = audit.format_report_json(audit.audit_manifest({"assets": [a, b]}))
        out2 = audit.format_report_json(audit.audit_manifest({"assets": [b, a]}))
        self.assertEqual(out1, out2)

    def test_invalid_schema_and_empty_manifest(self) -> None:
        for manifest in ({}, {"assets": []}, {"assets": [{"path": "a.dll", "arch": []}]},
                         {"assets": [{"path": "a.dll", "arch": "x64", "imports": [1]}]},
                         {"assets": [{"path": "a.dll", "arch": "x64", "unexpected": 1}]}):
            with self.subTest(manifest=manifest), self.assertRaises(audit.ManifestSchemaError):
                audit.audit_manifest(manifest)

    def test_reserved_paths_and_system_shadow(self) -> None:
        paths = ["x64/CON.dll", "x64/NUL.txt", "x64/com1/sub.dll",
                 "x64/abc. /sub.dll", "x64/\ud800.dll", "x64/abc\n.dll"]
        records = [{"path": p, "arch": "x64"} for p in paths]
        records += [{"path": "x64/kernel32.dll", "arch": "x64"},
                    {"path": "x64/a.dll", "arch": "x64",
                     "imports": ["kernel32.dll", "bad.", "NUL.dll"]}]
        result = audit.audit_manifest({"assets": records})
        self.assertEqual(result["status"], "fail")
        self.assertEqual(sum(f["code"] == "INVALID_PATH" for f in result["findings"]), len(paths))
        self.assertEqual(sum(f["code"] == "INVALID_DEPENDENCY" for f in result["findings"]), 2)
        self.assertTrue(any(f["code"] == "SYSTEM_NAME_COLLISION" for f in result["findings"]))
        for line in audit.format_report_text(result).splitlines()[3:]:
            self.assertTrue(line.startswith("["))

    def test_duplicates_reorder_deterministic(self) -> None:
        records = [{"path": "x64/A.dll", "arch": "x64", "imports": ["missing.dll"]},
                   {"path": "x64/a.dll", "arch": "x64"},
                   {"path": "x64/z/a.dll", "arch": "x64"}]
        expected = audit.audit_manifest({"assets": records})
        rng = random.Random(42)
        for _ in range(30):
            rng.shuffle(records)
            self.assertEqual(audit.audit_manifest({"assets": records}), expected)

    def test_dense_and_long_cycles_are_bounded(self) -> None:
        names = [f"n{i:04}.dll" for i in range(1600)]
        records = [{"path": "x64/" + n, "arch": "x64", "imports": [names[(i+1) % len(names)]]}
                   for i, n in enumerate(names)]
        result = audit.audit_manifest({"assets": records})
        self.assertEqual(result["finding_count"], 1)
        self.assertEqual(result["findings"][0]["code"], "IMPORT_CYCLE")
        names = names[:40]
        dense = [{"path": "x64/" + n, "arch": "x64",
                  "imports": [m for m in names if m != n],
                  "delay_imports": [names[(i+1) % len(names)]]} for i, n in enumerate(names)]
        result = audit.audit_manifest({"assets": dense})
        self.assertEqual({f["code"] for f in result["findings"]},
                         {"IMPORT_CYCLE", "DELAY_IMPORT_CYCLE"})
        self.assertEqual(result["finding_count"], 2)

    def test_random_cycle_witnesses_against_reachability(self) -> None:
        rng = random.Random(71)
        names = [f"n{i}.dll" for i in range(8)]
        for _ in range(150):
            edges = {n: [(m, kind) for m in names for kind in ("import", "delay_import")
                         if rng.random() < 0.09] for n in names}
            def reaches(start, goal, delay_allowed):
                pending = [start]
                seen = set()
                while pending:
                    node = pending.pop()
                    if node == goal:
                        return True
                    if node not in seen:
                        seen.add(node)
                        pending.extend(m for m, kind in edges[node]
                                       if delay_allowed or kind == "import")
                return False
            expected = {kind for src, out in edges.items() for dst, kind in out
                        if reaches(dst, src, kind == "delay_import")}
            witnesses = audit._find_cycles(names, edges)
            self.assertEqual({("delay_import" if delay else "import") for _, delay in witnesses},
                             expected)
            for cycle, delay in witnesses:
                pairs = list(zip(cycle, cycle[1:] + cycle[:1]))
                self.assertEqual(len(set(cycle)), len(cycle))
                if delay:
                    self.assertTrue(any((dst, "delay_import") in edges[src] for src, dst in pairs))
                    self.assertTrue(all(any(d == dst for d, _ in edges[src]) for src, dst in pairs))
                else:
                    self.assertTrue(all((dst, "import") in edges[src] for src, dst in pairs))

    def test_cli_rejects_duplicate_members_and_oversize(self) -> None:
        script = SCRIPTS_DIR / "preview_dependency_audit.py"
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "m.json"
            for payload in ('{"assets": [], "assets": [{"arch":"x64","path":"a.dll"}]}',
                            '{"assets":[{"arch":"x64","arch":"x86","path":"a.dll"}]}',
                            '{"assets":[{"arch":[],"path":"a.dll"}]}',
                            '{"assets":NaN}', " " * (audit.MAX_INPUT_BYTES + 1)):
                p.write_text(payload, encoding="utf-8")
                result = subprocess.run([sys.executable, str(script), str(p)],
                                        capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 2)
                self.assertNotIn("Traceback", result.stderr)

    def test_cli_rejects_every_number_without_conversion(self) -> None:
        script = SCRIPTS_DIR / "preview_dependency_audit.py"
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "numeric.json"
            for token in ("9" * 4301, "1e500", "1", "-1", "1.25", "NaN", "Infinity"):
                p.write_text('{"assets":'+token+'}', encoding="utf-8")
                r = subprocess.run([sys.executable, str(script), str(p)],
                                   capture_output=True, timeout=10)
                self.assertEqual(r.returncode, 2)
                self.assertNotIn(b"Traceback", r.stderr)
                self.assertEqual(r.stdout, b"")

    def test_path_segments_and_explicit_import_name(self) -> None:
        manifest = {"assets": [
            {"path": "x64/ folder/a.dll", "arch": "x64"},
            {"path": "x64/ foo.dll", "arch": "x64"},
            {"path": "x64/a.dll", "arch": "x64",
             "imports": ["KERNEL32", "rime", " Foo.dll", ".dll", "KERNEL32.dll", "kernel32.dll"]}]}
        findings = audit.audit_manifest(manifest)["findings"]
        self.assertEqual(sum(f["code"] == "INVALID_PATH" for f in findings), 2)
        self.assertEqual(sum(f["code"] == "INVALID_DEPENDENCY" for f in findings), 4)
        self.assertEqual(sum(f["code"] == "DUPLICATE_DEPENDENCY" for f in findings), 1)

    def test_cycle_declared_path_and_cli_lf_bytes(self) -> None:
        manifest = {"assets": [
            {"path": "bin/x64/A.dll", "arch": "x64", "imports": ["a.dll"],
             "delay_imports": ["a.dll"]}]}
        report = audit.audit_manifest(manifest)
        self.assertEqual({f["code"] for f in report["findings"]},
                         {"IMPORT_CYCLE", "DELAY_IMPORT_CYCLE"})
        self.assertTrue(all(f["asset"] == "bin/x64/A.dll" for f in report["findings"]))
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "cycle.json"
            p.write_text(json.dumps(manifest), encoding="utf-8")
            for fmt, formatter in (("json", audit.format_report_json),
                                   ("text", audit.format_report_text)):
                actual = subprocess.run([sys.executable, str(SCRIPTS_DIR / "preview_dependency_audit.py"),
                                         str(p), "--format", fmt], capture_output=True, timeout=10)
                self.assertEqual(actual.returncode, 1)
                self.assertEqual(actual.stdout, formatter(report).encode("utf-8"))
                self.assertNotIn(b"\r", actual.stdout)

    def test_oversize_path_and_recursion_schema_error(self) -> None:
        manifest = {"assets": [{"path": "a" * 6000, "arch": "x64"}]}
        result = audit.audit_manifest(manifest)
        f = result["findings"][0]
        self.assertEqual(f["code"], "INVALID_PATH")
        self.assertLess(len(f["asset"]), audit.MAX_PATH + 50)
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "deep.json"
            p.write_text("[" * 4000 + "]" * 4000, encoding="utf-8")
            r = subprocess.run([sys.executable, str(SCRIPTS_DIR / "preview_dependency_audit.py"),
                                str(p)], capture_output=True, timeout=10)
            self.assertEqual(r.returncode, 2)
            self.assertNotIn(b"Traceback", r.stderr)

    def test_cli_exit_codes_and_deterministic_output(self) -> None:
        script = SCRIPTS_DIR / "preview_dependency_audit.py"
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "m.json"
            p.write_text(
                json.dumps(
                    {
                        "assets": [
                            {"path": "x64/ok.dll", "arch": "x64", "imports": ["kernel32.dll"]}
                        ]
                    }
                ),
                encoding="utf-8",
            )
            r_ok = subprocess.run(
                [sys.executable, str(script), str(p), "--format", "json"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_ok.returncode, 0)
            self.assertIn('"status": "pass"', r_ok.stdout)

            p_fail = Path(tmp) / "fail.json"
            p_fail.write_text(
                json.dumps(
                    {
                        "assets": [
                            {"path": "x64/bad.dll", "arch": "x64", "imports": ["unknown.dll"]}
                        ]
                    }
                ),
                encoding="utf-8",
            )
            r_fail1 = subprocess.run(
                [sys.executable, str(script), str(p_fail), "--format", "json"],
                capture_output=True,
                text=True,
                check=False,
            )
            r_fail2 = subprocess.run(
                [sys.executable, str(script), str(p_fail), "--format", "json"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_fail1.returncode, 1)
            self.assertEqual(r_fail1.stdout, r_fail2.stdout)

            p_bad = Path(tmp) / "schema_err.json"
            p_bad.write_text("{not valid json", encoding="utf-8")
            r_err = subprocess.run(
                [sys.executable, str(script), str(p_bad)],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_err.returncode, 2)


if __name__ == "__main__":
    unittest.main()
