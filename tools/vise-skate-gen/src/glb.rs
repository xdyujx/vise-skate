//! glTF binaries from `vicerpf convert` (the drawable -> glb converter lives in the vicerpf tool, not in vicerpf-core:
//! the previews and park-rails steps run vicerpf.exe for it, as the Python did, into the same cache folders).

use anyhow::{bail, Context, Result};
use serde_json::Value;
use std::path::{Path, PathBuf};

/// VISE_SKATE_VICERPF, else vicerpf.exe on PATH (skate_paths.VICERPF).
pub fn vicerpf() -> PathBuf {
    std::env::var_os("VISE_SKATE_VICERPF").filter(|v| !v.is_empty()).map_or_else(|| PathBuf::from("vicerpf.exe"), PathBuf::from)
}

/// `vicerpf convert [args] <game>/<entry> -o <out>` (cwd = generated/work), unless `<out>/<entry>.glb` exists.
pub fn convert(game_dir: &Path, gen: &Path, entry: &str, out: &Path, exe_arg: bool) -> Result<Option<PathBuf>> {
    let p = entry.split('/').fold(out.to_path_buf(), |p, s| p.join(s));
    let p = p.with_file_name(format!("{}.glb", p.file_name().unwrap().to_string_lossy()));
    if !p.exists() {
        let work = gen.join("work");
        std::fs::create_dir_all(&work)?;
        let game = game_dir.to_string_lossy().replace('\\', "/");
        let mut c = std::process::Command::new(vicerpf());
        c.arg("convert");
        if exe_arg {
            c.arg("--exe").arg(game_dir.join("game_scarlett_master.exe"));
        }
        c.arg(format!("{game}/{entry}")).arg("-o").arg(out).current_dir(&work);
        let r = c.output().with_context(|| format!("running {} (VISE_SKATE_VICERPF)", vicerpf().display()))?;
        if !p.exists() {
            eprintln!("vicerpf convert {entry}: {}", String::from_utf8_lossy(&r.stderr).trim());
        }
    }
    Ok(p.exists().then_some(p))
}

pub struct Glb {
    pub j: Value,
    pub bin: Vec<u8>,
}

impl Glb {
    pub fn load(path: &Path) -> Result<Glb> {
        let raw = std::fs::read(path).with_context(|| format!("reading {}", path.display()))?;
        let u32at = |o: usize| u32::from_le_bytes(raw[o..o + 4].try_into().unwrap()) as usize;
        let clen = u32at(12);
        let j: Value = serde_json::from_slice(&raw[20..20 + clen])?;
        let bo = 20 + clen;
        if raw.len() < bo + 8 {
            bail!("{}: no binary chunk", path.display());
        }
        let blen = u32at(bo);
        Ok(Glb { j, bin: raw[bo + 8..(bo + 8 + blen).min(raw.len())].to_vec() })
    }

    /// A bufferView's bytes and byteStride (0 = none).
    pub fn view(&self, i: usize) -> Option<(&[u8], usize)> {
        let bv = &self.j["bufferViews"][i];
        let o = bv["byteOffset"].as_u64().unwrap_or(0) as usize;
        let n = bv["byteLength"].as_u64()? as usize;
        Some((self.bin.get(o..o + n)?, bv["byteStride"].as_u64().unwrap_or(0) as usize))
    }

    /// An accessor's elements as f64 (floats widened from binary32, integers as they are).
    pub fn acc(&self, i: usize) -> Option<Vec<Vec<f64>>> {
        let a = &self.j["accessors"][i];
        let (buf, stride) = self.view(a["bufferView"].as_u64()? as usize)?;
        let off = a["byteOffset"].as_u64().unwrap_or(0) as usize;
        let (ct, sz) = match a["componentType"].as_u64()? {
            5126 => (0, 4),
            5125 => (1, 4),
            5123 => (2, 2),
            5121 => (3, 1),
            _ => return None,
        };
        let n = match a["type"].as_str()? {
            "SCALAR" => 1,
            "VEC2" => 2,
            "VEC3" => 3,
            "VEC4" => 4,
            _ => return None,
        };
        let stride = if stride == 0 { sz * n } else { stride };
        (0..a["count"].as_u64()? as usize)
            .map(|k| {
                (0..n)
                    .map(|c| {
                        let q = off + k * stride + c * sz;
                        let b = buf.get(q..q + sz)?;
                        Some(match ct {
                            0 => f32::from_le_bytes(b.try_into().unwrap()) as f64,
                            1 => u32::from_le_bytes(b.try_into().unwrap()) as f64,
                            2 => u16::from_le_bytes(b.try_into().unwrap()) as f64,
                            _ => b[0] as f64,
                        })
                    })
                    .collect()
            })
            .collect()
    }
}
