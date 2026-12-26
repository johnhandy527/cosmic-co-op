"""Stage and check the disc-free Windows download; Python is needed only in CI."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile

METADATA = ("sb4e01_symbols.txt", "coop_sync_actors.txt", "coop_sync_bosses.txt")
LICENSES = {
    "sdl3": "LICENSE.txt",
    "imgui": "LICENSE.txt",
    "enet": "LICENSE",
    "zstd": "LICENSE",
    "xbyak": "COPYRIGHT",
}


def check_relay_configuration(root, build):
    source = (root / ".github/workflows/ios-port-core.yml").read_text()
    windows = source.split("  windows-x64-desktop:", 1)[1]
    values = re.findall(r"-DG2C_DEFAULT_RELAY_SERVER=([^\s\"']+)", windows)
    if len(values) != 1:
        raise ValueError("Windows workflow must name one explicit default room server")
    cache = (build / "CMakeCache.txt").read_text()
    configured = re.search(r"^G2C_DEFAULT_RELAY_SERVER:[^=]+=(.*)$", cache, re.MULTILINE)
    if not configured or configured.group(1) != values[0]:
        actual = configured.group(1) if configured else "<missing>"
        raise ValueError(f"Configured relay {actual!r} differs from {values[0]!r}. "
                         "Quote the entire -DG2C_DEFAULT_RELAY_SERVER=... argument.")
    print(f"Default room server verified in CMakeCache: {values[0]}", flush=True)
    return values[0]


def check_relay_binary(output, expected):
    if expected.encode("ascii") + b"\0" not in (output / "Galaxy2Coop.exe").read_bytes():
        raise ValueError(f"Staged executable does not contain the expected relay {expected!r}")
    print(f"Default room server verified in staged executable: {expected}", flush=True)


def imported_dlls(path):
    """Read a PE32+ import table without requiring Visual Studio on PATH."""
    data = path.read_bytes()
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0":
        raise ValueError("Not a PE executable")
    machine, count = struct.unpack_from("<HH", data, pe + 4)
    optional_size = struct.unpack_from("<H", data, pe + 20)[0]
    optional = pe + 24
    if machine != 0x8664 or struct.unpack_from("<H", data, optional)[0] != 0x20B:
        raise ValueError("Expected a Windows x64 executable")
    sections = optional + optional_size

    def offset(rva):
        for i in range(count):
            virtual_size, virtual, raw_size, raw = struct.unpack_from(
                "<IIII", data, sections + i * 40 + 8)
            if virtual <= rva < virtual + max(virtual_size, raw_size):
                return raw + rva - virtual
        raise ValueError(f"Unmapped PE address: {rva:x}")

    # IMAGE_DIRECTORY_ENTRY_IMPORT, the second data directory.
    table_rva = struct.unpack_from("<I", data, optional + 112 + 8)[0]
    if not table_rva:
        raise ValueError("Missing PE import table")
    table = offset(table_rva)
    names = []
    while any(data[table:table + 20]):
        name_rva = struct.unpack_from("<I", data, table + 12)[0]
        start = offset(name_rva)
        names.append(data[start:data.index(b"\0", start)].decode("ascii"))
        table += 20
    return names


def check_system_imports(names, system32):
    for name in names:
        lower = name.lower()
        # These may be installed on a CI runner, but not on a clean Windows PC.
        if lower.startswith(("vcruntime", "msvcp", "msvcr", "concrt")) or lower == "sdl3.dll":
            raise ValueError(f"Non-system runtime dependency: {name}")
        if lower.startswith(("api-ms-win-", "ext-ms-win-")):
            continue  # Windows API-set contracts, resolved by the OS loader.
        if Path(name).name != name or not (system32 / name).is_file():
            raise ValueError(f"Dependency is not supplied by Windows: {name}")
        print(f"Windows system DLL: {name}", flush=True)


def stage(root, build, output):
    if output.exists():
        raise ValueError(f"Output already exists; remove it first: {output}")
    output.mkdir(parents=True)
    # Deliberate allowlist, never a recursive upload of a developer's bin/.
    files = ["Galaxy2Coop.exe", *(f"data/{name}" for name in METADATA)]
    for name in files:
        source, destination = root / "bin" / name, output / name
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, destination)
    shutil.copyfile(root / "docs/WINDOWS_DOWNLOAD.md", output / "README.txt")
    notices = output / "licenses"
    notices.mkdir()
    for dependency, filename in LICENSES.items():
        shutil.copyfile(build / "_deps" / f"{dependency}-src" / filename,
                        notices / f"{dependency}-{filename}")
    manifest = []
    for path in sorted(output.rglob("*")):
        if path.is_file():
            digest = hashlib.sha256(path.read_bytes()).hexdigest()
            manifest.append(f"{digest}  {path.relative_to(output).as_posix()}")
    (output / "SHA256SUMS.txt").write_text("\n".join(manifest) + "\n")


def synthetic_rvz():
    """An invented RVZ sector and zero-filled DOL, never retail disc bytes."""
    payload = 0x304
    data = bytearray(payload + 0x7C00)

    def be32(position, value):
        struct.pack_into(">I", data, position, value)

    data[:4] = b"RVZ\1"
    be32(0x0C, 0xDC)
    be32(0x48, 2)
    be32(0x54, 0x8000)
    data[0x58:0x5E] = data[payload:payload + 6] = b"SB4E01"
    for position, value in (
        (0xD8, 1), (0xDC, 48), (0xE4, 0x180),
        (0x194, 1), (0x19C, 1), (0x10C, 1), (0x114, 0x200),
        (0x118, 12), (0x200, 0x300 // 4), (0x204, 0x7C04),
        (payload + 0x420, 0x2600 // 4),
        (payload + 0x424, 0x2800 // 4), (payload + 0x428, 32 // 4),
        (payload + 0x2800, 0x01000000), (payload + 0x2808, 2),
        (payload + 0x2810, 0x2900 // 4), (payload + 0x2814, 7),
    ):
        be32(position, value)
    data[payload + 0x2818:payload + 0x281D] = b"hello"
    data[payload + 0x2900:payload + 0x2907] = b"fixture"
    return data


def check_bundle(output):
    if os.name != "nt":
        raise RuntimeError("Standalone execution checks require Windows")
    system32 = Path(os.environ["SystemRoot"]) / "System32"
    check_system_imports(imported_dlls(output / "Galaxy2Coop.exe"), system32)
    with tempfile.TemporaryDirectory(prefix="cosmic standalone ") as tmp:
        isolated = Path(tmp)
        bundle = isolated / "unzipped"
        shutil.copytree(output, bundle)
        fixture = isolated / "invented.rvz"
        fixture.write_bytes(synthetic_rvz())
        env = os.environ.copy()
        env["PATH"] = str(system32) + os.pathsep + str(system32.parent)
        # Not the checkout, not the build directory, and not even the exe directory.
        exe = bundle / "Galaxy2Coop.exe"
        checks = [
            (["--jit-selftest", "2000"], 0, "0 mismatches"),
            (["--extract-rvz", str(fixture), str(isolated / "extracted"), "SB4E01"],
             0, "extracted 1 files"),
            (["--import", str(fixture)], 1,
             "main.dol does not match Super Mario Galaxy 2"),
        ]
        for args, expected_code, expected_text in checks:
            result = subprocess.run([str(exe), *args], cwd=isolated, env=env,
                                    capture_output=True, text=True, timeout=180)
            text = result.stdout + result.stderr
            print(f"{exe.name} {' '.join(args)}: exit {result.returncode}\n{text}",
                  flush=True)
            if result.returncode != expected_code or expected_text not in text:
                raise RuntimeError("Standalone check failed")
        if (isolated / "extracted/files/hello").read_bytes() != b"fixture":
            raise RuntimeError("RVZ extraction did not preserve the invented file")
        if (bundle / "game_data/sys/main.dol").exists():
            raise RuntimeError("Rejected fixture was published as game data")
    print("PASS: isolated bundle, JIT self-test, RVZ extraction and production validation. "
          "Real-disc import and graphical gameplay NOT tested.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    output = args.output.resolve()
    expected_relay = check_relay_configuration(root, args.build.resolve())
    stage(root, args.build.resolve(), output)
    check_relay_binary(output, expected_relay)
    check_bundle(output)


if __name__ == "__main__":
    main()
