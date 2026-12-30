# iOS port of the Rust tree (v0.9.8 on)

Back to the [README](../README.md). Status: **engine links for iOS**. The engine-only IPA
(game/stand-in) was built, linked with the iPhoneOS 18.5 SDK, checked (arm64, platform 2,
`_vkGetInstanceProcAddr` exported, no outside libraries) and packed by `ios-rust.yml` on
2026-12-30 (run 52848064698, 9.0 MB, macos-15-intel); nothing has run on a device yet. Branch
`feat/ios-rust` (from `sync/upstream-v0.9.8`).

Not to be confused with `crates/hw/src/ios`, which is the Wii's own IOS (the console's
input/output system), nor with the older C++ iPhone/iPad IPA of this fork (`ios-packaging.yml`,
the `ios-latest` release, `docs/APPLE_BUILDS.md`), which is the v0.9.7 CMake tree and does not
build from this one.

## The plan in one paragraph

The iOS app is **the game's program alone** (`game/app`, `sb4-game`), built for
`aarch64-apple-ios` (iOS 16 or newer), with the code `sb4 recompile` generated from the player's
own disc linked into the same executable. It takes the **Linux/Android path** of the tree, the one
where SDL 3 is the window, sound and gamepads (`crates/sdl`, loaded while the program runs), and
the **Android phone behaviour** (touch controls over the picture, leaving and coming back from the
background, the menu laid out for a small screen). It draws with **Vulkan through MoltenVK**,
linked statically from Khronos' `MoltenVK.xcframework`, on the `CAMetalLayer` of a Metal view SDL
adds to its UIKit window (`VK_EXT_metal_surface`, as the macOS port does). Settings, saves and the
log live in the app's `Documents`, which the Files app shows; the player copies the game's
extracted files there. There is no JIT and no code loaded from outside the signed app.

## How the macOS and Android ports are built, and what iOS takes from each

| | macOS | Android | iOS (this port) |
|---|---|---|---|
| Window | winit + AppKit `CAMetalLayer` (`render/src/window/mac.rs`) | SDL 3 (`window/sdl.rs`), `ANativeWindow` | SDL 3 (`window/sdl.rs`), UIKit window with `SDL_WINDOW_METAL`, `SDL_Metal_CreateView` + `SDL_Metal_GetLayer` |
| Vulkan | loader (Homebrew/app) + MoltenVK dylib, `VK_KHR_portability_enumeration` | system loader, or Turnip via libadrenotools | MoltenVK linked into the program; its `vkGetInstanceProcAddr` taken from the program's own image (`ios_moltenvk` in `gpu.rs`); portability enumeration and MoltenVK's fast-math switch as on macOS |
| Sound | cpal (CoreAudio) | SDL 3 | SDL 3 (CoreAudio/AVAudioSession inside SDL) |
| Gamepads | SDL 3 dylib or gilrs | SDL 3 | SDL 3 (Game Controller framework inside SDL: MFi, Xbox, DualSense) |
| Touch | none | touch controls (`window/touch.rs`, `touch_controls.rs`) | the same touch controls |
| Start | `fn main` | `SDL_main` in a `cdylib` (`game/android`) | C `main` (`game/app/src/ios.rs`, crate `no_main`) → `SDL_RunApp` → the game's `main` on UIKit's thread |
| Data | `~/Library/Application Support/CosmicCoopR`, saves in the bundle's settings folder | the app's folder (`--android-home`) | `Documents/` (`XDG_CONFIG_HOME` set there, so settings are `Documents/CosmicCoopR`), saves `Documents/nand`, log `Documents/game.log`, game files `Documents/extracted`, HD pack `Documents/hd/pack` |
| Game code | same binary | `libmain.so` with the game in it, from a desktop-built bundle | same binary (iOS opens no library from outside the app, so no `dlopen` of game code) |
| Launcher | separate program | the launcher as the app's home screen (`android/front`) | none yet: the game starts straight away (see Remaining work) |

## What this branch changes

