"""Fit one rule on even ASCII glyphs and benchmark on the odd glyphs."""

import json
import re
import subprocess
from collections import Counter

from codec import HEADER_BYTES, decode_ranked, encode_ranked


FONT = (
    "https://raw.githubusercontent.com/dhepper/font8x8/"
    "8e279d2d864e79128e96188a6b9526cfa3fbfef9/font8x8_basic.h"
)
RULE_BYTES = 2
BYTE_VALUES = range(256)


def models(zero_mask: int, max_ones: int) -> list[int]:
    return [
        byte for byte in BYTE_VALUES
        if not (byte & zero_mask) and byte.bit_count() <= max_ones
    ]


def fit(training: bytes) -> tuple[int, int]:
    """Minimize packed training length, including the rule and length fields."""
    frequency = Counter(training)
    best = None
    for zero_mask in BYTE_VALUES:
        for max_ones in range(9):
            valid = models(zero_mask, max_ones)
            rank_width = (len(valid) - 1).bit_length()
            matched = sum(frequency[byte] for byte in valid)
            bits = matched * (1 + rank_width) + (len(training) - matched) * 9
            size = RULE_BYTES + HEADER_BYTES + (bits + 7) // 8
            score = (size, bits, zero_mask, max_ones)
            if best is None or score < best:
                best = score
    return best[2], best[3]


def encode(data: bytes, rule: tuple[int, int]) -> bytes:
    valid = models(*rule)
    ranks = {byte: index for index, byte in enumerate(valid)}
    return bytes(rule) + encode_ranked(data, (len(valid) - 1).bit_length(), ranks.get)


def decode(data: bytes) -> bytes:
    if len(data) < RULE_BYTES or data[1] > 8:
        raise ValueError("invalid rule header")
    valid = models(*data[:RULE_BYTES])

    def byte_at_rank(index: int) -> int:
        if index >= len(valid):
            raise ValueError(f"invalid model rank: {index}")
        return valid[index]

    return decode_ranked(data[RULE_BYTES:], (len(valid) - 1).bit_length(), byte_at_rank)


def font_splits() -> tuple[bytes, bytes]:
    header = run(["curl", "-fsSL", "--max-time", "15", FONT], b"").decode("ascii")
    glyphs = {
        int(codepoint, 16): bytes(int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", row))
        for row, codepoint in re.findall(r"\{([^{}]+)\},\s*// U\+([0-9A-Fa-f]{4})", header)
    }
    printable = range(32, 127)
    if any(len(glyphs.get(codepoint, b"")) != 8 for codepoint in printable):
        raise ValueError("expected eight rows for each printable ASCII glyph")
    training = b"".join(glyphs[codepoint] for codepoint in printable if codepoint % 2 == 0)
    held_out = b"".join(glyphs[codepoint] for codepoint in printable if codepoint % 2 == 1)
    return training, held_out


def run(command: list[str], data: bytes) -> bytes:
    return subprocess.run(command, input=data, capture_output=True, check=True).stdout


def main() -> None:
    training, test = font_splits()
    rule = fit(training)
    packed = encode(test, rule)
    gzip_data = run(["gzip", "-n", "-6", "-c"], test)
    zstd_data = run(["zstd", "-q", "-3", "-c"], test)
    if (
        decode(packed) != test
        or run(["gzip", "-d", "-c"], gzip_data) != test
        or run(["zstd", "-q", "-d", "-c"], zstd_data) != test
    ):
        raise RuntimeError("benchmark round-trip failed")

    valid = set(models(*rule))
    print(json.dumps({
        "training_glyphs": len(training) // 8,
        "held_out_glyphs": len(test) // 8,
        "rule_hex": bytes(rule).hex(" "),
        "allowed_rows": len(valid),
        "matched_rows": sum(byte in valid for byte in test),
        "raw_bytes": len(test),
        "rule_bytes": RULE_BYTES,
        "length_bytes": HEADER_BYTES,
        "packed_records_bytes": len(packed) - RULE_BYTES - HEADER_BYTES,
        "rank_codec_bytes": len(packed),
        "gzip_bytes": len(gzip_data),
        "zstd_bytes": len(zstd_data),
    }, indent=2))


if __name__ == "__main__":
    main()
