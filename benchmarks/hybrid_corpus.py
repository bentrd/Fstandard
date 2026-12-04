"""Pinned test fonts for the hybrid benchmark, returned as normalized raster bytes.

Each raster has the 95 character slots 0x20 through 0x7E in order, with eight
top-to-bottom rows per glyph and the left pixel in the low bit, as in font8x8.
Platform-specific glyphs and narrower ink areas in those slots are preserved.
No font files are installed or written locally.
"""

import re
from collections.abc import Callable, Iterator
from hashlib import sha256

from m2_font import run

FIRST_PRINTABLE = 0x20
LAST_PRINTABLE = 0x7E
ROWS_PER_GLYPH = 8
RAW_TABLE_BYTES = 256 * ROWS_PER_GLYPH
RASTER_BYTES = (LAST_PRINTABLE - FIRST_PRINTABLE + 1) * ROWS_PER_GLYPH
REVERSE_BITS = bytes(int(f"{byte:08b}"[::-1], 2) for byte in range(256))


def _raw_printable(table: bytes) -> bytes:
    """Slice the printable slots of a raw 256-glyph table in code order."""
    if len(table) != RAW_TABLE_BYTES:
        raise ValueError(f"expected {RAW_TABLE_BYTES} raw font bytes, got {len(table)}")
    start = FIRST_PRINTABLE * ROWS_PER_GLYPH
    return table[start:start + RASTER_BYTES]


def _unscii_printable(source: bytes) -> bytes:
    """Read Unicode codepoints and their hex-encoded rows from the author's release."""
    glyphs = {
        int(codepoint, 16): bytes.fromhex(bitmap.decode("ascii"))
        for codepoint, bitmap in re.findall(rb"^([0-9A-Fa-f]+):([0-9A-Fa-f]+)$", source, re.M)
        if FIRST_PRINTABLE <= int(codepoint, 16) <= LAST_PRINTABLE
    }
    printable = range(FIRST_PRINTABLE, LAST_PRINTABLE + 1)
    if any(len(glyphs.get(codepoint, b"")) != ROWS_PER_GLYPH for codepoint in printable):
        raise ValueError("Unscii source lacks a complete 8-row printable glyph set")
    return b"".join(glyphs[codepoint] for codepoint in printable)


def _pearl_printable(source: bytes) -> bytes:
    """Read the kernel's byte literals marked with 8-bit row comments."""
    rows = re.findall(rb"^\s*0x([0-9a-f]{2}), /\* [01]{8} \*/$", source, re.M)
    return _raw_printable(bytes(int(row, 16) for row in rows))


def _printable_rom(table: bytes) -> bytes:
    """Read an 8-row table beginning at 0x20, omitting its final 0x7F glyph."""
    if len(table) != RASTER_BYTES + ROWS_PER_GLYPH:
        raise ValueError(f"expected a 96-glyph ROM table, got {len(table)} bytes")
    return table[:RASTER_BYTES]


def _atari_printable(table: bytes) -> bytes:
    """Convert the Atari 8-bit hardware screen-code positions to ATASCII order."""
    if len(table) != 128 * ROWS_PER_GLYPH:
        raise ValueError(f"expected a 128-glyph Atari ROM table, got {len(table)} bytes")
    # ATASCII 0x20–0x5F occupy slots 0x00–0x3F. Slots 0x60–0x7E are unchanged.
    return table[:0x40 * ROWS_PER_GLYPH] + table[0x60 * ROWS_PER_GLYPH:0x7F * ROWS_PER_GLYPH]


def _cpc_printable(source: bytes) -> bytes:
    """Read the BasiCode Interpreter's Amstrad CPC table beginning at 0x20."""
    table = re.search(rb'"cpc": \{\s+"width": 8,\s+"height": 8,\s+"glyphs": \[(.*?)\]', source, re.S)
    if table is None:
        raise ValueError("BasiCode source lacks the 8x8 Amstrad CPC table")
    glyphs = re.findall(rb'"([0-9a-f]{16})"', table[1])
    return bytes.fromhex(b"".join(glyphs).decode("ascii"))[:RASTER_BYTES]


