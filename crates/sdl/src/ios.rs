//! The start of the game on iOS. UIKit runs an app from its own main thread, which SDL takes over
//! with `SDL_RunApp`: the program's `main` hands it the function that runs the game, and SDL calls
//! it once the app has finished launching, on that thread. The game (`game/app/src/ios.rs`) starts
//! so.
//!
//! An iOS app may write only in its own container. Settings, saves and the log go to its
//! `Documents` folder, which the Files app shows (On My iPhone, Cosmic Co-op) when the app's
//! `Info.plist` says `UIFileSharingEnabled` and `LSSupportsOpeningDocumentsInPlace`
//! (`ios/Info.plist.in`): that is where the player copies the game's files in, and takes saves out.

use std::ffi::{c_char, c_int, c_void};
use std::fs::File;
use std::os::fd::AsRawFd;
use std::path::PathBuf;

/// The function SDL runs as the app's main, as `SDL_main_func` declares it.
pub type MainFn = unsafe extern "C" fn(c_int, *mut *mut c_char) -> c_int;

unsafe extern "C" {
    fn dup2(from: c_int, to: c_int) -> c_int;
}

/// The app's `Documents` folder: `$HOME/Documents`, `HOME` being the app's container.
pub fn documents() -> Option<PathBuf> {
    std::env::var_os("HOME").filter(|h| !h.is_empty()).map(|home| PathBuf::from(home).join("Documents"))
}

/// Runs `main` as the app's main function through `SDL_RunApp`, which starts UIKit and returns
/// only when the app ends (if ever: iOS usually ends an app without returning). `argc`/`argv` are
/// the process's own, as `main` received them.
///
/// # Safety
/// Call once, from the process's `main`, on its first thread; `argv` holds `argc` C strings.
pub unsafe fn run_app(argc: c_int, argv: *mut *mut c_char, main: MainFn) -> c_int {
    type RunApp = unsafe extern "C" fn(c_int, *mut *mut c_char, MainFn, *mut c_void) -> c_int;
    // SAFETY: declared as SDL_main.h declares it.
    let run = match unsafe { crate::function::<RunApp>(b"SDL_RunApp\0") } {
        Ok(run) => run,
        Err(e) => {
            say!("[sdl] {e}");
            return 1;
        }
    };
    // SAFETY: as the caller promises.
    unsafe { run(argc, argv, main, std::ptr::null_mut()) }
}

/// Points settings at the app's `Documents` (they follow `XDG_CONFIG_HOME`, as on Linux), makes it
/// the working folder, and sends what the program prints to `log` there (Xcode's console is not
/// there on a sideloaded app). Returns the folder.
///
/// # Safety
/// Nothing of the program has started a thread of its own yet (the environment is changed).
pub unsafe fn start(log: &str) -> Option<PathBuf> {
    let documents = documents()?;
    let _ = std::fs::create_dir_all(&documents);
    // SAFETY: as the caller promises.
    unsafe { std::env::set_var("XDG_CONFIG_HOME", &documents) };
    let _ = std::env::set_current_dir(&documents);
    if let Ok(file) = File::create(documents.join(log)) {
        // SAFETY: both descriptors are open; the file stays open as stdout and stderr.
        unsafe {
            dup2(file.as_raw_fd(), 1);
            dup2(file.as_raw_fd(), 2);
        }
    }
    Some(documents)
}
