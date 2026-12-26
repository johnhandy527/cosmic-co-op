"""Asset-free regression tests for the Apple build configuration and shader runner."""
import importlib.util
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("build_metal", ROOT / "tools/build_metal.py")
metal = importlib.util.module_from_spec(spec)
spec.loader.exec_module(metal)


class BuildConfigurationTest(unittest.TestCase):
    def test_workflow_event_ownership(self):
        # Regression checks for the workflows' deliberately block-style event
        # declarations; actionlint separately validates the complete YAML.
        for name in ("apple-packaging.yml", "ios-packaging.yml", "ios-port-core.yml"):
            with self.subTest(workflow=name):
                source = (ROOT / ".github/workflows" / name).read_text()
                trigger = source.split("\non:\n", 1)[1].split("\npermissions:", 1)[0]
                blocks = re.split(r"(?m)^  ([a-z_]+):[^\n]*\n", trigger)
                events = dict(zip(blocks[1::2], blocks[2::2]))
                self.assertCountEqual(events, ["push", "pull_request", "workflow_dispatch"])
                expected = "[main, ios-port]" if name == "ios-port-core.yml" else "[main]"
                for event in ("push", "pull_request"):
                    self.assertIn("    branches: " + expected + "\n", events[event])
                    self.assertNotIn("branches-ignore:", events[event])
                if name != "ios-port-core.yml":
                    # Unfiltered PRs retain all existing coverage, including
                    # upstream release merges exceeding GitHub's 300-file cap.
                    self.assertNotRegex(events["pull_request"], r"(?m)^    paths(?:-ignore)?:")
                    paths = lambda event: re.findall(r"^      - (.+)$", events[event], re.MULTILINE)
                    self.assertTrue(paths("push"))
                    for path in ("'tools/coop_relay/**'", "'third_party/**'",
                                 "'tools/patch_sdl_*.py'", "'data/**'", "'tools/dxc/**'"):
                        self.assertIn(path, paths("push"))
                    for path in ("'runtime/**'", "'src/**'", "'cmake/**'",
                                 "'CMakeLists.txt'", "'tools/coop_net_test.cpp'"):
                        self.assertIn(path, paths("push"))
                    if name == "apple-packaging.yml":
                        self.assertIn("'tools/package_macos.sh'", paths("push"))
                self.assertNotIn("\nconcurrency:", source)

    def test_macos_packaging_probe_is_intel_xcode_and_checked(self):
        source = (ROOT / ".github/workflows/apple-packaging.yml").read_text()
        job = source.split("\n  macos-package:\n", 1)[1].split("\n  desktop-smoke:\n", 1)[0]
        for required in (
            "runs-on: macos-15-intel",
            '"$(uname -m)" != "x86_64"',
            "Xcode 26.3",
            "cmake -S . -B build/macos -G Xcode",
            "-DCMAKE_OSX_ARCHITECTURES=x86_64",
            "-DG2C_MACOS_BUNDLE=ON",
            "bash tools/package_macos.sh",
            "name: Galaxy2Coop-macOS-unsigned",
            "path: dist/Galaxy2Coop-macOS-unsigned.zip",
        ):
            with self.subTest(required=required):
                self.assertIn(required, job)

        script = (ROOT / "tools/package_macos.sh").read_text()
        for required in (
            "set -euo pipefail",
            "plutil -lint",
            "CFBundleExecutable",
            "CFBundlePackageType",
            "LSMinimumSystemVersion",
            "xcrun lipo -archs",
            "xcrun vtool -show-build",
            "platform +MACOS$",
            "Contents/MacOS/data/$resource",
            "forbidden in game_data main.dol",
            "embedded.mobileprovision _CodeSignature",
            "ditto -c -k --keepParent",
            "unzip -tq",
        ):
            with self.subTest(required=required):
                self.assertIn(required, script)

        cmake = (ROOT / "CMakeLists.txt").read_text()
        self.assertIn("option(G2C_MACOS_BUNDLE", cmake)
        self.assertIn("cmake/macos/Info.plist.in", cmake)
        plist = (ROOT / "cmake/macos/Info.plist.in").read_text()
        for key in ("CFBundleExecutable", "CFBundleIdentifier", "CFBundlePackageType",
                    "CFBundleShortVersionString", "LSMinimumSystemVersion"):
            with self.subTest(plist_key=key):
                self.assertIn(f"<key>{key}</key>", plist)
        self.assertNotIn("LSRequiresIPhoneOS", plist)

    def test_core_jobs_have_read_only_permissions_and_timeouts(self):
        source = (ROOT / ".github/workflows/ios-port-core.yml").read_text()
        self.assertIn("\npermissions:\n", source)
        permissions = source.split("\npermissions:\n", 1)[1].split("\njobs:\n", 1)[0]
        scopes = [line.strip() for line in permissions.splitlines()
                  if line.strip() and not line.lstrip().startswith("#")]
        self.assertEqual(scopes, ["contents: read"])
        # Job-level overrides must not silently bypass the workflow policy.
        self.assertNotRegex(source, r"(?m)^ +permissions:")
        jobs = re.split(r"(?m)^  [a-z][a-z0-9-]*:\n", source.split("\njobs:\n", 1)[1])[1:]
        self.assertEqual(len(jobs), 3)
        for job in jobs:
            with self.subTest(job=job.splitlines()[0]):
                timeout = re.search(r"(?m)^    timeout-minutes: (\d+)$", job)
                self.assertIsNotNone(timeout)
                self.assertGreater(int(timeout[1]), 0)
                self.assertLessEqual(int(timeout[1]), 60)

    def test_jit_target_architectures(self):
        # Execute the actual selection block, without configuring an Apple SDK or
        # downloading any dependencies. Include the explicit-ON rejection guard.
        source = (ROOT / "CMakeLists.txt").read_text()
        block = source[source.index("set(G2C_PPC_JIT_DEFAULT OFF)"):source.index("include(FetchContent)")]
        cases = [
            ("Darwin", "x86_64", "", True, True, False),
            ("Darwin", "x86_64", "arm64", True, False, False),
            ("Darwin", "x86_64", "x86_64;arm64", True, False, False),
            ("Darwin", "arm64", "x86_64", True, True, False),
            ("Darwin", "x86_64", "arm64", True, False, True),
            ("iOS", "x86_64", "arm64", True, False, False),
            ("Linux", "x86_64", "", False, True, False),
            ("Linux", "aarch64", "", False, False, False),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            script = Path(tmp) / "check.cmake"
            for system, host, arch, apple, expected, force in cases:
                with self.subTest(system=system, host=host, arch=arch, force=force):
                    script.write_text(
                        f'set(CMAKE_SYSTEM_NAME "{system}")\n'
                        f'set(CMAKE_SYSTEM_PROCESSOR "{host}")\n'
                        f'set(CMAKE_OSX_ARCHITECTURES "{arch}")\n'
                        f'set(APPLE {"TRUE" if apple else "FALSE"})\n'
                        'set(CMAKE_SIZEOF_VOID_P 8)\n'
                        + ('set(G2C_ENABLE_PPC_JIT ON CACHE BOOL "")\n' if force else "")
                        + block
                        + f'\nif(NOT G2C_ENABLE_PPC_JIT STREQUAL "{"ON" if expected else "OFF"}")\n'
                        'message(FATAL_ERROR "Wrong JIT selection: ${G2C_ENABLE_PPC_JIT}")\nendif()\n'
                    )
                    result = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)
                    if force:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("requires an x86", result.stderr)
                    else:
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_shader_commands_are_argument_vectors_without_shell(self):
        # Tool paths and deployment versions come from the trusted build
        # invocation, not a disc image. Even shell metacharacters remain literal
        # argv items; no shell is invoked by any of the three subprocess calls.
        with tempfile.TemporaryDirectory(prefix="metal ; literal ") as tmp:
            root = Path(tmp)
            source, output = root / "input.hpp", root / "out.hpp"
            source.write_text("std::uint32_t kPsTest[] = {0x07230203};")
            translator = str(root / "translator ; $(not-a-command)")
            commands = []

            def run(argv, **kwargs):
                self.assertIsInstance(argv, list)
                self.assertTrue(all(isinstance(arg, str) for arg in argv))
                self.assertFalse(kwargs.get("shell", False))
                self.assertTrue(kwargs["check"])
                commands.append(argv)
                if argv[0] == "xcrun" and argv[3] == "metallib":
                    Path(argv[-1]).write_bytes(b"test-metallib")
                return subprocess.CompletedProcess(argv, 0)

            with patch.object(sys, "argv", [
                "build_metal.py", "--spirv-cross", translator,
                "--sdk", "iphoneos", "--deployment-target", "16.0;literal",
                "--input", str(source), "--output", str(output),
            ]), patch.object(metal.subprocess, "run", side_effect=run):
                metal.main()
            self.assertEqual(len(commands), 3)
            self.assertEqual(commands[0][0], translator)
            self.assertIn("--msl-ios", commands[0])
            self.assertIn("-mios-version-min=16.0;literal", commands[1])
            self.assertIn("inline constexpr unsigned char kPsTest[]", output.read_text())


if __name__ == "__main__":
    unittest.main()
