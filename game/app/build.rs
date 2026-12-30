//! Gives the game's program file the game's own icon, the one its save file shows (Mario and a
//! Luma): Explorer and the taskbar show it, and the game's window takes it from the program
//! (resource 1).
//!
//! The icon is made from the player's game files, so it is not in the repository:
//! `sb4-launcher --write-game-icon <game folder> game/app/icon.ico` writes it, and the next build
//! of the game puts it in. Without it the game has no icon of its own.

#[path = "../commit.rs"]
mod commit;
#[path = "../../launcher/icon_resource.rs"]
mod icon_resource;

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=../commit.rs");
    println!("cargo:rerun-if-changed=../../launcher/icon_resource.rs");
    icon_resource::embed(std::path::Path::new("icon.ico"));
    commit::tell();
    if std::env::var("CARGO_CFG_TARGET_OS").is_ok_and(|os| os == "ios") {
        link_for_ios();
    }
}

/// iOS: MoltenVK is linked into the program (iOS has no Vulkan loader, and opens no library from
/// outside the app). `SB4_IOS_MOLTENVK_LIB` names the static library, the `ios-arm64` slice of
/// Khronos' `MoltenVK.xcframework` (`ios/build-ipa.sh` sets it). `vkGetInstanceProcAddr` is kept,
/// and found in the program by the renderer. Without it the program links with no Vulkan, and
/// the renderer looks in the app's `Frameworks` for a MoltenVK of its own (and says so).
/// SDL 3 is the app's framework, opened while the program runs: nothing of it is linked.
fn link_for_ios() {
    println!("cargo:rerun-if-env-changed=SB4_IOS_MOLTENVK_LIB");
    println!("cargo:rustc-link-arg=-Wl,-rpath,@executable_path/Frameworks");
    let Some(moltenvk) = std::env::var_os("SB4_IOS_MOLTENVK_LIB").filter(|v| !v.is_empty()) else {
        println!("cargo:warning=SB4_IOS_MOLTENVK_LIB is not set: the program has no Vulkan of its own, and needs Frameworks/MoltenVK.framework in the app");
        return;
    };
    let moltenvk = std::path::PathBuf::from(moltenvk);
    println!("cargo:rerun-if-changed={}", moltenvk.display());
    println!("cargo:rustc-link-arg=-Wl,-u,_vkGetInstanceProcAddr");
    println!("cargo:rustc-link-arg={}", moltenvk.display());
    for framework in ["Metal", "QuartzCore", "IOSurface", "UIKit", "Foundation", "CoreGraphics"] {
        println!("cargo:rustc-link-arg=-Wl,-framework,{framework}");
    }
    println!("cargo:rustc-link-arg=-lc++");
}
