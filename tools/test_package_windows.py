"""Disc-free tests of the Windows artifact staging and dependency guard."""
import importlib.util
import hashlib
from pathlib import Path
import re
import struct
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    "package_windows", Path(__file__).with_name("package_windows.py"))
package = importlib.util.module_from_spec(spec)
spec.loader.exec_module(package)


class WindowsPackageTest(unittest.TestCase):
    def test_downloads_share_default_room_server(self):
        workflows = Path(__file__).resolve().parents[1] / ".github/workflows"
        expected_jobs = {
            "ios-port-core.yml": ["windows-x64-desktop"],
            "ios-packaging.yml": ["ios-ipa"],
            "apple-packaging.yml": ["macos-package", "desktop-smoke"],
        }
        defaults = []
        for filename, job_names in expected_jobs.items():
            source = (workflows / filename).read_text()
            parts = re.split(r"(?m)^  ([a-z][a-z0-9-]*):\n", source.split("\njobs:\n", 1)[1])
            jobs = dict(zip(parts[1::2], parts[2::2]))
            for job_name in job_names:
                with self.subTest(workflow=filename, job=job_name):
                    self.assertIn(job_name, jobs)
                    job = jobs[job_name]
                    values = re.findall(r"-DG2C_DEFAULT_RELAY_SERVER=([^\s\"']+)", job)
                    self.assertEqual(len(values), 1, f"{filename} {job_name}: expected one explicit default relay")
                    if filename == "ios-port-core.yml":
                        self.assertIn(f'"-DG2C_DEFAULT_RELAY_SERVER={values[0]}"', job,
                                      "Quote the full argument: PowerShell can split a dotted value")
                    defaults.append(values[0])
        self.assertEqual(len(set(defaults)), 1, f"Download relay defaults disagree: {defaults}")

    def test_relay_cache_rejects_shell_truncation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            workflows = root / ".github/workflows"
            workflows.mkdir(parents=True)
            (workflows / "ios-port-core.yml").write_text(
                '  windows-x64-desktop:\n'
                '    run: cmake "-DG2C_DEFAULT_RELAY_SERVER=rooms.example.org:27016"\n')
            build = root / "build"
            build.mkdir()
            cache = build / "CMakeCache.txt"
            for value in ("rooms", ""):
                cache.write_text(f"G2C_DEFAULT_RELAY_SERVER:STRING={value}\n")
                with self.subTest(value=value), self.assertRaises(ValueError):
                    package.check_relay_configuration(root, build)
            cache.write_text("G2C_DEFAULT_RELAY_SERVER:STRING=rooms.example.org:27016\n")
            package.check_relay_configuration(root, build)

    def test_relay_binary_rejects_truncated_or_extended_default(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp)
            exe = output / "Galaxy2Coop.exe"
            expected = "rooms.example.org:27016"
            for content in (b"rooms\0", expected.encode() + b".invalid\0"):
                exe.write_bytes(content)
                with self.subTest(content=content), self.assertRaises(ValueError):
                    package.check_relay_binary(output, expected)
            exe.write_bytes(b"prefix\0" + expected.encode() + b"\0")
            package.check_relay_binary(output, expected)

    def test_stage_excludes_all_unlisted_content(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("Galaxy2Coop.exe", *(f"data/{n}" for n in package.METADATA),
                         "game_data/sys/main.dol", "saves/private.bin", "extra.dll"):
                path = root / "bin" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("invented test content")
            (root / "docs").mkdir()
            (root / "docs/WINDOWS_DOWNLOAD.md").write_text("instructions")
            for dep, name in package.LICENSES.items():
                path = root / "build/_deps" / f"{dep}-src" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text("test notice")
            output = root / "out"
            package.stage(root, root / "build", output)
            names = {p.relative_to(output).as_posix()
                     for p in output.rglob("*") if p.is_file()}
            expected = {"Galaxy2Coop.exe", "README.txt", "SHA256SUMS.txt",
                        *(f"data/{n}" for n in package.METADATA),
                        *(f"licenses/{d}-{n}" for d, n in package.LICENSES.items())}
            self.assertEqual(names, expected)
            manifest = (output / "SHA256SUMS.txt").read_text().splitlines()
            self.assertEqual(len(manifest), len(expected) - 1)
            entries = [line.split("  ", 1) for line in manifest]
            self.assertEqual({name for _, name in entries},
                             expected - {"SHA256SUMS.txt"})
            for digest, name in entries:
                self.assertEqual(digest, hashlib.sha256((output / name).read_bytes()).hexdigest())
            with self.assertRaises(ValueError):
                package.stage(root, root / "build", output)

    def test_dependency_guard_rejects_installed_developer_runtime(self):
        with tempfile.TemporaryDirectory() as tmp:
            system32 = Path(tmp)
            for name in ("KERNEL32.dll", "VCRUNTIME140.dll", "SDL3.dll"):
                (system32 / name).touch()
            package.check_system_imports(["KERNEL32.dll", "api-ms-win-core-test.dll"],
                                         system32)
            for name in ("VCRUNTIME140.dll", "SDL3.dll", "missing.dll"):
                with self.subTest(name=name), self.assertRaises(ValueError):
                    package.check_system_imports([name], system32)

    def test_reads_x64_pe_imports(self):
        # A wholly invented PE header with one import descriptor.
        data = bytearray(1024)
        data[:2] = b"MZ"
        struct.pack_into("<I", data, 0x3C, 0x80)
        data[0x80:0x84] = b"PE\0\0"
        struct.pack_into("<HH", data, 0x84, 0x8664, 1)
        struct.pack_into("<H", data, 0x94, 240)
        struct.pack_into("<H", data, 0x98, 0x20B)
        struct.pack_into("<I", data, 0x98 + 120, 0x1000)
        struct.pack_into("<IIII", data, 0x98 + 240 + 8, 512, 0x1000, 512, 512)
        struct.pack_into("<I", data, 512 + 12, 0x1040)
        data[576:589] = b"KERNEL32.dll\0"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "invented.exe"
            exe.write_bytes(data)
            self.assertEqual(package.imported_dlls(exe), ["KERNEL32.dll"])
            data[:2] = b"NO"
            exe.write_bytes(data)
            with self.assertRaises(ValueError):
                package.imported_dlls(exe)

    def test_invented_rvz_contains_no_real_dol(self):
        data = package.synthetic_rvz()
        self.assertEqual(data[:4], b"RVZ\1")
        self.assertEqual(data[0x304 + 0x2600:0x304 + 0x2700], bytes(256))


if __name__ == "__main__":
    unittest.main()
