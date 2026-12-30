<!-- coderabbit-ai-generated:v1 -->

# iOS packaging and desktop crossplay

## Build an unsigned iOS IPA

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:ba58bf29a42963c2355cd95ead1a52571fd400e30f5ba8f3ed62561f50474afd -->

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:b4d97293337d033e396eedb84edd4b560c7771193b1a08105b2a0f8732606cd0 -->

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:aefea519d21d39e70321f28abf1cb137e659fe0ae3b258bf6bb1c0b61c3cdced -->

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:b87237925cecf64770552209ac3df8feed3aef4ecb14d98f7425ba58dc572bde -->

The **iOS IPA packaging** workflow builds the iOS app on the standard GitHub-hosted `macos-15-intel` runner, targeting arm64 devices. It checks for the runner's exact macOS version, requires Xcode 26 or newer, and verifies that the iPhoneOS SDK is 18 or newer so the GameController event-interaction API is available. The iOS job uploads `Galaxy2Coop-iOS-unsigned.ipa` after checking its app bundle, iPhoneOS binary, and packaged metadata. The IPA is an unsigned build probe. Installing on a device requires signing and provisioning with your Apple development team.

<!-- /coderabbit-ai-generated:v1 -->

<!-- /coderabbit-ai-generated:v1 -->

<!-- /coderabbit-ai-generated:v1 -->

<!-- /coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:e5fbd5d66729f3f9cc3362974d076387d24106fb167d3dc1ff60e8dd6a94a5c9 -->

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:b7ecda294914f3261fc911012375ff2bee3d8e2c987307ab4e2c407f29e70313 -->

To repeat the probe locally on a Mac with Xcode 26.3, the iOS SDK, CMake 3.24+, Python 3, Git, and a C++ compiler:

```bash
export DEVELOPER_DIR=/Applications/Xcode_26.3.app/Contents/Developer
bash tools/install_spirv_cross.sh build/spirv-cross "$PWD/build/spirv-cross-install"
export PATH="$PWD/build/spirv-cross-install/bin:$PATH"
cmake -S . -B build/ios -G Xcode \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
  -DG2C_LIFT_GAME_CODE=OFF -DG2C_VERSION=0.9.7 \
  -DG2C_DEFAULT_RELAY_SERVER=cosmiccoop.duckdns.org:27016 \
  -DG2C_BIN_DIR="$PWD/build/ios/app"
cmake --build build/ios --config Release --target Galaxy2Coop --parallel 3
mkdir -p dist
bash tools/package_ios.sh "$(find build/ios/app -type d -name Galaxy2Coop.app -print)" \
  dist/Galaxy2Coop-iOS-unsigned.ipa
```

<!-- /coderabbit-ai-generated:v1 -->

<!-- /coderabbit-ai-generated:v1 -->

The workflows build a pinned SPIRV-Cross revision using the runner's existing CMake. Homebrew no longer supplies bottles for Intel macOS; installing its current formula can rebuild CMake itself and consume most of the job before the app build starts. The iOS job permits 60 minutes for the cold source build and Xcode configure/build, without changing the required OS or Xcode versions.

For device testing, generate a separate Xcode build with signing enabled, a bundle ID you control (`G2C_IOS_BUNDLE_ID`), and your development team. The probe targets arm64 iPhones and iPads running iOS/iPadOS 16 or later. Rendering uses Metal; guest code runs in the arm64 PowerPC JIT when JIT is enabled for the app (below), otherwise in the interpreter. Play with a paired game controller; menu touch and text entry use the system. Device performance and gameplay still need verification.

### Bluetooth controllers and startup diagnostics

The app declares the Apple **Game Controllers** capability for `ExtendedGamepad`, and SDL's pinned 3.2.10 GameController backend recognizes a Nintendo Switch Pro Controller using the Nintendo mapping. On iOS 18 and iPadOS 18, `tools/patch_sdl_gamepad.py` also adds the `GCEventInteraction` needed to deliver gamepad events to the app rather than only to UIKit. The patch applies to the fetched SDL sources during every CMake configure and is idempotent; no SDL upgrade or separate Xcode project is required.