All changes keep every other system's behaviour as it was (a `target_os = "ios"` cfg, or a cfg
that is true exactly where `target_os = "android"` was before).

- `crates/render/build.rs` (new): sets `cfg(phone)` on Android and iOS.
- `crates/render/src/window/sdl.rs`, `window/mod.rs`, `window/touch.rs`, `hold.rs`,
  `renderer.rs`, `specialize.rs`: the touch-screen and background behaviour that was
  `target_os = "android"` is `cfg(phone)`. What only Android has stays Android's: the Back key and
  `SDL_ANDROID_TRAP_BACK_BUTTON`, `ANativeWindow`, waiting for events in steps, Linux's exact sleeps
  (`prctl`). On iOS the window is made with `SDL_WINDOW_METAL` (not `SDL_WINDOW_VULKAN`, which would
  make SDL load a Vulkan loader of its own), and `surface_of` makes one Metal view and keeps it.
- `crates/render/src/gpu.rs`: `NativeWindow::Metal` exists on iOS too, and the X11/Wayland ones
  not; `ios_moltenvk` loads Vulkan (the program's own `vkGetInstanceProcAddr`, else
  `Frameworks/MoltenVK.framework` or `Frameworks/libMoltenVK.dylib` in the app); portability
  enumeration and MoltenVK's fast-math setting as on macOS; ray tracing only when asked for by name,
  as on Android (MoltenVK has none).
- `crates/sdl/src/lib.rs`, `crates/sdl/src/ios.rs` (new): SDL is taken from the program's own image
  when linked statically, else from `Frameworks/SDL3.framework/SDL3` in the app; `ios::run_app`
  (`SDL_RunApp`), `ios::start` (Documents, `XDG_CONFIG_HOME`, working folder, log), `ios::documents`.
- `game/app/src/ios.rs` (new), `game/app/src/main.rs`: the C entry point (`SIGPIPE` ignored, as
  Rust's own start would), the game files in `Documents/extracted`, saves in `Documents/nand`, the
  HD pack in `Documents/hd/pack`; Restart Game ends the app (an iOS app cannot start itself again).
- `game/app/build.rs`: on iOS, links MoltenVK's static library (`SB4_IOS_MOLTENVK_LIB`), keeps
  `_vkGetInstanceProcAddr`, and the frameworks MoltenVK needs (Metal, QuartzCore, IOSurface, UIKit,
  Foundation, CoreGraphics, libc++); rpath `@executable_path/Frameworks`.
- `crates/hw/src/crash.rs`: the crash report's thread names and code places on iOS as on macOS
  (`pthread_main_np`, `pthread_getname_np`, `dladdr`).
- `crates/look/src/ui/mod.rs`: the screens are a phone's on iOS. `crates/settings/src/lib.rs`: on
  iOS, as on Android: frame cap at the monitor's rate, internal scale 0.5, no MSAA by default.
- `ios/` (new): `Info.plist.in`, `entitlements.plist` (empty: no JIT, so no `get-task-allow` or
  `dynamic-codesigning`), `fetch-deps.sh`, `build-ipa.sh`, `check-on-linux.sh`, `ci-game-code.sh`.
- `.github/workflows/ios-rust.yml` (new): manual only, `run:` steps only; engine-only build, or
  with the game from the owner's encrypted `main.dol` (`ios/ci-game-code.sh`), uploaded only to a
  private draft release.
- `.gitignore`: `ios/deps`, `ios/build`.

### Files that will need changes later (not done here)

- `crates/input/src/sdl.rs`, `crates/input/src/lib.rs`: check SDL's iOS gamepads (MFi/Game
  Controller) give the same buttons and motion; Wii Remote pairing (`wiimote/link.rs`) is not
  possible on iOS (no HID access) and must stay off.
- `crates/audio/src/output.rs`: AVAudioSession category (Playback vs Ambient, the mute switch),
  interruptions (a call), route changes. SDL does the basics.
- `crates/perf/src/{lib,system}.rs`: memory and processor figures are Linux/Android `/proc` reads;
  iOS needs `task_info`/`os_proc_available_memory` (the HD pack's memory cap on Android uses the
  free memory figure; on iOS it is unknown, so no cap is applied from it).
