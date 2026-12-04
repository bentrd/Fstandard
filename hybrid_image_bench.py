"""Compare lossless image-bundle layouts using native gzip and Zstandard.

Run with python3 -B hybrid_image_bench.py. The input corpus is obtained from the
pinned sources in hybrid_image_corpus.py. Native code and inputs are built or
assembled in a temporary directory, and I/O is outside the native timers.
"""

import hashlib
import json
import os
import platform
import shlex
import subprocess
import tempfile
from collections import Counter
from math import ceil, comb, log2
from pathlib import Path


BASELINES = {"gzip", "zstd"}
IMAGE_METHODS = {"interleaved_zstd", "frame_xor_zstd", "adaptive_zstd"}


def build(executable):
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libzstd"], text=True)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    source = Path(__file__).with_name("hybrid_images.c")
    subprocess.run([*compiler, "-std=c11", "-O3", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                    str(source), *shlex.split(flags), "-lz", "-o", str(executable)], check=True)
    return subprocess.check_output([*compiler, "--version"], text=True).splitlines()[0]


def verify(measured, data, frames):
    rows = {row["id"]: row for row in measured["rows"]}
    expected = BASELINES | IMAGE_METHODS if frames else BASELINES
    assert measured["raw_bytes"] == len(data) and set(rows) == expected
    assert len(measured["rows"]) == len(rows)
    assert all(row[field] > 0 for row in rows.values() for field in ("bytes", "encode_us", "decode_us"))
    if frames:
        order = (("zstd", "raw"), ("interleaved_zstd", "interleaved"), ("frame_xor_zstd", "frame_xor"))
        winner, mode = min(order, key=lambda candidate: rows[candidate[0]]["bytes"])
        adaptive = rows["adaptive_zstd"]
        assert adaptive["bytes"] == rows[winner]["bytes"] and adaptive["selected_mode"] == mode


def popcount_probe(data, frames):
    """Price 64-bit XOR residual ranks, with a literal first frame and shared geometry."""
    frame_bytes = len(data) // frames
    previous = memoryview(data)[:-frame_bytes].cast("Q")
    current = memoryview(data)[frame_bytes:].cast("Q")
    populations = Counter((old ^ new).bit_count() for old, new in zip(previous, current))
    words = sum(populations.values())
    rank_bits = sum(count * (comb(64, ones) - 1).bit_length() for ones, count in populations.items())
    ideal_count_bits = sum(count * log2(words / count) for count in populations.values())
    return {"words": words, "zero_words": populations[0], "rank_bits": rank_bits,
            "bytes_with_fixed_7_bit_counts": frame_bytes + (rank_bits + words * 7 + 7) // 8,
            "bytes_with_ideal_counts_excluding_model": frame_bytes + ceil((rank_bits + ideal_count_bits) / 8)}


def benchmark():
    from hybrid_image_corpus import image_cases

    with tempfile.TemporaryDirectory(prefix="hybrid-images-") as temporary:
        directory = Path(temporary)
        executable = directory / "hybrid_images"
        compiler = build(executable)
        sample = directory / "input.bin"
        results = []
        for name, data, frames, metadata in image_cases():
            if not data or (frames and (frames < 2 or len(data) % frames)):
                raise ValueError(f"{name} does not contain complete, equally sized frames")
            sample.write_bytes(data)
            measured = json.loads(subprocess.check_output([str(executable), str(sample), str(frames)], text=True))
            verify(measured, data, frames)
            input_sha256 = hashlib.sha256(data).hexdigest()
            assert metadata["sha256"] == input_sha256
            result = {"dataset": name, "frame_count": frames,
                      "input_sha256": input_sha256, **metadata, **measured}
            if metadata["kind"] in ("aligned-video", "aligned-volume"):
                result["popcount_probe"] = popcount_probe(data, frames)
            results.append(result)

    cpu = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    return {"cpu": cpu, "architecture": platform.machine(), "compiler": compiler,
            "levels": {"gzip": 6, "zstd": 3},
            "timing": "Median microseconds per operation, native warm contexts and preallocated buffers.",
            "transform_header_bytes": 5,
            "zstd_frame": {"content_size": True, "checksum": False},
            "results": results}


if __name__ == "__main__":
    print(json.dumps(benchmark(), indent=2))
