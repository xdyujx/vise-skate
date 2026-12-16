// Written by worthlessnorms for GTA VI (vise-skate): --background (Apache-2.0, see NOTICE).
//! `--background`: every thread of the generator (the main thread and the rayon pool's) runs in Windows background
//! mode (`THREAD_MODE_BACKGROUND_BEGIN`: low CPU and IO priority; it does not lower the pages' priority), as the
//! runtime starts `prop-bake` while the game loads (prop_bake_job.rs).
//!
//! Not the process mode (`PROCESS_MODE_BACKGROUND_BEGIN`): measured on the real bake with no game running, it kept the
//! working set near 32 MB, so the 2 GB bake soft-faulted its way through: 300.9 s and 13 min of CPU instead of 9.3 s
//! and about 16 s. The thread mode took 9.3 s with the same CPU when nothing competes.

/// `GetLastError` when the thread already is in background mode (ERROR_THREAD_MODE_ALREADY_BACKGROUND).
#[cfg(test)]
pub const ALREADY_BACKGROUND: u32 = 400;
const THREAD_MODE_BACKGROUND_BEGIN: i32 = 0x0001_0000;
#[cfg(test)]
const THREAD_MODE_BACKGROUND_END: i32 = 0x0002_0000;

#[cfg(windows)]
fn set(mode: i32) -> Result<(), u32> {
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetCurrentThread() -> isize;
        fn SetThreadPriority(thread: isize, priority: i32) -> i32;
        fn GetLastError() -> u32;
    }
    if unsafe { SetThreadPriority(GetCurrentThread(), mode) } != 0 { Ok(()) } else { Err(unsafe { GetLastError() }) }
}

#[cfg(not(windows))]
fn set(_: i32) -> Result<(), u32> {
    Ok(())
}

/// The calling thread enters background mode (Err: the Windows error code).
pub fn begin() -> Result<(), u32> {
    set(THREAD_MODE_BACKGROUND_BEGIN)
}

#[cfg(test)]
fn end() -> Result<(), u32> {
    set(THREAD_MODE_BACKGROUND_END)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn background_mode_begins_once_and_ends() {
        let first = begin();
        let again = begin();
        let ended = end();

        // the second begin is refused because the thread already is in background mode
        assert!(first.is_ok(), "{first:?}");
        assert_eq!(again, Err(ALREADY_BACKGROUND));
        assert!(ended.is_ok(), "{ended:?}");
    }
}
