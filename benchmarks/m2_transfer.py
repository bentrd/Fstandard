"""Transfer the frozen font8x8 rule to the printable Acorn console glyphs."""

import base64
import json
import re

from codec import HEADER_BYTES
from m2_font import RULE_BYTES, models, run
from m2_font import decode as decode_ranked_font
from m2_font import encode as encode_ranked_font


FONT = (
    "https://kernel.googlesource.com/pub/scm/linux/kernel/git/torvalds/linux/"
    "+/refs/tags/v6.12/lib/fonts/font_acorn_8x8.c?format=TEXT"
)
FROZEN_RULE = (0xE1, 4)
ZSTD = ["zstd", "-q", "-3", "-c"]
UNZSTD = ["zstd", "-q", "-d", "-c"]


def load_font() -> bytes:
    source = base64.b64decode(run(["curl", "-fsSL", "--max-time", "15", FONT], b""))
    glyphs = {
        int(codepoint, 16): re.findall(rb"0x([0-9A-Fa-f]{2})", row)
        for codepoint, row in re.findall(rb"^/\* ([0-9A-Fa-f]{2}) \*/([^\n]*)", source, re.M)
    }
    raster = bytearray()
    for codepoint in range(32, 127):
        rows = glyphs[codepoint]
        if len(rows) != 8:
            raise ValueError(f"expected eight rows for glyph {codepoint:#x}")
        for row in rows:
            # Acorn stores the left pixel in the high bit; font8x8 uses the low bit.
            raster.append(int(f"{int(row, 16):08b}"[::-1], 2))
    return bytes(raster)


def encode_records(source: bytes, rule: tuple[int, int] | None) -> bytes:
    header = bytes([rule is not None]) + len(source).to_bytes(HEADER_BYTES, "big")
    valid = models(*rule) if rule is not None else []
    ranks = {byte: index for index, byte in enumerate(valid)}
    width = (len(valid) - 1).bit_length() if valid else 0
    if rule is not None:
        header += bytes(rule)

    previous = 0
    records = []
    for byte in source:
        if byte == previous:
            records.append("0")
        elif byte in ranks:
            rank = f"{ranks[byte]:0{width}b}" if width else ""
            records.append("10" + rank)
        else:
            tag = "1" if rule is None else "11"
            records.append(tag + f"{byte:08b}")
        previous = byte

    bits = "".join(records)
    bits += "0" * (-len(bits) % 8)
    return header + bytes(int(bits[i:i + 8], 2) for i in range(0, len(bits), 8))


def decode_records(packed: bytes) -> bytes:
    start = 1 + HEADER_BYTES
    if len(packed) < start or packed[0] not in (0, 1):
        raise ValueError("invalid repeat format header")

    with_rule = packed[0] == 1
    length = int.from_bytes(packed[1:start], "big")
    valid = []
    if with_rule:
        rule = packed[start:start + RULE_BYTES]
        if len(rule) != RULE_BYTES or rule[1] > 8:
            raise ValueError("invalid rule")
        valid = models(*rule)
        start += RULE_BYTES
    width = (len(valid) - 1).bit_length() if valid else 0
    bits = "".join(f"{byte:08b}" for byte in packed[start:])
    if length > len(bits):
        raise ValueError("truncated repeat stream")

    position = 0

    def read(count: int) -> int:
        nonlocal position
        end = position + count
        if end > len(bits):
            raise ValueError("truncated record")
        value = int(bits[position:end] or "0", 2)
        position = end
        return value

    previous = 0
    restored = bytearray()
    for _ in range(length):
        if read(1):
            if with_rule and not read(1):
                rank = read(width)
                if rank >= len(valid):
                    raise ValueError("invalid rank")
                previous = valid[rank]
            else:
                previous = read(8)
        restored.append(previous)

    padding = bits[position:]
    if len(padding) >= 8 or "1" in padding:
        raise ValueError("invalid padding")
    return bytes(restored)


def main() -> None:
    source = load_font()
    no_rule_records = encode_records(source, None)
    rule_records = encode_records(source, FROZEN_RULE)
    no_rule = run(ZSTD, no_rule_records)
    with_rule = run(ZSTD, rule_records)
    gzip_data = run(["gzip", "-n", "-6", "-c"], source)
    zstd_data = run(ZSTD, source)
    zstd_rank_only = run(ZSTD, encode_ranked_font(source, FROZEN_RULE))
    if (
        decode_records(run(UNZSTD, no_rule)) != source
        or decode_records(run(UNZSTD, with_rule)) != source
        or run(["gzip", "-d", "-c"], gzip_data) != source
        or run(UNZSTD, zstd_data) != source
        or decode_ranked_font(run(UNZSTD, zstd_rank_only)) != source
    ):
        raise RuntimeError("transfer benchmark round-trip failed")

    valid = set(models(*FROZEN_RULE))
    previous = bytes(1) + source[:-1]
    print(json.dumps({
        "glyphs": len(source) // 8,
        "original_bytes": len(source),
        "repeated_rows": sum(byte == prior for byte, prior in zip(source, previous)),
        "ranked_non_repeat_rows": sum(
            byte != prior and byte in valid for byte, prior in zip(source, previous)
        ),
        "without_rule_before_zstd": len(no_rule_records),
        "with_rule_before_zstd": len(rule_records),
        "without_rule_bytes": len(no_rule),
        "with_rule_bytes": len(with_rule),
        "gzip_bytes": len(gzip_data),
        "direct_zstd_bytes": len(zstd_data),
        "zstd_with_rule_only_bytes": len(zstd_rank_only),
    }, indent=2))


if __name__ == "__main__":
    main()
