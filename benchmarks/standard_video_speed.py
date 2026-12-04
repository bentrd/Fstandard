"""Time fixed XOR + zstd and two lossless video codecs on the pinned Xiph clips.

Run with python3 -B standard_video_speed.py. Requires a C compiler and pkg-config
entries for libzstd, libavcodec, libavformat, and libavutil. All file input and
process launch are outside the timed encode and decode intervals.
"""

import json
import os
import shlex
import subprocess
import tempfile
from hashlib import sha256
from pathlib import Path

from hybrid_image_bench import build as build_zstd_benchmark
from standard_video_corpus import video_cases


MEDIA_LIBS = ("libavcodec", "libavformat", "libavutil")
MEDIA_METHODS = {"ffv1", "x264_lossless"}


def build_video_benchmark(executable):
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", *MEDIA_LIBS], text=True)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    source = Path(__file__).with_name("standard_video_timing.c")
    subprocess.run([*compiler, "-std=c11", "-O3", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                    str(source), *shlex.split(flags), "-o", str(executable)], check=True)


def verified_xor(executable, sample, data, frames):
    arguments = [str(executable), str(sample), str(frames), "--fresh-fixed-xor"]
    measured = json.loads(subprocess.check_output(arguments, text=True))
    assert measured["raw_bytes"] == len(data) and len(measured["rows"]) == 1
    row = measured["rows"][0]
    assert row["id"] == "frame_xor_zstd"
    assert all(row[field] > 0 for field in ("bytes", "encode_us", "decode_us"))
    return row


def verified_video(executable, sample, geometry, size):
    measured = json.loads(subprocess.check_output([str(executable), str(sample), *map(str, geometry)], text=True))
    rows = {row["id"]: row for row in measured["rows"]}
    assert measured["raw_bytes"] == size and len(measured["rows"]) == len(rows) == len(MEDIA_METHODS)
    assert set(rows) == MEDIA_METHODS
    assert all(row[field] > 0 for row in rows.values() for field in ("bytes", "encode_us", "decode_us"))
    return measured["rows"]


def benchmark():
    with tempfile.TemporaryDirectory(prefix="standard-video-speed-") as temporary:
        directory = Path(temporary)
        zstd, media, sample = (directory / name for name in ("hybrid_images", "video_timing", "source.yuv"))
        compiler = build_zstd_benchmark(zstd)
        build_video_benchmark(media)
        results = []
        for index, (name, data, frames, metadata) in enumerate(video_cases()):
            input_sha256 = sha256(data).hexdigest()
            assert input_sha256 == metadata["sha256"]
            geometry = (metadata["width"], metadata["height"], metadata["fps_num"], metadata["fps_den"])
            sample.write_bytes(data)
            if index % 2:
                video_rows = verified_video(media, sample, geometry, len(data))
                xor_row = verified_xor(zstd, sample, data, frames)
            else:
                xor_row = verified_xor(zstd, sample, data, frames)
                video_rows = verified_video(media, sample, geometry, len(data))
            results.append({"dataset": name, "frame_count": frames, "raw_bytes": len(data),
                            "input_sha256": input_sha256, **metadata, "rows": [xor_row, *video_rows]})

    cpu = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    versions = {name: subprocess.check_output(["pkg-config", "--modversion", name], text=True).strip()
                for name in ("libzstd", *MEDIA_LIBS)}
    return {"cpu": cpu, "compiler": compiler, "library_versions": versions,
            "settings": {"frame_xor_zstd": "Fixed frame XOR and zstd level 3, five-byte envelope",
                         "ffv1": "FFV1 v3, range_tab, context 1, four slices, slice CRCs, GOP 12, one thread",
                         "x264_lossless": "libx264 QP 0, medium preset, one thread"},
            "scope": "In-process measurements with fresh codec contexts per invocation, after warm-up."
                     " Source-file I/O and process launch are excluded.",
            "results": results}


if __name__ == "__main__":
    print(json.dumps(benchmark(), indent=2))
