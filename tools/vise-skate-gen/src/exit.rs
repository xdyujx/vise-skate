// Written by worthlessnorms for GTA VI (vise-skate): the input-error exit code (Apache-2.0, see NOTICE).
//! The exit code: `svwc::prop_cache::BAKE_INPUT_ERROR_EXIT` when the error is one of the inputs or data (a bad argument,
//! no game in the folder, a wrong game build, a missing or malformed names list or placement index), which the same
//! inputs repeat, so the runtime does not run its bake again until they change; 1 for everything else (a transient
//! IO error, a write that failed). A crash or an out-of-memory end never comes here: Windows gives it its own status.

use std::io::ErrorKind;

/// The marker on an error that is one of the inputs.
#[derive(Debug)]
pub struct InputError;

impl std::fmt::Display for InputError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("an input or data error")
    }
}

impl std::error::Error for InputError {}

/// `e` marked as an input error, unless it comes from an IO error that can pass (access, sharing, out of memory,
/// interrupted, ...): only a file that is not there or does not read as what it should be is an input.
pub fn input(e: anyhow::Error) -> anyhow::Error {
    let transient = e.chain().filter_map(|c| c.downcast_ref::<std::io::Error>()).any(|io| !matches!(io.kind(), ErrorKind::NotFound | ErrorKind::InvalidData | ErrorKind::InvalidInput | ErrorKind::UnexpectedEof));
    if transient { e } else { e.context(InputError) }
}

/// The process's exit code for `e`: input errors get their own (65), so the runtime's failed-bake memo remembers only
/// deterministic failures.
pub fn code(e: &anyhow::Error) -> i32 {
    if e.downcast_ref::<InputError>().is_some() { svwc::prop_cache::BAKE_INPUT_ERROR_EXIT } else { 1 }
}

#[cfg(test)]
mod tests {
    use super::*;
    use anyhow::anyhow;
    use std::io::{Error, ErrorKind};

    #[test]
    fn an_input_error_exits_with_the_input_code() {
        assert_eq!(code(&input(anyhow!("wrong game build"))), svwc::prop_cache::BAKE_INPUT_ERROR_EXIT);
        assert_eq!(code(&input(anyhow!("wrong game build")).context("opening the game")), svwc::prop_cache::BAKE_INPUT_ERROR_EXIT);
    }

    #[test]
    fn a_missing_or_malformed_file_is_an_input_error() {
        for kind in [ErrorKind::NotFound, ErrorKind::InvalidData, ErrorKind::UnexpectedEof] {
            let e = anyhow::Error::new(Error::from(kind)).context("reading names.txt");
            assert_eq!(code(&input(e)), svwc::prop_cache::BAKE_INPUT_ERROR_EXIT, "{kind:?}");
        }
    }

    #[test]
    fn a_transient_io_error_is_not_an_input_error() {
        for kind in [ErrorKind::PermissionDenied, ErrorKind::OutOfMemory, ErrorKind::Interrupted, ErrorKind::Other] {
            let e = anyhow::Error::new(Error::from(kind)).context("reading the game exe");
            assert_eq!(code(&input(e)), 1, "{kind:?}");
        }
    }

    #[test]
    fn any_other_error_exits_1() {
        assert_eq!(code(&anyhow!("writing props.svpm failed")), 1);
    }
}
