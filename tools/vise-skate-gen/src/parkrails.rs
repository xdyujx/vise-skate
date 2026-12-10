use crate::game::Game;
use crate::Progress;
use anyhow::Result;
use std::path::Path;

pub fn run(_game: &Game, _gen: &Path, _prog: &Progress) -> Result<()> {
    anyhow::bail!("not yet")
}
