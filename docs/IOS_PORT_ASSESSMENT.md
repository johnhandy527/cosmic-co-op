# iOS Portability Assessment

**Reviewed:** `main` at `9aa9c86958afb264a6bc17fbf38596c4d01ff7ae` (v0.9.7)  
**Branch:** `ios-port`  
**Scope:** source-level triage only; no iOS build or runtime validation has been performed.

## Executive summary

There is a meaningful portable C++ core, but this is not a matter of adding an Xcode project around the existing executable. The best path is to preserve the guest-machine/emulation and co-op logic, introduce platform boundaries for host services and rendering/input, and build an iOS-native app shell. The first Apple Silicon/iOS build should use the PowerPC interpreter and omit Windows-only desktop features; the existing x86-64 JIT cannot run on iPhone/iPad CPUs.

## Reuse assessment

| Area | Candidate code | Assessment | Work needed |
|---|---|---|---|
| Guest CPU, memory and DOL loading | `runtime/cpu.hpp`, `runtime/memory.hpp`, `runtime/ppc/interpreter.*`, `runtime/dol.*`, `runtime/machine.*` | **High reuse** | Keep guest state and interpreter independent of desktop UI. Audit host-endian/alignment assumptions and replace host-specific helpers where found. |
| Lifted game code | `tools/dol2cpp.py`, generated recompilation sources | **High, conditional** | Generated C++ is the core game implementation and is produced from the user's own SB4E01 `main.dol`. Validate generated output with Apple Clang/arm64; keep the DOL out of the repository and distribution. |
| Co-op/gameplay logic | `runtime/coop_*.cpp`, `runtime/characters.*`, `runtime/qol_hooks.cpp`, `runtime/voice_pack.*`, `runtime/mods.*` | **High reuse** | Mostly ordinary C++; audit filesystem, threading and timing assumptions. Preserve protocol compatibility and test on-device networking. |
| ENet transport | `runtime/coop_net.*`, `runtime/enet_send_hook.c`, ENet dependency | **Medium-high** | ENet has a POSIX path, but CMake currently compiles both `unix.c` and `win32.c`; make source selection explicit and validate iOS sockets, backgrounding and local-network permission behavior. |
| GX graphics semantics/software renderer | `runtime/gx/common.*`, `fifo.*`, `soft_renderer.*`, `texture.*`, `tev_specializer.*` | **High for semantics; renderer path needs work** | Keep GX state/TEV logic. The software renderer is a fallback/reference path; profile it on mobile before choosing it as the shipping renderer. |
| SDL GPU renderer | `runtime/gx/gpu_renderer.*`, `src/gpu_canvas.*`, SDL3 GPU | **Medium** | Current device/shader selection is Vulkan-first off Windows and shader upload expects SPIR-V except Windows HLSL/DXBC. iOS needs an explicitly supported SDL GPU Metal path and Metal-compatible shader artifacts; verify SDL3's iOS GPU support at the pinned version before committing to this route. Otherwise add a Metal backend. |
| SDL UI and desktop shell | `src/main.cpp`, `src/launcher.*`, `src/title_menu.*`, `src/join_screen.*`, ImGui/SDL | **Low as-is** | `main.cpp` owns desktop window/event-loop setup, keyboard/gamepad/mouse handling, file-drop flows and GPU creation. Build a UIKit/SwiftUI or SDL iOS app lifecycle shell, touch-first UI and safe-area/orientation handling; selectively reuse model/state logic, not the desktop event loop. |
| Input | `src/input_binds.*`, `src/wii_remote.*`, SDL gamepad/HID | **Medium** | Reuse mapping and Wii Remote parsing where useful. Replace keyboard/mouse defaults with touch controls and GameController support; SDL HID/Wii Remote discovery is not a sensible iOS baseline and needs a capability-gated optional path. |
| File/game-data import and saves | `src/disc_image.*`, `src/disc_archive.*`, `src/launcher.*`, `src/save_*.*` | **Medium** | Save/profile serialization and archive/DOL parsing are candidates. Replace Windows DolphinTool process discovery and drag/drop with Files document-picker/security-scoped URL import and app-container storage. |
| Platform services | `src/updater.*`, `src/crash_report.*`, `src/discord_presence.*`, `runtime/critical.*` | **Low as-is** | Updater is explicitly a no-op outside Windows; Windows uses WinHTTP/BCrypt. Discord RPC uses Windows named pipes and is a no-op elsewhere. Use iOS distribution/update conventions, OSLog/crash facilities and an iOS-appropriate Discord integration or omit these features initially. |
| PPC JIT | `runtime/ppc/jit.*`, xbyak | **Not reusable on iOS arm64** | JIT emits x86-64 machine code through Xbyak. Ship interpreter-only first; consider an AArch64 JIT only after correctness/performance measurements and a separate design. Also account for iOS executable-memory/JIT entitlements and App Store policy before pursuing it. |

