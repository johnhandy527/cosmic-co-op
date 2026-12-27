# Agent guide

## Scope and safety

- This fork is `johnhandy527/cosmic-co-op`. Open pull requests against this
  fork, not `ZaLUIGI/Cosmic-Co-op`; use `main` unless the task names another base.
- Keep changes focused and work on a feature branch.
- Never commit game files (`main.dol`, disc images, extracted `game_data`),
  generated/lifted game code, saves, or build output. Use only the player's own
  legally dumped USA SMG2 (`SB4E01`) for game-dependent checks.
- GitHub Actions must be pinned to a full 40-character commit SHA; tags such
  as `actions/checkout@v4` are rejected. Actions created by GitHub are allowed
  as of 2026-12-26; others may be refused. A refused action ends the run in
  `startup_failure` with no jobs; the reason is on the run's web page.
  Do not change repository settings or work around this policy without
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

## Asset-free regressions from the iOS/crossplay port

Run these from the repository root; neither command needs a game dump:

```sh
python3 tools/test_build_configuration.py -v
bash tools/import_regression_test.sh
```

The Python suite requires Python 3 and CMake. It checks target-architecture
selection, shell-free shader command construction, and CI event/timeout policy.
The import suite compiles its generated-fixture harness with a C++20 compiler
and requires Python 3 and Zstandard development files (`libzstd-dev` on
Debian/Ubuntu). To enable its optional address/undefined-behavior sanitizers:

```sh
CXXFLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" bash tools/import_regression_test.sh
```

### Interpreter and audio self-tests

Disc-free and SDL-free; they build in the guest-CPU-only configuration (any host, any compiler):

```sh
cmake -S . -B /tmp/g2c-cpu -DCMAKE_BUILD_TYPE=Release -DG2C_BUILD_GUEST_CPU_ONLY=ON -DG2C_SELF_TESTS=ON
cmake --build /tmp/g2c-cpu
ctest --test-dir /tmp/g2c-cpu --output-on-failure        # interp-selftest, audio-stretch
/tmp/g2c-cpu/g2c_interp_selftest --cases 500000 --bench 100
```

`interp-selftest` checks known-answer programs (loops, calls, paired singles, the decrementer
interrupt, hooks, rewritten code, faults) and prints a digest of 500,000 random instruction cases:
an interpreter change must leave the digest unchanged against the previous revision built the same
way on the same host. On x86-64, `--jit N --with-jit` also runs the JIT's differential test.
`-DG2C_SELF_TESTS=ON` works in the full desktop configuration too.

### Desktop ENet/room-relay CTest

The root project has an opt-in, disc-free `coop-network` CTest on desktop.
It needs the full desktop build dependencies (not just the standalone relay's
toolchain), network access for CMake's fetched dependencies, and free loopback
ports. It is not enabled in iOS or guest-CPU-only builds:

```sh
cmake -S . -B build/desktop -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DG2C_LIFT_GAME_CODE=OFF \
  -DG2C_NETWORK_TESTS=ON
cmake --build build/desktop --config Release --parallel 3
ctest --test-dir build/desktop -C Release -R '^coop-network$' --output-on-failure
```

For Windows add `-A x64` when configuring with Visual Studio. For macOS add
`-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0` and install the shader translator as
described in [Apple builds and crossplay](docs/APPLE_BUILDS.md). That guide
also covers the unsigned iOS app probe and the separate device/crossplay checks.
A passing loopback CTest does not verify iOS gameplay or mixed-device crossplay.

The packaging workflows build every PR to `main` (including docs-only PRs),
and path-matching pushes to `main`. Core portability builds PRs and pushes for
`main` and `ios-port`. An `ios-port` PR into `main` intentionally gets both core runs.
The reverse (`main` into `ios-port`) also gets both core runs.
Other branches no longer build by themselves: open a (draft) PR, or select
**Actions > workflow > Run workflow > Use workflow from > your branch**.
All three workflows retain manual dispatch and support fork PRs.
Only main's packaging push filters have GitHub's 300-file diff limit.
Use **Run workflow** if a large main push misses packaging; PRs are unfiltered.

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

- Read `CMakeLists.txt`, `docs/DEVELOPMENT.md`,
  `docs/APPLE_BUILDS.md`, and `tools/coop_relay/README.md` before changing
  build/test instructions.
- Report the exact commands, exit codes, and relevant output in the PR.
  Mark every omitted check **not run** with its reason; never equate relay
  success with a game build, game boot, or graphical/online gameplay test.
- No repository-wide lint/type-check command is configured. The desktop
  `coop-network` CTest exists only with `-DG2C_NETWORK_TESTS=ON`; report it
  separately from the relay, import, and build-configuration tests.
- This documentation change did not run graphical gameplay, two-game loopback,
  save-profile, or update/restart checks: they require an application build
  and/or player data and are outside the standalone relay verification.
