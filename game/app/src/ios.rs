//! The game on iOS: one program in the app, with the generated game code linked into it (iOS loads
//! no code from outside the signed app, so there is no game library to open as on Android). UIKit
//! must own the first thread, so `main` is the C one: it hands the game to `SDL_RunApp`, which
//! calls [`game`] on that thread once the app has launched (see `sb4_sdl::ios`).
//!
//! Settings, saves (`nand`), the log and the player's game files are in the app's `Documents`,
//! which the Files app shows: the game's files go in `Documents/extracted` (`sys/main.dol` and
//! `files/`), an HD texture pack in `Documents/hd/pack`.
use std::ffi::{c_char, c_int};
use std::path::PathBuf;
use std::process::ExitCode;

/// The HD texture pack, relative to `Documents`.
const HD_PACK: &str = "hd/pack";
const HD_PACK_VAR: &str = "SB4_HD_PACK";
const LOG_FILE: &str = "game.log";

/// The process's entry point (the crate is `no_main` on iOS).
///
/// # Safety
/// Called by the system as C's `main`, with the process's arguments.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn main(argc: c_int, argv: *mut *mut c_char) -> c_int {
    // Rust's own start would have done this: a write to a connection the other end closed (the
    // co-op server, a peer) fails with an error instead of ending the app.
    // SAFETY: before any thread of the program's own.
    unsafe { libc::signal(libc::SIGPIPE, libc::SIG_IGN) };
    // SAFETY: the process's own arguments, from its first thread.
    unsafe { sb4_sdl::ios::run_app(argc, argv, game) }
}

/// The game, as SDL runs it once UIKit has started the app.
unsafe extern "C" fn game(_argc: c_int, _argv: *mut *mut c_char) -> c_int {
    // SAFETY: nothing of the game has started yet.
    let documents = unsafe { sb4_sdl::ios::start(LOG_FILE) };
    let pack = documents.as_ref().map(|d| d.join(HD_PACK)).filter(|pack| pack.is_dir());
    if let Some(pack) = pack.filter(|_| std::env::var_os(HD_PACK_VAR).is_none()) {
        // SAFETY: before the game starts any thread of its own.
        unsafe { std::env::set_var(HD_PACK_VAR, pack) };
    }
    if super::main() == ExitCode::SUCCESS { 0 } else { 1 }
}

/// Where the player puts the game's extracted files: `Documents/extracted`.
pub fn game_files() -> Option<PathBuf> {
    sb4_sdl::ios::documents().map(|d| d.join("extracted"))
}

/// The console's storage (saves): `Documents/nand`. The app's bundle cannot be written to.
pub fn nand() -> Option<PathBuf> {
    sb4_sdl::ios::documents().map(|d| d.join("nand"))
}