ROM_ARCHIVE = "ivop/8x8-fonts/cecf2f406a6e5614ee084e571fbd62932c9f212c/"
FONTS = (
    (
        "Unscii-8",
        "viznut/unscii/257b4dfeb50651510fe8b9cf4f151a148a4490e4/fontfiles/unscii-8.hex",
        _unscii_printable,
        "0c8a0a428604a15755b8abfbd9ec5bf0e4dd36276f4b3f2fbae7dd53f0b7eeb0",
    ),
    (
        "MSX International",
        ROM_ARCHIVE + "msx/charset_international.raw",
        _raw_printable,
        "3c1d31e6d144773f05348952d6fa3cb1ed5d656c5b78f7a80bb0655338afee17",
    ),
    (
        "Amstrad PCW 8x8",
        ROM_ARCHIVE + "cpc/pcw8x8.raw",
        _raw_printable,
        "3d522ac56e67ec59ebb72e1830a690a5ebea7b1cd675d5558f9ef1cc0a120af8",
    ),
    (
        "IBM CGA Thin",
        "viler-int10h/vga-text-mode-fonts/ab3965599eb3d0de9834fa9c26942b4e4843a42b/"
        "FONTS/PC-IBM/CGA-TH.F08",
        _raw_printable,
        "a554ca4a2b9e13aca61584978719704527e0d29069eb445cc7b3b46e0bbb5c90",
    ),
    (
        "Linux Pearl 8x8",
        "torvalds/linux/adc218676eef25575469234709c2d87185ca223a/lib/fonts/font_pearl_8x8.c",
        _pearl_printable,
        "de92e195933ea9bba7563853036569485630b590dcf8d3d25c9ee7c55b94c04f",
    ),
)

VALIDATION_FONTS = (
    (
        "Atari 8-bit",
        ROM_ARCHIVE + "a8/ATARI.FNT",
        _atari_printable,
        "c5a28626740cd21b761de09fafc1ccb85ff6d2e268ac473ea59e5d8fb7a28030",
    ),
    (
        "ZX Spectrum ROM",
        ROM_ARCHIVE + "zx/zx82.ch8",
        _printable_rom,
        "8f5b5cccab482dab596980cc401dc7f51dda00a64155510518a3397fd38a862c",
    ),
    (
        "Oric normal",
        ROM_ARCHIVE + "oric/normal-oric.bin",
        _printable_rom,
        "fe4f4c356310cd36e3fb97143431d4d0e7a43322b27be51f5f724c5cd3cc77ab",
    ),
    (
        "ZX Eurostile",
        ROM_ARCHIVE + "zx/zx-origins/ZX_Eurostile.ch8",
        _printable_rom,
        "ac6a0987d4fc965b7c392476a6c0f977138ff968a93768022b61eec1cd07655b",
    ),
    (
        "Amstrad CPC",
        "robhagemans/basicode-interpreter/0d22a3c751854253cd04e44a65f4f0a07973349a/basicode.js",
        _cpc_printable,
        "8503be2b0856d210ab563aef5f366ef411c26c0324c1b984e6e4bda6df30b008",
    ),
)


def _load_fonts(
    entries: tuple[tuple[str, str, Callable[[bytes], bytes], str], ...],
) -> Iterator[tuple[str, str, bytes]]:
    for name, path, parse, expected_hash in entries:
        url = f"https://raw.githubusercontent.com/{path}"
        source = run(["curl", "-fsSL", "--max-time", "15", url], b"")
        # The upstream tables place the leftmost pixel in the high bit.
        raster = parse(source).translate(REVERSE_BITS)
        if len(raster) != RASTER_BYTES or sha256(raster).hexdigest() != expected_hash:
            raise ValueError(f"unexpected printable raster for {name} ({url})")
        yield name, url, raster


def fresh_fonts() -> Iterator[tuple[str, str, bytes]]:
    """Yield the label, pinned source URL, and raster for each original test font."""
    return _load_fonts(FONTS)


def validation_fonts() -> Iterator[tuple[str, str, bytes]]:
    """Yield the label, pinned source URL, and raster for each new validation font."""
    return _load_fonts(VALIDATION_FONTS)