- `crates/hw/src/crash.rs` `last_log_lines`: read `Documents/game.log` on iOS.
- `crates/render/src/hdr.rs`, `gpu.rs` present/HDR paths: EDR on iOS (`wantsExtendedDynamicRangeContent`)
  as on macOS; ProMotion pacing (`CADisableMinimumFrameDurationOnPhone` is set in the plist).
- `crates/render/src/metalfx.rs`: MetalFX exists on iOS 16+; the macOS code uses AppKit-only
  objc2 crates, so it stays macOS-only for now.
- `crates/coop` / networking: iOS local-network permission (`NSLocalNetworkUsageDescription` is in
  the plist), suspension of sockets in the background.
- `launcher/` and `android/front`: the launcher as the app's home screen (game import, settings,
  mods), as on Android, over `launcher/src/sdl_window.rs` (wgpu on Metal). Large; after the game runs.
- `tools/sb4`: an `sb4 ios` subcommand that recompiles the game and calls `ios/build-ipa.sh
  --game-code game/code`, as `sb4 android` does for Android.

## Building

### On Linux: type-check only

```sh
ZIG=/path/to/zig ios/check-on-linux.sh
```

`cargo check --release --target aarch64-apple-ios -p sb4-game` with `game/stand-in` in place of the
game's code. Two crates (bzip2, lzma) compile C in their build scripts; with no Apple SDK on Linux,
the script compiles them against Zig's macOS headers with a stand-in "iOS compiler" and a fake
`xcrun`. Their objects are never linked; this only proves the Rust compiles for iOS.

### On a Mac: the IPA

Needs Xcode (the iPhoneOS SDK) and Rust (`rustup target add aarch64-apple-ios`).

```sh
ios/build-ipa.sh --stand-in                 # engine only: compiles, links, packs; does not play
ios/build-ipa.sh --game-code game/code      # the game, from the code sb4 recompile made from YOUR disc
```

`ios/fetch-deps.sh` (run by `build-ipa.sh`) downloads into `ios/deps` (git-ignored), each checked
against the SHA-256 its release lists:

- MoltenVK 1.4.2 `MoltenVK-ios.tar` (`b5d947b1…78c1`): `MoltenVK/MoltenVK/static/MoltenVK.xcframework`,
  whose `ios-arm64/libMoltenVK.a` is linked into the program;
- SDL 3.4.22 `SDL3-3.4.22.dmg` (`9f5e89a9…5231`, the same pin as the macOS app): its
  `SDL3.xcframework/ios-arm64/SDL3.framework` goes in the app's `Frameworks/`.

`build-ipa.sh` then: puts the game's code where the game workspace takes it (`game/code`: a copy of
`game/stand-in`, or a link to the folder given, removed again afterwards; a `game/code` it did not
make is never touched), runs `cargo build --release --target aarch64-apple-ios -p sb4-game` in
`game/` with `IPHONEOS_DEPLOYMENT_TARGET=16.0` and `SB4_IOS_MOLTENVK_LIB`, and lays out

```text
Payload/CosmicCoop.app/sb4-game              the program (game code + engine + MoltenVK)
                       Info.plist            from ios/Info.plist.in
                       PkgInfo
                       Frameworks/SDL3.framework
                       costumes/             engine only: the files the repository has; with the
                       loading/              game: what sb4 build made there from your files too
```

checks that the program is arm64 for iOS devices (`LC_BUILD_VERSION` platform 2), exports
`_vkGetInstanceProcAddr`, and links nothing from outside the system and the app, and zips
`Payload/` into `ios/build/CosmicCoop-iOS-engine-only-unsigned.ipa` or
`ios/build/CosmicCoop-iOS-PRIVATE-with-game-unsigned.ipa`.

### Signing and installing

