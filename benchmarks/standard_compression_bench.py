"""Run the existing frame-aware zstd benchmark on Canterbury and Xiph samples.

Run with python3 -B standard_compression_bench.py. The runner passes frame_count=0
for files without frame geometry. FFmpeg references contribute sizes only, and
all native timings use the same C harness.
"""

import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

from hybrid_image_bench import build, verify
from standard_byte_corpus import (
    CANTERBURY_ARCHIVE_SHA256,
    CANTERBURY_ARCHIVE_URL,
    CANTERBURY_URL,
    canterbury_files,
)
from standard_video_corpus import video_cases
from standard_video_reference import ffv1_size, x264_lossless_size


XIPH_URL = "https://media.xiph.org/video/derf/"


def native_case(executable, sample, data, frames):
    sample.write_bytes(data)
    result = json.loads(subprocess.check_output([str(executable), str(sample), str(frames)], text=True))
    verify(result, data, frames)
    return {"input_sha256": hashlib.sha256(data).hexdigest(), "frame_count": frames, **result}


def benchmark():
    with tempfile.TemporaryDirectory(prefix="standard-compression-") as temporary:
        directory = Path(temporary)
        executable = directory / "hybrid_images"
        sample = directory / "source.bin"
        compiler = build(executable)
        canterbury = [
            {"dataset": name, **native_case(executable, sample, data, 0)}
            for name, data in canterbury_files()
        ]
        videos = []
        for name, data, frames, metadata in video_cases():
            result = native_case(executable, sample, data, frames)
            assert result["input_sha256"] == metadata["sha256"]
            geometry = (metadata["width"], metadata["height"], metadata["fps_num"], metadata["fps_den"])
            references = {
                "ffv1": ffv1_size(data, *geometry),
                "x264_lossless": x264_lossless_size(data, *geometry),
            }
            videos.append({"dataset": name, **metadata, **result, "video_reference_bytes": references})

    cpu = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    ffmpeg = subprocess.check_output(["ffmpeg", "-version"], text=True).splitlines()[0]
    return {
        "cpu": cpu, "compiler": compiler, "ffmpeg": ffmpeg,
        "native_levels": {"gzip": 6, "zstd": 3},
        "video_reference_formats": {"ffv1": "FFV1 level 3 in Matroska",
                                    "x264_lossless": "libx264 QP 0, medium preset, in Matroska"},
        "notes": {
            "canterbury_fallback": "Without frame geometry the wrapper uses the direct native zstd path.",
            "video_reference_scope": "Lossless reference files contain playback geometry; native frames restore raw pixels.",
            "timing": "Native medians use warmed, reused contexts. FFmpeg comparisons are size-only.",
        },
        "canterbury": {"source_url": CANTERBURY_URL, "archive_url": CANTERBURY_ARCHIVE_URL,
                       "archive_sha256": CANTERBURY_ARCHIVE_SHA256, "results": canterbury},
        "xiph_video": {"source_url": XIPH_URL, "results": videos},
    }


if __name__ == "__main__":
    print(json.dumps(benchmark(), indent=2))