A controller must be paired with the iPhone/iPad in Settings > Bluetooth before launch. Test it on a physical device; the Linux build and loopback tests do not validate Bluetooth discovery or Apple's event interaction. The classic Wii Remote HID probe is disabled on iOS/tvOS because SDL's iOS HID backend only exposes the Steam Controller and probing it cannot provide Switch Pro input. `G2C_WIIMOTE_SIM` remains available for Wii Remote parser/self-test simulations.

If startup still fails after installing a newly signed build, send the **iOS/iPadOS version**, whether the Switch Pro was already connected, and the complete system crash log/stack if one was produced. Also send the app's log lines beginning `[pad]`, `[wiimote]`, or `[critical]`, plus the last message before termination. The controller changes are a compatibility fix, not proof of the cause of a startup crash; a device test and crash log are still needed to confirm the fix.

Launch the signed app once, then open **Files > On My iPhone/iPad > Cosmic Co-op**. Copy your own USA SB4E01 disc image there as `game.rvz`; return to the app and tap **Import game.rvz**. Alternatively, copy your extracted disc as a folder named `game_data` with `sys` and `files` directly inside it, then relaunch. The workflow never takes a game image or bundles lifted game code.

## iOS performance

The game's PowerPC code runs in the **arm64 JIT** (`runtime/ppc/jit_arm64.cpp`) when the app has JIT enabled, and otherwise in the iCube cached interpreter. iOS gives an app executable memory only while it is (or was) launched under a debugger, which on-device tools such as SideInstaller and StikDebug provide. Without JIT the interpreter cannot retire the several hundred million instructions a second full speed needs, so expect slow motion in busy scenes even on M-series iPads.

### Enable JIT with SideInstaller

The IPA from the `ios-latest` pre-release works with SideInstaller's JIT as it is: SideInstaller signs the app for development, which keeps the `get-task-allow` entitlement JIT needs.

1. Turn on **Developer Mode** (Settings > Privacy & Security > Developer Mode) and have SideInstaller's JIT set up as its own instructions say.
2. In SideInstaller open **Tools > JIT**, tap **Load apps**, and tap **Enable JIT** under **Cosmic Co-op**. SideInstaller launches the game under its debugger.
3. On iOS/iPadOS 26 and later on A15 / M2 and newer chips (devices with TXM, and iPadOS 27 on most iPads), leave the script on **Auto** (or pick **Universal**). The game asks the debugger to prepare its JIT memory with StikDebug's universal protocol (`brk #0xf00d`, one 64 MB region at startup), and Auto picks Universal because those instructions are in the executable (the iOS workflow checks that they are, and that no legacy `brk #0x69` is). Keep SideInstaller in the background until the game is running. On older chips and iOS versions the debugger only attaches and lets go; any script works.
4. With **Settings > FPS counter** on, the performance line starts with `JIT`. `INTERP` means the interpreter runs, and a second line says why (for example "JIT is not enabled for this app", or that no debugger answered on a TXM device). `log.txt` has the same in a `[cpu]` line at start and in every `[perf]` line.

**StikDebug** works the same way: select Cosmic Co-op in StikDebug (on TXM devices with the `universal.js` script). Without either tool, or when anything in the JIT setup fails, the game runs in the interpreter, exactly as before: nothing ever runs from memory the system did not make executable.

What still runs in the interpreter with JIT on, and everything the interpreter does for speed:

