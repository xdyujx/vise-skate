//! The Windows Compression API (cabinet.dll) in buffer mode, as the plugin reads the tiles (world_cache.cpp,
//! Cabinet.lib): COMPRESS_ALGORITHM_XPRESS_HUFF = 4, COMPRESS_ALGORITHM_LZMS = 5. Same calls as the Python generator's
//! ctypes code, so the stored bytes are the same.

use anyhow::{bail, Result};

pub const NONE: u32 = 0;
pub const XPRESS_HUFF: u32 = 4;
pub const LZMS: u32 = 5;

#[cfg(windows)]
pub fn compress(data: &[u8], algo: u32) -> Result<Vec<u8>> {
    use windows_sys::Win32::Storage::Compression::*;
    unsafe {
        let mut h: COMPRESSOR_HANDLE = std::ptr::null_mut();
        if CreateCompressor(algo, std::ptr::null(), &mut h) == 0 {
            bail!("CreateCompressor({algo}) failed: {}", std::io::Error::last_os_error());
        }
        struct Close(COMPRESSOR_HANDLE);
        impl Drop for Close {
            fn drop(&mut self) {
                unsafe { CloseCompressor(self.0) };
            }
        }
        let _c = Close(h);
        // the input in a buffer with 4 KiB of zeros after it (passed with its exact length): the Python generator's
        // ctypes call faulted reading a few bytes past an exactly sized buffer (2026-12-09)
        let mut src = Vec::with_capacity(data.len() + 4096);
        src.extend_from_slice(data);
        src.resize(data.len() + 4096, 0);
        let data = &src[..data.len()];
        let mut need: usize = 0;
        Compress(h, data.as_ptr() as _, data.len(), std::ptr::null_mut(), 0, &mut need);
        if need == 0 {
            bail!("Compress size query failed: {}", std::io::Error::last_os_error());
        }
        let mut out = vec![0u8; need];
        let mut n: usize = 0;
        if Compress(h, data.as_ptr() as _, data.len(), out.as_mut_ptr() as _, need, &mut n) == 0 {
            bail!("Compress failed: {}", std::io::Error::last_os_error());
        }
        out.truncate(n);
        Ok(out)
    }
}

#[cfg(windows)]
pub fn decompress(data: &[u8], algo: u32, raw: usize) -> Result<Vec<u8>> {
    use windows_sys::Win32::Storage::Compression::*;
    unsafe {
        let mut h: DECOMPRESSOR_HANDLE = std::ptr::null_mut();
        if CreateDecompressor(algo, std::ptr::null(), &mut h) == 0 {
            bail!("CreateDecompressor({algo}) failed");
        }
        let mut out = vec![0u8; raw];
        let mut n: usize = 0;
        let ok = Decompress(h, data.as_ptr() as _, data.len(), out.as_mut_ptr() as _, raw, &mut n);
        CloseDecompressor(h);
        if ok == 0 || n != raw {
            bail!("Decompress failed ({n} of {raw} bytes)");
        }
        Ok(out)
    }
}

#[cfg(not(windows))]
pub fn compress(_data: &[u8], _algo: u32) -> Result<Vec<u8>> {
    bail!("the Windows Compression API is only on Windows (use --compress none)")
}

#[cfg(not(windows))]
pub fn decompress(_data: &[u8], _algo: u32, _raw: usize) -> Result<Vec<u8>> {
    bail!("the Windows Compression API is only on Windows")
}
