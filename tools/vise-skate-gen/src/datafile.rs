//! The plugin's runtime data files (skate_previews.bin, ramp_models.bin, park_rails.bin): the writer of
//! tools/gen/skate_datafile.py (format in its docstring; the reader is src/skate_data.cpp). 32-byte header (magic,
//! version 1, header size, game image size + timestamp, entry count, payload size, CRC-32), little-endian payload.

use anyhow::{Context, Result};
use std::path::Path;

#[derive(Default)]
pub struct Writer {
    pub b: Vec<u8>,
}
impl Writer {
    pub fn u8(&mut self, v: u8) {
        self.b.push(v)
    }
    pub fn i8(&mut self, v: i8) {
        self.b.push(v as u8)
    }
    pub fn u16(&mut self, v: u16) {
        self.b.extend(v.to_le_bytes())
    }
    pub fn u32(&mut self, v: u32) {
        self.b.extend(v.to_le_bytes())
    }
    pub fn u64(&mut self, v: u64) {
        self.b.extend(v.to_le_bytes())
    }
    /// A float from its decimal text (the Python's `w.f32('%.3f' % v)`: float(text) packed as binary32).
    pub fn f32t(&mut self, text: &str) {
        self.b.extend((text.trim_end_matches('f').parse::<f64>().unwrap() as f32).to_le_bytes())
    }
    pub fn str(&mut self, s: &str) {
        self.u16(u16::try_from(s.len()).expect("string too long"));
        self.b.extend(s.as_bytes())
    }
    pub fn raw(&mut self, d: &[u8]) {
        self.b.extend(d)
    }
}

pub fn crc32(d: &[u8]) -> u32 {
    let mut c = flate2::Crc::new();
    c.update(d);
    c.sum()
}

/// skate_datafile.write_file: header + payload (via a .tmp file), returns the file size. The build was checked when
/// the game was opened (game.rs), so the header carries 1.0.2.1's values.
pub fn write_file(path: &Path, magic: &[u8; 4], count: u32, payload: &[u8]) -> Result<usize> {
    let mut h = Vec::with_capacity(32 + payload.len());
    h.extend(magic);
    h.extend(1u16.to_le_bytes());
    h.extend(32u16.to_le_bytes());
    h.extend(crate::IMAGE_SIZE.to_le_bytes());
    h.extend(crate::TIMESTAMP.to_le_bytes());
    h.extend(count.to_le_bytes());
    h.extend((payload.len() as u32).to_le_bytes());
    h.extend(crc32(payload).to_le_bytes());
    h.extend([0u8; 4]);
    h.extend(payload);
    if let Some(d) = path.parent() {
        std::fs::create_dir_all(d)?;
    }
    let tmp = path.with_extension("bin.tmp");
    std::fs::write(&tmp, &h).with_context(|| format!("writing {}", tmp.display()))?;
    std::fs::rename(&tmp, path)?;
    Ok(h.len())
}
