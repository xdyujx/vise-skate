"""Runtime data files of vise-skate (2026-12-09 runtime-data): the writer half (the reader is src/skate_data.cpp).

The plugin carries no game-derived data: the generators write these files into generated/data/ and install.ps1 copies
them to <VISE folder>\\plugins\\skate\\data\\, where vise-skate.asi reads them at startup (ini data_dir).

  skate_previews.bin  magic SKPV  card thumbnails (gen_skate_previews.py)
  ramp_models.bin     magic SKRM  placeable ramp models + collision triangles (gen_skate_ramp_models.py)
  park_rails.bin      magic SKPR  skate park rails, prop rail templates, static placements (gen_skate_park_rails.py)

Every file: a 32-byte header, then the payload. Little-endian, no padding, no alignment (the reader parses field by
field, never by struct copy):

  off  size  field
    0     4  magic (4 ASCII bytes, above)
    4     2  format version (u16; this module: FORMAT_VERSION)
    6     2  header size (u16, 32)
    8     4  game image size (u32, PE SizeOfImage of the exe the data came from; 1.0.2.1 = 0x0B06D000)
   12     4  game timestamp (u32, PE TimeDateStamp; 1.0.2.1 = 1794606036)
   16     4  entry count (u32, the file's main table: images / models / park rails)
   20     4  payload size in bytes (u32, the file size minus 32)
   24     4  CRC-32 of the payload (u32, IEEE 802.3 / zlib.crc32)
   28     4  reserved (0)

Strings in the payload: u16 byte length + UTF-8 bytes (no terminator). Floats: IEEE-754 binary32, written from the
same decimal text the generated C++ headers print (so the plugin gets bit-identical values to the old compiled-in
tables). The payload layouts are documented in each generator next to its writer, and in
code/brain/world/skate/notes/2026-12-09-runtime-data-files.md.

Output is deterministic: no timestamps, the input order of the generator's own lists.
"""
import os
import struct
import zlib

FORMAT_VERSION = 1
HEADER_SIZE = 32
# The build the plugin supports (src/skate_data.hpp kImageSize / kTimestamp).
EXPECTED_IMAGE_SIZE = 0x0B06D000
EXPECTED_TIMESTAMP = 1794606036


def pe_build(exe_path):
    """(SizeOfImage, TimeDateStamp) from a PE file's headers."""
    with open(exe_path, 'rb') as f:
        head = f.read(4096)
    if head[:2] != b'MZ':
        raise ValueError('%s: not a PE file (no MZ)' % exe_path)
    pe = struct.unpack_from('<I', head, 0x3C)[0]
    if head[pe:pe + 4] != b'PE\0\0':
        raise ValueError('%s: no PE signature' % exe_path)
    timestamp = struct.unpack_from('<I', head, pe + 8)[0]
    opt = pe + 24
    size_of_image = struct.unpack_from('<I', head, opt + 56)[0]
    return size_of_image, timestamp


class Writer:
    """Little-endian payload builder."""

    def __init__(self):
        self.b = bytearray()

    def u8(self, v):
        self.b += struct.pack('<B', v)

    def i8(self, v):
        self.b += struct.pack('<b', v)

    def u16(self, v):
        self.b += struct.pack('<H', v)

    def u32(self, v):
        self.b += struct.pack('<I', v)

    def u64(self, v):
        self.b += struct.pack('<Q', v)

    def f32(self, text_or_value):
        """A float from its decimal text (as the header prints it, with or without the 'f' suffix) or a number."""
        if isinstance(text_or_value, str):
            text_or_value = float(text_or_value.rstrip('f'))
        self.b += struct.pack('<f', text_or_value)

    def str(self, s):
        e = s.encode('utf-8')
        if len(e) > 0xFFFF:
            raise ValueError('string too long: %d bytes' % len(e))
        self.u16(len(e))
        self.b += e

    def raw(self, data):
        self.b += data


def write_file(path, magic, count, payload, exe_path):
    """Writes header + payload; returns the file size. `exe_path`: the game exe the data was read from."""
    if len(magic) != 4:
        raise ValueError('magic must be 4 bytes')
    size, stamp = pe_build(exe_path)
    if (size, stamp) != (EXPECTED_IMAGE_SIZE, EXPECTED_TIMESTAMP):
        print('WARNING: %s is not GTA VI 1.0.2.1 (image size 0x%X, timestamp %d): vise-skate will refuse %s'
              % (exe_path, size, stamp, os.path.basename(path)))
    payload = bytes(payload)
    hdr = struct.pack('<4sHHIIIII4x', magic, FORMAT_VERSION, HEADER_SIZE, size, stamp, count, len(payload),
                      zlib.crc32(payload) & 0xFFFFFFFF)
    assert len(hdr) == HEADER_SIZE
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    tmp = path + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(hdr)
        f.write(payload)
    os.replace(tmp, path)
    return HEADER_SIZE + len(payload)
