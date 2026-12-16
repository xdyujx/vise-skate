// Written by worthlessnorms for GTA VI (vise-skate): prop-bake's exit codes (Apache-2.0, see NOTICE).
//! The runtime remembers a failed bake only when the generator exits with `BAKE_INPUT_ERROR_EXIT` (its inputs or
//! data are wrong: the same inputs fail again). These run the built generator.

use std::process::Command;

fn bake(args: &[&str]) -> i32 {
    let out = Command::new(env!("CARGO_BIN_EXE_vise-skate-gen")).arg("prop-bake").args(args).output().unwrap();
    out.status.code().unwrap()
}

fn scratch(name: &str) -> std::path::PathBuf {
    let d = std::env::temp_dir().join(format!("vsg-exit-{name}-{}", std::process::id()));
    std::fs::create_dir_all(&d).unwrap();
    d
}

#[test]
fn a_game_folder_without_the_game_is_an_input_error() {
    let d = scratch("nogame");
    let out = d.join("props.svpm");

    let code = bake(&["--game", d.to_str().unwrap(), "--names", d.join("names.txt").to_str().unwrap(), "--out", out.to_str().unwrap()]);

    assert_eq!(code, svwc::prop_cache::BAKE_INPUT_ERROR_EXIT);
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn a_wrong_game_build_is_an_input_error() {
    let d = scratch("wrongbuild");
    std::fs::write(d.join("game_scarlett_master.exe"), b"MZ, not the game").unwrap();
    let out = d.join("props.svpm");

    let code = bake(&["--game", d.to_str().unwrap(), "--names", d.join("names.txt").to_str().unwrap(), "--out", out.to_str().unwrap()]);

    assert_eq!(code, svwc::prop_cache::BAKE_INPUT_ERROR_EXIT);
    let _ = std::fs::remove_dir_all(&d);
}

#[test]
fn an_unknown_argument_is_an_input_error() {
    assert_eq!(bake(&["--no-such-flag"]), svwc::prop_cache::BAKE_INPUT_ERROR_EXIT);
}