The IPA is unsigned. Sideloadly, AltStore/SideStore (free Apple ID: 7-day apps) or `codesign`
with a paid team sign it and the embedded `SDL3.framework`. `ios/entitlements.plist` is empty on
purpose: the game is native code made ahead of time, so it needs no JIT, no `get-task-allow`
(that is a debugging entitlement) and no `dynamic-codesigning`. The default bundle identifier is
`io.github.zaluigi.cosmic-co-op-r.ios` (`--bundle-id` changes it): another app than the old C++
IPA, so the two do not overwrite each other.

On the device, in Files > On My iPhone (or iPad) > Cosmic Co-op, copy the game's extracted files to
`extracted/` (`extracted/sys/main.dol`, `extracted/files/...`), and optionally an HD pack to
`hd/pack/`. The disc image itself is not read on iOS yet.

## Getting the game into the IPA (chosen: CI with your encrypted game program)

The game's code is generated from the player's own disc and is never committed or published. The
choice made (December 2026) is **(A): GitHub Actions builds the IPA from the owner's own game
program, kept encrypted in private storage**, and puts the IPA only in a private draft release.
(B), building on your own Mac (`sb4 recompile extracted`, then `ios/build-ipa.sh --game-code
game/code`), keeps working and needs none of this.

### What `sb4 recompile` needs, and what goes where

- **`sb4 recompile` reads one file of the disc: `sys/main.dol`**, the game's program
  (`tools/sb4/src/main.rs`: `recompile` takes `<main.dol | extracted-dir>` and loads only
  `main.dol`; with a folder it looks for `sys/main.dol`, `DATA/sys/main.dol` or `main.dol`). It
  finds the version by `main.dol`'s SHA-256 in `game/regions/*.map` (in the repository), and only
  when `main.dol` is not one of the four as sold does it read **`sys/boot.bin`** (its first six
  bytes, the game ID). It reads no RELs, no `files/`, and not the disc image: no `.rvz`/`.iso` is
  needed, and no Wii common key. It also reads `game/sb4.cfg` and `game/regions/` from the checkout.
- So the encrypted file is **`sys/main.dol` + `sys/boot.bin` in a tar**: a few MB. `main.dol`'s
  code and data sit in 0x80004000..0x807e3184 (`game/regions/SB4E01.map`), so it is under about
  8 MB; `boot.bin` is 1 KB. (A whole extracted disc in the tar works too, but is gigabytes and
  only those two files are used.)
- **The IPA holds** the program (`sb4-game`: engine + MoltenVK + the code generated from
  `main.dol`), `Info.plist`, `Frameworks/SDL3.framework` and the repository's `costumes/` (and a
  `loading/` folder if the checkout has one). **No file of the disc goes in the IPA.** Its size is
  the engine-only IPA's plus the compiled game code; the first build with the game will tell (the
  engine-only IPA's size is in each run's summary).
- **On the device, `Documents/extracted`** (Files > On My iPhone/iPad > Cosmic Co-op) holds the
  whole extracted disc, `extracted/sys/...` and `extracted/files/...`: the game reads its levels,
  models, sound and text from there while it runs. That is the large part (several GB), and it
  is copied by the player, never built or uploaded by CI. Optionally `Documents/hd/pack` (about
  1.3 GB).

### How the workflow does it

`ios-rust.yml` with `with_game` ticked runs `ios/ci-game-code.sh`, then
`ios/build-ipa.sh --game-code game/code`:

1. Stops at once, building nothing, if `GAME_IMAGE_URL` or `GAME_IMAGE_KEY` is missing (and
   `GAME_REPO_TOKEN`, for a GitHub release URL), saying which secret to add.
2. Builds `sb4` (the recompiler) before anything of the game is on the runner.
3. Downloads the encrypted file: for `https://github.com/<owner>/<repo>/releases/download/<tag>/<file>`
   through GitHub's API with `GAME_REPO_TOKEN` (so a private repository works); any other `https://`
   URL as a plain direct download.
4. Decrypts it with `GAME_IMAGE_KEY` (`openssl enc -d -aes-256-cbc -pbkdf2 -iter 600000 -md sha256`,
   OpenSSL 3), unpacks only `sys/main.dol` and `sys/boot.bin` into a randomly named work folder,
   and says which version it is (the game ID only).
