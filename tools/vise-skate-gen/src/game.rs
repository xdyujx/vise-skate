//! The game dump read in memory through vicerpf-core: every archive (nested ones included) opened once, entries named
//! from the user's vicerpf names list, as `vicerpf find` / `vicerpf extract` show them (so container paths and file
//! names match what the Python generators saw on disk).

use anyhow::{bail, Context, Result};
use rayon::prelude::*;
use std::path::{Path, PathBuf};
use vicerpf_core::{exe::Exe, names::Names, rpf::Archive, rpf::Entry};

pub struct Game {
    pub dir: PathBuf,
    pub exe: Exe,
    pub names: Names,
}

impl Game {
    pub fn open(dir: &Path, names: Option<PathBuf>) -> Result<Game> {
        let exe_path = dir.join("game_scarlett_master.exe");
        if !exe_path.is_file() {
            bail!("{} not found (the game dump folder holds game_scarlett_master.exe and the .rpf archives)", exe_path.display());
        }
        check_build(&exe_path)?;
        let exe = Exe::load(&exe_path)?;
        let names = Names::load(names.or_else(Names::default_path))?;
        if names.len() == 0 {
            bail!("the vicerpf names list is empty or missing (VICERPF_NAMES or %LOCALAPPDATA%\\vicerpf\\names.txt; build it once with `vicerpf names build <game>`)");
        }
        Ok(Game { dir: dir.to_path_buf(), exe, names })
    }

    /// The shown name of an entry: its name (or 16 hex digits) plus its type's extension (vicerpf's Ctx::name).
    pub fn name(&self, e: &Entry) -> String {
        let ext = e.ty.and_then(|t| self.exe.ext(t));
        let base = match self.names.get(e.name) {
            Some(n) => n.to_string(),
            None => format!("{:016x}", e.name),
        };
        match ext {
            Some(x) => format!("{base}.{x}"),
            None => base,
        }
    }

    /// Every archive under the game folder, nested ones included, labelled like vicerpf (`levels.rpf/levels/...`).
    /// `top` limits the top-level files (e.g. ["levels.rpf"]); empty = all.
    pub fn archives(&self, top: &[&str]) -> Result<Vec<Archive>> {
        let mut files = Vec::new();
        let mut stack = vec![self.dir.clone()];
        while let Some(d) = stack.pop() {
            for f in std::fs::read_dir(&d).with_context(|| format!("reading {}", d.display()))? {
                let p = f?.path();
                if p.is_dir() {
                    stack.push(p)
                } else if p.extension().is_some_and(|x| x.eq_ignore_ascii_case("rpf")) {
                    files.push(p)
                }
            }
        }
        files.sort();
        let tops: Vec<Archive> = files
            .par_iter()
            .filter_map(|f| {
                let rel = f.strip_prefix(&self.dir).unwrap_or(f).to_string_lossy().replace('\\', "/");
                if !top.is_empty() && !top.iter().any(|t| rel.eq_ignore_ascii_case(t)) {
                    return None;
                }
                match Archive::open(&self.exe, f) {
                    Ok(mut a) => {
                        a.label = rel;
                        Some(a)
                    }
                    Err(e) => {
                        eprintln!("{rel}: {e:#}");
                        None
                    }
                }
            })
            .collect();
        let mut all = Vec::new();
        for a in tops {
            self.nested_all(a, &mut all);
        }
        Ok(all)
    }

    /// The decoded bytes of one entry by its vicerpf path (`levels.rpf/levels/.../x.rpf/name.zdr`), opening only the
    /// archives on the way; None when no entry has that name (e.g. a names list without it).
    pub fn read_path(&self, path: &str) -> Result<Option<(Vec<u8>, Entry)>> {
        let Some(i) = path.find(".rpf/") else { bail!("{path}: not an archive path") };
        let top = &path[..i + 4];
        let f = self.dir.join(top);
        if !f.is_file() {
            return Ok(None);
        }
        let mut a = Archive::open(&self.exe, &f)?;
        a.label = top.to_string();
        let mut rest = &path[i + 5..];
        loop {
            let mut next = None;
            for e in &a.entries {
                let n = self.name(e);
                if n == rest {
                    return Ok(Some((a.read(&self.exe, e)?, e.clone())));
                }
                if rest.len() > n.len() && rest.starts_with(&n) && rest.as_bytes()[n.len()] == b'/' && a.is_archive(e) {
                    next = Some((e.clone(), n.len()));
                    break;
                }
            }
            let Some((e, len)) = next else { return Ok(None) };
            a = a.nested(&self.exe, &e, &rest[..len])?;
            rest = &rest[len + 1..];
        }
    }

    fn nested_all(&self, a: Archive, all: &mut Vec<Archive>) {
        let inner: Vec<Archive> = a
            .entries
            .par_iter()
            .filter(|e| a.is_archive(e))
            .filter_map(|e| match a.nested(&self.exe, e, &self.name(e)) {
                Ok(x) => Some(x),
                Err(err) => {
                    eprintln!("{}/{}: {err:#}", a.label, self.name(e));
                    None
                }
            })
            .collect();
        all.push(a);
        for i in inner {
            self.nested_all(i, all);
        }
    }
}

/// PE image size 0x0B06D000 + timestamp 1794606036 = build 1.0.2.1.
fn check_build(exe: &Path) -> Result<()> {
    use std::io::Read;
    let mut b = vec![0u8; 4096];
    std::fs::File::open(exe)?.read_exact(&mut b)?;
    let pe = u32::from_le_bytes(b[0x3C..0x40].try_into().unwrap()) as usize;
    let stamp = u32::from_le_bytes(b[pe + 8..pe + 12].try_into().unwrap());
    let size = u32::from_le_bytes(b[pe + 24 + 56..pe + 24 + 60].try_into().unwrap());
    if size != crate::IMAGE_SIZE || stamp != crate::TIMESTAMP {
        bail!("{} is not build 1.0.2.1 (image size 0x{size:X}, timestamp {stamp})", exe.display());
    }
    Ok(())
}
