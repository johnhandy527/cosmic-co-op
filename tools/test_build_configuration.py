"""Asset-free regression tests for the Apple build configuration and shader runner."""
import importlib.util
from pathlib import Path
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
