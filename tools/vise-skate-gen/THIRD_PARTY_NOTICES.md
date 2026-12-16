# vise-skate-gen: third-party code

vise-skate-gen.exe links the crates below (versions: Cargo.lock). It contains no game data: it reads the user's own
game files at run time.

| Crate | Licence | Source |
|---|---|---|
| vicerpf-core 0.2.1 (rev 582b5abee574c5a748728199322627dd7914d8ef) | MIT (text below) | https://github.com/0x000NULL/vicerpf |
| rayon, flate2 (miniz_oxide), regex, serde_json, anyhow, memmap2, sha2, num-bigint, windows-sys | MIT or Apache-2.0 | crates.io |
| svwc (this repository's runtime/svwc: the bound decode and prop cache format shared with the runtime, for prop-bake) | Apache-2.0 (runtime/LICENSE, runtime/NOTICE) | runtime/svwc |
| zstd, zstd-sys (bundled zstd), rustc-hash (through svwc) | zstd crates MIT; zstd: BSD-3-Clause or GPL-2.0; rustc-hash MIT or Apache-2.0 | crates.io, https://github.com/facebook/zstd |
| rusqlite (bundled SQLite) | MIT; SQLite is public domain | crates.io, https://sqlite.org |
| libz-sys (bundled zlib, built from source: flate2's `zlib` feature, so the previews' PNGs deflate byte-identically to CPython's zlib) | libz-sys MIT or Apache-2.0; zlib: zlib licence (Jean-loup Gailly, Mark Adler) | crates.io, https://zlib.net |

Before a release, `cargo about` (or `cargo license`) over tools/vise-skate-gen gives the full list of transitive crates
and their licence texts; add them here.

## vicerpf-core: MIT License

Copyright (c) 2026 Ethan Aldrich

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
