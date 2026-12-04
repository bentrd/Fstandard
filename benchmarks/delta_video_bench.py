"""Compare the current Fstandard codec with six native lossless baselines.

Run with python3 -B delta_video_bench.py. The input is the same pinned, full
Xiph QCIF corpus used by standard_video_speed.py. Dependencies and binaries
are prepared locally in a temporary directory, outside the measured times.
"""

import argparse
import json
import os
import platform
import shlex
import subprocess
import tempfile
from hashlib import sha256
from pathlib import Path

from delta_blosc_build import build_delta_blosc
from hybrid_image_bench import BASELINES, build as build_baselines
from standard_video_corpus import video_cases
from standard_video_speed import MEDIA_LIBS, build_video_benchmark, verified_video


BLOSC_CHUNK_FRAMES = (4, 8, 16, 32, 64, 300)
METHOD_ORDER = ("xor_per_frame_zstd", "gzip", "zstd", "blosc2_delta_zstd", "zstd_prefix", "ffv1", "x264_lossless")
BENCHMARK_DIR = Path(__file__).resolve().parent


def build_with_zstd(source, executable):
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libzstd"], text=True)
    compiler = shlex.split(os.environ.get("CC", "cc"))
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


def verified_baselines(executable, sample, frames, size):
    arguments = [str(executable), str(sample), str(frames), "--fresh-baselines"]
    measured = json.loads(subprocess.check_output(arguments, text=True))
    rows = measured["rows"]
    assert measured["raw_bytes"] == size and len(rows) == len(BASELINES)
    assert {row["id"] for row in rows} == BASELINES
    assert all(row[field] > 0 for row in rows for field in ("bytes", "encode_us", "decode_us"))
    return [{**row, "library_version": measured[f"{row['id']}_version"]} for row in rows]


def verify_cli(executable, sample, frames, data, timed_archive, timed_row):
    packed = sample.with_name("cli.zxr")
    restored = sample.with_name("restored.yuv")
    subprocess.run([executable, "encode", "--frames", str(frames), sample, packed], check=True)
    subprocess.run([executable, "decode", packed, restored], check=True)
    if restored.read_bytes() != data:
        raise ValueError("Fstandard CLI failed byte-exact YUV420p round-trip")
    if packed.stat().st_size != timed_row["bytes"]:
        raise ValueError("Fstandard CLI archive size differs from the native timing harness")
    if packed.read_bytes() != timed_archive.read_bytes():
        raise ValueError("Fstandard CLI archive bytes differ from the native timing harness")
    timed_row["cli_round_trip_verified"] = True
    timed_row["cli_archive_matches"] = True


def benchmark(sensitivity=False):
    with tempfile.TemporaryDirectory(prefix="delta-video-benchmark-") as temporary:
        directory = Path(temporary)
        cli = directory / "Fstandard"
        fstandard_timing = directory / "fstandard_timing"
        baselines = directory / "hybrid_images"
        prefix = directory / "delta_zstd_prefix"
        media = directory / "video_timing"
        sample = directory / "source.yuv"
        timed_archive = directory / "timed.zxr"
        compiler = build_baselines(baselines)
        build_with_zstd(BENCHMARK_DIR.parent / "fstandard.c", cli)
        build_with_zstd(BENCHMARK_DIR / "fstandard_timing.c", fstandard_timing)
        build_with_zstd(BENCHMARK_DIR / "delta_zstd_prefix.c", prefix)
        build_video_benchmark(media)
        blosc = build_delta_blosc(directory)
        results = []
        tuning = []
        chosen = None
        for index, (name, data, frames, metadata) in enumerate(video_cases()):
            input_sha256 = sha256(data).hexdigest()
            frame_bytes = metadata["frame_bytes"]
            assert input_sha256 == metadata["sha256"] and len(data) == frames * frame_bytes
            geometry = (metadata["width"], metadata["height"], metadata["fps_num"], metadata["fps_den"])
            sample.write_bytes(data)
            if metadata["development"]:
                tuning = [blosc_row(blosc, sample, frames, length, frame_bytes) for length in BLOSC_CHUNK_FRAMES]
                chosen = min(tuning, key=lambda row: row["bytes"])
            assert chosen is not None
            methods = (
                lambda: (native_row("xor_per_frame_zstd", fstandard_timing, sample, frames, timed_archive),),
                lambda: verified_baselines(baselines, sample, frames, len(data)),
                lambda: (blosc_row(blosc, sample, frames, chosen["chunk_frames"], frame_bytes),),
                lambda: (native_row("zstd_prefix", prefix, sample, frames),),
                lambda: verified_video(media, sample, geometry, len(data)),
            )
            offset = index % len(methods)
            rows = {row["id"]: {**row, "verified": True}
                    for measure in methods[offset:] + methods[:offset] for row in measure()}
            assert set(rows) == set(METHOD_ORDER)
            verify_cli(cli, sample, frames, data, timed_archive, rows["xor_per_frame_zstd"])
            result = {"dataset": name, "frame_count": frames, "raw_bytes": len(data),
                      "input_sha256": input_sha256, **metadata,
                      "rows": [rows[key] for key in METHOD_ORDER]}
            if sensitivity and not metadata["development"]:
                result["blosc_chunk_sensitivity"] = [
                    blosc_row(blosc, sample, frames, length, frame_bytes)
                    for length in (2, *BLOSC_CHUNK_FRAMES)
                ]
            results.append(result)

    cpu = (subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
           if platform.system() == "Darwin" else platform.processor() or platform.machine())
    versions = {library: subprocess.check_output(["pkg-config", "--modversion", library], text=True).strip()
                for library in ("libzstd", *MEDIA_LIBS)}
    return {"cpu": cpu, "compiler": compiler, "library_versions": versions,
            "blosc_chunk_frames": chosen["chunk_frames"],
            "blosc_tuning_on_akiyo": tuning,
            "settings": {"xor_per_frame_zstd": "Production Fstandard codec, independent zstd level 3 residuals",
                         "gzip": "gzip level 6",
                         "zstd": "zstd level 3",
                         "blosc2_delta_zstd": "C-Blosc2 Delta with one frame per block and clevel 2",
                         "zstd_prefix": "One zstd level 3 frame per original frame, previous frame as a reference prefix",
                         "ffv1": "FFV1 v3, range_tab, context 1, four slices, slice CRCs, GOP 12, Matroska",
                         "x264_lossless": "libx264 QP 0, medium preset, Matroska"},
            "timing": "One-thread native medians with fresh codec contexts after warm-up; file I/O and launch excluded.",
            "results": results}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--sensitivity", action="store_true", help="also sweep Blosc2 chunk lengths on each holdout")
    print(json.dumps(benchmark(parser.parse_args().sensitivity), indent=2))