5. `sb4 recompile <work folder> --out game/code`, then deletes the work folder (also on failure).
6. Builds the IPA (`CosmicCoop-iOS-PRIVATE-with-game-unsigned.ipa`) with lints off and the
   compiler's output kept on the runner; what is shown leaves out every quoted source line.
7. Deletes `game/code` and `game/target`, and attaches the IPA to a **draft** release
   `ios-rust-draft-<run>` only: the step refuses any other tag (`ios-latest` above all), refuses a
   tag that exists, and deletes the release if GitHub did not make it a draft. A draft release is
   seen only by people with write access to the repository (here, the owner). There is no Actions
   artifact and no public release.

The logs show no game bytes and no path of the game's files: no `set -x`, the secrets, the URL's
parts and the work folder are masked (`::add-mask::`), `tar` and `curl` run quietly, and `curl`'s
errors do not name the URL. The workflow is `workflow_dispatch` only (plus a push trigger whose
job is skipped; see CI), so no pull request from a fork can reach the secrets.

### Setting it up (once)

On a computer with your extracted game (the folder `sb4 extract`, the setup program or Dolphin's
"Extract Entire Disc" made: it has `sys/main.dol`; Dolphin's may have it under `DATA/sys/`):

**1. Make the encrypted file.** Use OpenSSL 3 (Linux: `openssl`; Windows: Git Bash's `openssl`;
macOS: the system's is LibreSSL, so `brew install openssl@3` and use
`"$(brew --prefix openssl@3)/bin/openssl"`). `openssl version` must say `OpenSSL 3`.

```sh
cd /path/to/the/folder/that/holds/extracted
tar -czf smg2-sys.tgz -C extracted sys/main.dol sys/boot.bin      # Dolphin: -C extracted/DATA
openssl rand -base64 32 > smg2.key                                # the passphrase: keep it in your password manager
openssl enc -aes-256-cbc -pbkdf2 -iter 600000 -md sha256 -salt \
    -pass file:smg2.key -in smg2-sys.tgz -out smg2-sys.tgz.enc
# check it opens and holds the two files:
openssl enc -d -aes-256-cbc -pbkdf2 -iter 600000 -md sha256 -pass file:smg2.key -in smg2-sys.tgz.enc | tar -tzf -
```

The passphrase is the one line in `smg2.key` (its content without the line ending). Delete
`smg2-sys.tgz` afterwards; keep `smg2.key` somewhere safe and never commit it.

**2. Put it in a private repository, as a release asset.**

- https://github.com/new: owner `johnhandy527`, a name such as `cosmic-co-op-game-private`,
  **Private**, Create repository.
- In it: Releases > "Create a new release" (or "Draft a new release"): Choose a tag > type
  `game-v1` > Create new tag; title `game`; drag `smg2-sys.tgz.enc` into the files box; then
  **Publish release** (it stays private, as the repository is; the workflow reads published
  releases only, not drafts).
- Right-click the asset's name on the release page > Copy link. It looks like
  `https://github.com/johnhandy527/cosmic-co-op-game-private/releases/download/game-v1/smg2-sys.tgz.enc`.
  That is `GAME_IMAGE_URL`.

(With the GitHub CLI instead: `gh repo create cosmic-co-op-game-private --private`, then
`gh release create game-v1 smg2-sys.tgz.enc --repo johnhandy527/cosmic-co-op-game-private --title game --notes private`.)

**3. A token that can read only that repository.** https://github.com/settings/personal-access-tokens/new
(Settings > Developer settings > Personal access tokens > Fine-grained tokens > Generate new token):

- Token name `cosmic-co-op game read`; Resource owner `johnhandy527`; Expiration as you like
  (when it expires, the build says so: make a new one and update the secret).
- Repository access: **Only select repositories** > `cosmic-co-op-game-private`.
- Permissions > Repository permissions > **Contents: Read-only** (Metadata: Read-only is added by
  itself). Nothing else.
- Generate token, and copy it (it is shown once). That is `GAME_REPO_TOKEN`.

**4. The three secrets of cosmic-co-op.** https://github.com/johnhandy527/cosmic-co-op/settings/secrets/actions
(the repository's Settings > Secrets and variables > Actions > "New repository secret"), one at a
time:

| Name | Secret |
|---|---|
| `GAME_IMAGE_URL` | the asset link from step 2 |
| `GAME_IMAGE_KEY` | the passphrase, the line in `smg2.key` |
| `GAME_REPO_TOKEN` | the token from step 3 |

(A plain direct-download `https://` URL from any other private storage works as
`GAME_IMAGE_URL` too; `GAME_REPO_TOKEN` is then not needed.)

**5. Build.** Actions > ios-rust > Run workflow > branch `feat/ios-rust` > tick **with_game** >
Run workflow. When it ends, the IPA is on the draft release `ios-rust-draft-<run>` (Releases,
visible to you only while signed in). Sign it and sideload it as above, and copy your extracted
game to `Documents/extracted` on the device.

What to keep in mind: the IPA holds code made from your game, so it must stay private: never
publish that draft release, and do not give anyone write access to `cosmic-co-op` (people with
write access can see draft releases and could change the workflow to read the secrets). Each
build takes a macOS runner for the recompile and the long build of the game's code.

## CI

- `.github/workflows/ios-rust.yml`: `workflow_dispatch` only, `run:` steps only (git for checkout,
  `gh` for the optional upload), `macos-15-intel` by default (input `runner`; Apple Silicon `macos-15` runners were often not acquired at all in December 2026). It builds the engine-only IPA and writes its size and
  SHA-256 to the run's summary. Actions artifacts cannot be uploaded without `uses:`, so with
  `upload_draft` the IPA goes to a draft release `ios-rust-draft-<run>` instead. It never touches
  `ios-latest`. `with_game` builds the IPA with the game from the encrypted `main.dol` of the
  secrets (above) and always uploads it to a draft release only. A push that changes the workflow
  file on `feat/ios-rust` makes a run whose job is skipped: GitHub dispatches only workflows it
  knows, and learns one that is not on the default branch only from a run.
- The old CMake workflows of this fork (`apple-packaging.yml`, `ios-packaging.yml`,
  `ios-port-core.yml`, `linux-toolchain-trial.yml`, `desktop-downloads.yml`) build the v0.9.7 C++
  tree with CMake. v0.9.8 has no `CMakeLists.txt`, so on this tree they fail. They are left as they
  are. Note that `ios-packaging.yml` publishes `ios-latest` on pushes to `main`: on the Rust tree
  it fails before that step, so `ios-latest` keeps the last C++ IPA.
- Upstream's `ci.yml` uses actions by tag (`actions/checkout@v4`, `dtolnay/rust-toolchain@stable`,
  `Swatinem/rust-cache@v2`), which this repository's policy refuses (full commit SHAs only, actions by
  GitHub only): expect `startup_failure` there until it is pinned or rewritten with `run:` steps.

## Remaining work, in order

1. ~~First real link with the iPhoneOS SDK~~: done on CI (2026-12-30, engine only, no fixes needed).
2. Install the engine-only IPA: it should open SDL's window, start Vulkan on MoltenVK and stop
   with "no game files" (the stand-in does not play). Read `Documents/game.log` in Files.
3. Build with the game (set up the secrets above, then run `ios-rust.yml` with `with_game`, or
   build on a Mac with `--game-code`) and run the title screen.
4. Touch controls and the menu on an iPhone and an iPad (safe areas, notch, Home indicator).
5. Background and return (SDL's `WILL_ENTER_BACKGROUND`/`DID_ENTER_FOREGROUND`, saves written),
   audio session, memory warnings.
6. Performance: release profile, LTO, thermal state; MetalFX upscaling.
7. Online co-op from iOS (local-network permission, NAT), then the launcher as the home screen
   and `sb4 ios`.
