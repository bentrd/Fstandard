"""Lossless 8-bit codec with a shared no-adjacent-ones rule.

Format: a four-byte big-endian source length, then records packed MSB-first.
Each record is a 0 bit and a six-bit rank, or a 1 bit and the eight raw bits.
Zero bits fill the final byte when needed.
"""

import argparse
from collections.abc import Callable
from functools import cache
from pathlib import Path


BLOCK_BITS = 8
HEADER_BYTES = 4


@cache
def count_suffixes(bits_left: int, previous_one: bool) -> int:
    """Count allowed suffixes after the preceding bit."""
    if bits_left == 0:
        return 1
    count = count_suffixes(bits_left - 1, False)
    if not previous_one:
        count += count_suffixes(bits_left - 1, True)
    return count


MODEL_COUNT = count_suffixes(BLOCK_BITS, False)
RANK_BITS = (MODEL_COUNT - 1).bit_length()


def rank(byte: int) -> int | None:
    """Find a matching byte's zero-based rank in increasing byte order."""
    if byte & (byte >> 1):
        return None

    index = 0
    for bit_position in range(BLOCK_BITS - 1, -1, -1):
        if byte & (1 << bit_position):
            # Strings with a 0 here and the same prefix precede this byte.
            index += count_suffixes(bit_position, False)
    return index


def unrank(index: int) -> int:
    """Recover the byte at a valid model rank."""
    if not 0 <= index < MODEL_COUNT:
        raise ValueError(f"invalid model rank: {index}")

    byte = 0
    for bit_position in range(BLOCK_BITS - 1, -1, -1):
        zero_branch = count_suffixes(bit_position, False)
        if index >= zero_branch:
            byte |= 1 << bit_position
            index -= zero_branch
        # After choosing 1, the next zero branch contains every remaining model.
    return byte


def encode(data: bytes) -> bytes:
    return encode_ranked(data, RANK_BITS, rank)


def encode_ranked(
    data: bytes, rank_bits: int, rank_of: Callable[[int], int | None]
) -> bytes:
    output = bytearray(len(data).to_bytes(HEADER_BYTES, "big"))
    pending = 0
    pending_bits = 0
    for byte in data:
        index = rank_of(byte)
        if index is None:
            record = (1 << BLOCK_BITS) | byte
            width = BLOCK_BITS + 1
        else:
            record = index
            width = rank_bits + 1

        pending = (pending << width) | record
        pending_bits += width
        while pending_bits >= 8:
            pending_bits -= 8
            output.append(pending >> pending_bits)
            pending &= (1 << pending_bits) - 1

    if pending_bits:
        output.append(pending << (8 - pending_bits))
    return bytes(output)


def decode(encoded: bytes) -> bytes:
    return decode_ranked(encoded, RANK_BITS, unrank)


def decode_ranked(
    encoded: bytes, rank_bits: int, byte_at_rank: Callable[[int], int]
) -> bytes:
    if len(encoded) < HEADER_BYTES:
        raise ValueError("truncated length header")

    length = int.from_bytes(encoded[:HEADER_BYTES], "big")
    offset = HEADER_BYTES * 8
    end = len(encoded) * 8
    if length * (rank_bits + 1) > end - offset:
        raise ValueError("truncated payload")

    def read(width: int) -> int:
        nonlocal offset
        if offset + width > end:
            raise ValueError("truncated record")

        value = 0
        for position in range(offset, offset + width):
            byte_index, bit_index = divmod(position, 8)
            bit = (encoded[byte_index] >> (7 - bit_index)) & 1
            value = (value << 1) | bit
        offset += width
        return value

    output = bytearray()
    for _ in range(length):
        if read(1):
            output.append(read(BLOCK_BITS))
        else:
            output.append(byte_at_rank(read(rank_bits)))

    padding = (-offset) % 8
    if offset + padding != end:
        raise ValueError("trailing bytes")
    if read(padding):
        raise ValueError("nonzero padding")
    return bytes(output)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("operation", choices=("encode", "decode"))
    parser.add_argument("input", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    transform = encode if args.operation == "encode" else decode
    try:
        result = transform(args.input.read_bytes())
        args.output.write_bytes(result)
    except (OSError, ValueError, OverflowError) as error:
        parser.exit(1, f"error: {error}\n")


if __name__ == "__main__":
    main()
