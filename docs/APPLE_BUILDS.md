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

The **iOS IPA packaging** workflow builds the iOS app with Xcode 26.3 on the standard GitHub-hosted `macos-15-intel` runner, targeting arm64 devices. It checks for Intel macOS 15.8.3 and stops if GitHub updates the image to another version. The iOS job uploads `Galaxy2Coop-iOS-unsigned.ipa` after checking its app bundle, iPhoneOS binary, and packaged metadata. The IPA is an unsigned build probe. Installing on a device requires signing and provisioning with your Apple development team.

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

For device testing, generate a separate Xcode build with signing enabled, a bundle ID you control (`G2C_IOS_BUNDLE_ID`), and your development team. The probe targets arm64 iPhones and iPads running iOS/iPadOS 16 or later. Rendering uses Metal and guest code uses the PowerPC interpreter. Play with a paired game controller; menu touch and text entry use the system. Device performance and gameplay still need verification.

Launch the signed app once, then open **Files > On My iPhone/iPad > Cosmic Co-op**. Copy your own USA SB4E01 disc image there as `game.rvz`; return to the app and tap **Import game.rvz**. Alternatively, copy your extracted disc as a folder named `game_data` with `sys` and `files` directly inside it, then relaunch. The workflow never takes a game image or bundles lifted game code.

## Build an unsigned macOS package

The **macOS unsigned package** job in the desktop packaging workflow builds an x86-64 `Galaxy2Coop.app` with Xcode 26.3 on `macos-15-intel`, targeting macOS 13 or later. It checks for Intel macOS 15.8.3 and Xcode 26.3 and stops if GitHub changes them. It uploads `Galaxy2Coop-macOS-unsigned.zip` after checking the bundle metadata, Intel executable, packaged data and absence of game files. The ZIP is an unsigned build probe. Gatekeeper rejects an unsigned app from another Mac until it is signed and notarized, or opened with **Open** from the shortcut menu.

To repeat the probe locally on an Intel Mac with Xcode 26.3, CMake 3.24+, Python 3, Git, and a C++ compiler:

```bash
export DEVELOPER_DIR=/Applications/Xcode_26.3.app/Contents/Developer
bash tools/install_spirv_cross.sh build/spirv-cross "$PWD/build/spirv-cross-install"
export PATH="$PWD/build/spirv-cross-install/bin:$PATH"
cmake -S . -B build/macos -G Xcode \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=x86_64 \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DG2C_LIFT_GAME_CODE=OFF \
  -DG2C_MACOS_BUNDLE=ON -DG2C_VERSION=0.9.7 \
  -DG2C_DEFAULT_RELAY_SERVER=cosmiccoop.duckdns.org:27016 \
  -DG2C_BIN_DIR="$PWD/build/macos/app"
cmake --build build/macos --config Release --target Galaxy2Coop --parallel 3
mkdir -p dist
bash tools/package_macos.sh "$(find build/macos/app -type d -name Galaxy2Coop.app -print)" \
  dist/Galaxy2Coop-macOS-unsigned.zip
```

Put your own `game_data` folder and `saves` folder next to the app's executable, inside `Galaxy2Coop.app/Contents/MacOS`, or pass paths on the command line. The probe never takes a game image or bundles lifted game code.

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

The **Desktop co-op smoke tests** workflow runs the co-op test on each desktop OS and builds the unsigned macOS package probe on Intel macOS. The co-op test checks the real client handshake, the host's save transfer, world events in both directions, and disconnects, on loopback by direct IP and forced relay. This does not exercise the iOS app or mixed-device gameplay.

<!-- /coderabbit-ai-generated:v1 -->

## Verify crossplay on devices

Build all clients from the same revision (the wire protocol is currently 27) and import your own SB4E01 game data on each. Use the same room server on every device for room codes. Test a desktop host with an iOS guest and then an iOS host with a desktop guest; repeat for Windows, Linux, and macOS. Check that the guest loads the host's level and that each player can move, interact with a shared switch, and disconnect. Repeat over a LAN with the host's IP and UDP port, allowing local network access on iOS when prompted. The room server and ENet protocol are unchanged.
