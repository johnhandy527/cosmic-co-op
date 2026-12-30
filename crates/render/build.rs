//! `cfg(phone)`: a system whose game window is a touch screen with the controls drawn over the
//! picture, and an app the system may send to the background and take its surface from: Android
//! and iOS. What only one of them does (Android's Back key, its `ANativeWindow`) keeps its own
//! `target_os`.

fn main() {
    println!("cargo::rerun-if-changed=build.rs");
    println!("cargo::rustc-check-cfg=cfg(phone)");
    let os = std::env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    if os == "android" || os == "ios" {
        println!("cargo::rustc-cfg=phone");
    }
}