- **Faster interpreter.** The instruction loop has the decoder inlined (no call per instruction), one region-table lookup per fetch and per RAM access, the timebase tick without a division, and no library call in paired-single loads and stores of floats. `tools/interp_selftest.cpp` checks known-answer programs and a random-instruction digest; `--bench` measures the host's interpreter speed.
- **Steady 60 presentation on ProMotion iPads.** The default path targets a 1/60 s minimum picture duration (`presentDrawable:afterMinimumDuration:`, `tools/patch_sdl_metal.py`), and the unchanged-picture loop waits instead of spinning. A 120 Hz display can therefore show each picture for two refreshes when the game and GPU keep up. A frame rate setting above 60 lifts this pacing limit.
- **Resolution 720p by default.** "Match window" on an iPad meant up to 4x the Wii's lines, and its automatic step-down reacted to the slow CPU as if the GPU were the problem. Existing settings that still have "Match window" move to 720p once; every choice stays in Settings.
- **Audio without gaps.** A deeper queue (120 ms, up to 400 ms), and when the game makes its audio slower than real time it is time-stretched to the game's speed at its own pitch (`runtime/audio_stretch.cpp`) instead of running dry. `G2C_AUDIO_STRETCH=0/1` turns this off or on (on any platform).
- **Performance cores.** The game, GX command and GX worker threads ask for the user-interactive quality of service, so iOS keeps them on the performance cores.
- **Where the time goes.** With **Settings > FPS counter** on, a second line shows, per guest frame: `Game NN%` (speed against 60 VI frames a second), `CPU` (the game's code, in ms; 16.7 ms is the whole budget), `GX` (the GX worker), `wait` (the CPU waiting for that worker), `GPU` (waiting for the GPU), audio `gaps` that second and the stretch factor `xN.NN`. `log.txt` gets the same as a `[perf]` line every ten seconds of play. The line starts with `JIT` or `INTERP` (see above). A large `CPU` figure means the game's code is the limit; a large `wait` or `GX` means graphics are. `G2C_PERF_OVERLAY=1` shows the line on desktop builds too.

- **What the JIT leaves to the interpreter.** One instruction at a time, from compiled code: timebase and decrementer reads and writes, FPSCR moves (`mffs`, `mtfsf`, `mtfsb0/1`, `mcrfs`), segment-register writes, `icbi`, `lwarx`/`stwcx.`, string loads and stores, `dcbz_l`, and invalid forms. Fused multiply-adds are compiled only in the form that matches the interpreter bit for bit (checked at startup).


## Build and check desktop clients

Windows uses the [existing build instructions](../README.md#building-from-source). For macOS, install Xcode and build `spirv-cross` with the helper above. For Linux, install the C++ toolchain, CMake, Python 3, SDL build dependencies for X11 or Wayland, and a Vulkan driver for play. Use `-DCMAKE_OSX_DEPLOYMENT_TARGET=13.0` on macOS.

```bash
cmake -S . -B build/desktop -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DG2C_LIFT_GAME_CODE=OFF \
  -DG2C_NETWORK_TESTS=ON -DG2C_DEFAULT_RELAY_SERVER=cosmiccoop.duckdns.org:27016
cmake --build build/desktop --config Release --parallel 3
ctest --test-dir build/desktop -C Release --output-on-failure
```

<!-- coderabbit-ai-generated:v1 -->

<!-- coderabbit-ai-generated-section:v1:37671659f830125c59f64fafaa54ade743f2479e43e27806c6a6584dd209c0c8 -->

The **Desktop co-op smoke tests** workflow runs the co-op test on each desktop OS. It checks the real client handshake, the host's save transfer, world events in both directions, and disconnects, on loopback by direct IP and forced relay. This does not exercise the iOS app or mixed-device gameplay.

<!-- /coderabbit-ai-generated:v1 -->

## Verify crossplay on devices

Build all clients from the same revision (the wire protocol is currently 27) and import your own SB4E01 game data on each. Use the same room server on every device for room codes. Test a desktop host with an iOS guest and then an iOS host with a desktop guest; repeat for Windows, Linux, and macOS. Check that the guest loads the host's level and that each player can move, interact with a shared switch, and disconnect. Repeat over a LAN with the host's IP and UDP port, allowing local network access on iOS when prompted. The room server and ENet protocol are unchanged.
