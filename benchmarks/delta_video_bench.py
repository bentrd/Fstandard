"""Compare frame-XOR + zstd with C-Blosc2 Delta and native zstd prefixes.

Run with python3 -B delta_video_bench.py. The input is the same pinned, full
Xiph QCIF corpus used by standard_video_speed.py. Dependencies and binaries
are prepared locally in a temporary directory, outside the measured times.
"""

import argparse
import json
import os
import shlex
import subprocess
import tempfile
from hashlib import sha256
from pathlib import Path

from delta_blosc_build import build_delta_blosc
from hybrid_image_bench import build as build_zstd_benchmark
from standard_video_corpus import video_cases
from standard_video_speed import verified_xor


BLOSC_CHUNK_FRAMES = (4, 8, 16, 32, 64, 300)


def build_prefix(executable):
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libzstd"], text=True)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    source = Path(__file__).with_name("delta_zstd_prefix.c")
    subprocess.run([*compiler, "-std=c11", "-O3", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                    str(source), *shlex.split(flags), "-o", str(executable)], check=True)


def native_row(method, executable, sample, *arguments):
    command = [str(executable), str(sample), *map(str, arguments)]
    result = json.loads(subprocess.check_output(command, text=True))
    assert all(result[field] > 0 for field in ("bytes", "encode_us", "decode_us"))
    return {"id": method, **result}


def blosc_row(executable, sample, frames, chunk_frames, frame_bytes):
    row = native_row("blosc2_delta_zstd", executable, sample, frames, chunk_frames)
    assert row["block_bytes"] == frame_bytes and row["chunk_frames"] == chunk_frames and row["verified"]
    return row


def benchmark(sensitivity=False):
    with tempfile.TemporaryDirectory(prefix="delta-video-benchmark-") as temporary:
        directory = Path(temporary)
        xor, prefix = directory / "hybrid_images", directory / "delta_zstd_prefix"
        sample = directory / "source.yuv"
        compiler = build_zstd_benchmark(xor)
        build_prefix(prefix)
        blosc = build_delta_blosc(directory)
        results = []
        tuning = []
        chosen = None
        for index, (name, data, frames, metadata) in enumerate(video_cases()):
            input_sha256 = sha256(data).hexdigest()
            assert input_sha256 == metadata["sha256"] and len(data) % frames == 0
            sample.write_bytes(data)
            if metadata["development"]:
                tuning = [blosc_row(blosc, sample, frames, length, len(data) // frames) for length in BLOSC_CHUNK_FRAMES]
                chosen = min(tuning, key=lambda row: row["bytes"])
            assert chosen is not None
            methods = (
                lambda: verified_xor(xor, sample, data, frames),
                lambda: native_row("zstd_prefix", prefix, sample, frames),
                lambda: (chosen if metadata["development"] else
                         blosc_row(blosc, sample, frames, chosen["chunk_frames"], len(data) // frames)),
                lambda: native_row("xor_per_frame_zstd", prefix, sample, frames, "--xor-per-frame"),
            )
            offset = index % len(methods)
            reordered = methods[offset:] + methods[:offset]
            measurements = [method() for method in reordered]
            rows = {row["id"]: row for row in measurements}
            result = {"dataset": name, "frame_count": frames, "raw_bytes": len(data),
                      "input_sha256": input_sha256, **metadata,
                      "rows": [rows[key] for key in ("frame_xor_zstd", "zstd_prefix", "blosc2_delta_zstd", "xor_per_frame_zstd")]}
            if sensitivity and not metadata["development"]:
                result["blosc_chunk_sensitivity"] = [
                    blosc_row(blosc, sample, frames, length, len(data) // frames)
                    for length in (2, *BLOSC_CHUNK_FRAMES)
                ]
            results.append(result)

    cpu = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    return {"cpu": cpu, "compiler": compiler, "blosc_chunk_frames": chosen["chunk_frames"],
            "blosc_tuning_on_akiyo": tuning,
            "control": "xor_per_frame_zstd holds adjacent XOR fixed and resets zstd history at every frame.",
            "timing": "One-thread native medians with fresh codec contexts after warm-up; file I/O and launch excluded.",
            "results": results}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--sensitivity", action="store_true", help="also sweep Blosc2 chunk lengths on each holdout")
    print(json.dumps(benchmark(parser.parse_args().sensitivity), indent=2))