## Build-system blockers

1. `CMakeLists.txt` is currently a single Windows desktop executable target. It unconditionally fetches xbyak and applies SDL D3D12/Vulkan source patches during configure.
2. The Windows-only system libraries (`dwmapi`, `dbghelp`, `dxgi`, `winhttp`, `bcrypt`) are conditionally linked, but their associated features are mostly Windows-only stubs elsewhere.
3. The JIT source is included in `g2c_runtime` unconditionally and includes Xbyak. Make it an x86-64-only source/feature and select the interpreter on arm64.
4. ENet source selection and platform compile definitions need to distinguish Windows, desktop POSIX and iOS rather than treating every non-Windows platform alike.
5. Add a reusable core library target first; keep SDL/UI/app packaging in a separate platform target. Do not create the Xcode project until this split and dependency configuration are proven with an iOS toolchain build.

## Recommended implementation order

1. **Portability boundary:** split `g2c_core` (guest CPU, memory, DOL/recomp, gameplay/co-op) from `g2c_platform` (SDL, GPU, input, filesystem, dialogs, updater, crash reporting).
2. **arm64 interpreter build:** exclude Xbyak/JIT, compile core and generated code with Apple Clang, and run interpreter/self-tests on an iOS simulator/device.
3. **Minimal iOS host:** SDL3 iOS lifecycle or a thin native app host; show a frame, handle suspend/resume, orientation, touch and controller input.
4. **Graphics proof:** test SDL GPU Metal and shader compilation with representative GX shaders; only then settle the renderer architecture.
5. **Data and persistence:** import user-owned game data through Files, store it in the app sandbox, and test save/profile persistence.
6. **Online co-op:** validate ENet networking, local-network permission prompts, reconnect behavior and background/foreground transitions.
7. **Only then:** scaffold/sign the Xcode app target, configure bundle identifiers, entitlements, assets, provisioning and IPA export.

## Initial acceptance gates

- Apple Clang builds the interpreter/core and generated game code for arm64 without Windows headers or x86-64 JIT symbols.
- Interpreter self-tests and DOL boot pass on simulator/device using user-supplied game data.
- A representative scene renders through the selected Metal path at a stable frame rate.
- Touch and a supported controller can complete the opening gameplay loop.
- Save data survives app relaunch; network sessions recover correctly from app suspension.
- No copyrighted game data/assets are added to the repository or packaged in the app.

## Files examined

`CMakeLists.txt`, `docs/DEVELOPMENT.md`, `src/main.cpp`, `src/launcher.cpp`, `src/input_binds.cpp`, `src/wii_remote.cpp`, `src/updater.cpp`, `src/discord_presence.cpp`, `runtime/cpu.hpp`, `runtime/coop_net.cpp`, `runtime/machine.cpp`, `runtime/gx/backend.hpp`, `runtime/gx/gpu_renderer.cpp`, `runtime/gx/soft_renderer.cpp`, `runtime/ppc/jit.cpp`, `runtime/ppc/interpreter.cpp`, `runtime/hle/ios.cpp`, and `runtime/dol.cpp`.

This is a targeted source review, not a full compile audit: dependency internals, every platform call site, generated code, and device behavior remain to be checked during implementation.
