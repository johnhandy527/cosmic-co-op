# Agent guide

## Scope and safety

- This fork is `johnhandy527/cosmic-co-op`. Open pull requests against this
  fork, not `ZaLUIGI/Cosmic-Co-op`; use `main` unless the task names another base.
- Keep changes focused and work on a feature branch.
- Never commit game files (`main.dol`, disc images, extracted `game_data`),
  generated/lifted game code, saves, or build output. Use only the player's own
  legally dumped USA SMG2 (`SB4E01`) for game-dependent checks.
- GitHub Actions must be pinned to a full 40-character commit SHA; tags such
  as `actions/checkout@v4` are rejected. **Pinning alone is not sufficient:**
  the latest observed policy rejection (run `51869593114`) requires action
  repositories owned by `johnhandy527`, and rejects even SHA-pinned
  `actions/checkout`. CI is blocked pending the owner's policy decision.
  Do not change repository settings or bypass this restriction (for example,
  by copying/forking actions or replacing checkout with plain git) without
  explicit owner approval.

## Standalone relay: build and test without game files

Run from the repository root on Linux with CMake 3.10+, a C++17 compiler,
make (or another CMake build tool), and Python 3. No third-party libraries,
game assets, secrets, public server, or port forwarding are needed.

**Verification:** the commands below were run on Linux for this documentation
change, at base `9aa9c86` and again after adding this file: build successful,
55 `PASS` lines, `ALL PASSED (0 failure(s))`, test exit code 0.

```sh
cmake -S tools/coop_relay -B /tmp/agents-relay
cmake --build /tmp/agents-relay
```

The test needs a running relay with matching short timeouts. This block uses
only loopback UDP port 27016 (which must be free), saves the server log outside
the checkout, and stops its server even if the test fails. Run it in a POSIX shell:

```sh
(
  set -eu
  /tmp/agents-relay/coop_relay --bind 127.0.0.1 --room-timeout 3 --pair-timeout 3 \
    > /tmp/agents-relay-server.log 2>&1 &
  relay_pid=$!
  trap 'kill "$relay_pid" 2>/dev/null || true; wait "$relay_pid" 2>/dev/null || true' EXIT
  sleep 1
  kill -0 "$relay_pid"
  python3 tools/coop_relay/test_relay.py --room-timeout 3 --pair-timeout 3
)
```

This is the standalone relay's full Python self-test, **not** a full-game test.
See [the relay README](tools/coop_relay/README.md) for the Windows executable
path and deployment details.

## Full application: Windows build

Requires Visual Studio 2022 Build Tools with C++ support, CMake 3.24+, Python 3,
and network access for CMake's fetched dependencies. From the repository root:

**Not run for this documentation change:** the verification worker is Linux
without the Visual Studio generator/toolchain. These are the existing
[development guide](docs/DEVELOPMENT.md) commands, not a verified game build.

```sh
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The documented executable is `bin/Galaxy2Coop.exe`. CMake uses
`bin/game_data/sys/main.dol` by default; `G2C_DOL` can point to another private
copy. The root CMake file explicitly supports building a stub when the DOL is
absent, so missing game files alone do not imply the build cannot work.

### JIT/interpreter differential self-test

After building the application, from the repository root:

**Not run:** no application executable was built in this Linux verification
environment. The entry point in `src/main.cpp` runs the hash self-check and
`runJitSelfTest` before game import; `runtime/ppc/jit_test.cpp` constructs its own
memory and instructions. No game-file loading is present in that test path,
but asset-free execution has not been verified here.

```sh
bin/Galaxy2Coop.exe --jit-selftest 200000
```

### Game-dependent smoke test

Only after building the application and supplying your own DOL at the path below:

**Not run:** no Windows application executable or legally dumped game files
were available. Do not download or commit game files to enable this check.

```sh
bin/Galaxy2Coop.exe --smoke bin/game_data/sys/main.dol
```

## Reporting verification

- Read `CMakeLists.txt`, `docs/DEVELOPMENT.md`, and
  `tools/coop_relay/README.md` before changing build/test instructions.
- Report the exact commands, exit codes, and relevant output in the PR.
  Mark every omitted check **not run** with its reason; never equate relay
  success with a game build, game boot, or graphical/online gameplay test.
- No repository-wide lint/type-check command or CTest suite is configured in
  the checked base. Do not report those checks as passing.
- This documentation change did not run graphical gameplay, two-game loopback,
  save-profile, or update/restart checks: they require an application build
  and/or player data and are outside the standalone relay verification.
