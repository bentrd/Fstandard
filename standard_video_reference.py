"""Measure complete lossless Matroska streams with FFmpeg on raw YUV420P.

Use the returned sizes as references. The calls include FFmpeg process startup,
temporary-file I/O and byte-exact decode verification.
"""

import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory


def _ffmpeg(arguments: list[str], input_bytes: bytes | None = None) -> bytes:
    command = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-xerror"]
    result = subprocess.run(command + arguments, input=input_bytes, capture_output=True)
    if result.returncode:
        detail = result.stderr.decode(errors="replace").strip()
        raise RuntimeError(f"FFmpeg exited with status {result.returncode}: {detail}")
    return result.stdout


def _matroska_size(
    raw_bytes: bytes,
    width: int,
    height: int,
    fps_num: int,
    fps_den: int,
    encoder_options: list[str],
) -> int:
    if width <= 0 or height <= 0 or width % 2 or height % 2:
        raise ValueError("YUV420P width and height must be positive even integers")
    if fps_num <= 0 or fps_den <= 0:
        raise ValueError("frame rate numerator and denominator must be positive")
    frame_bytes = width * height * 3 // 2
    if not raw_bytes or len(raw_bytes) % frame_bytes:
        raise ValueError("expected at least one complete YUV420P frame")

    with TemporaryDirectory(prefix="video-size-reference-") as directory:
        frame_path = Path(directory) / "reference.mkv"
        _ffmpeg(
            [
                "-f", "rawvideo", "-pixel_format", "yuv420p",
                "-video_size", f"{width}x{height}", "-framerate", f"{fps_num}/{fps_den}",
                "-i", "pipe:0", "-map", "0:v:0",
                "-pix_fmt", "+yuv420p", "-fps_mode", "passthrough",
                "-threads:v", "1", "-flags:v", "+bitexact", *encoder_options,
                "-fflags", "+bitexact", "-f", "matroska", str(frame_path),
            ],
            raw_bytes,
        )
        decoded = _ffmpeg(
            [
                "-threads:v", "1", "-i", str(frame_path), "-map", "0:v:0",
                "-c:v", "rawvideo", "-pix_fmt", "+yuv420p", "-fps_mode", "passthrough",
                "-threads:v", "1", "-f", "rawvideo", "pipe:1",
            ]
        )
        if decoded != raw_bytes:
            raise RuntimeError("Matroska reference failed byte-exact YUV420P verification")
        return frame_path.stat().st_size


def ffv1_size(raw_bytes: bytes, width: int, height: int, fps_num: int, fps_den: int) -> int:
    """Return bytes for FFV1 v3, range coder, context 1, four slices and slice CRCs.

    The encoder uses one thread and a 12-frame GOP. Matroska overhead is included.
    """
    return _matroska_size(
        raw_bytes, width, height, fps_num, fps_den,
        [
            "-c:v", "ffv1", "-level", "3", "-coder", "range_tab", "-context", "1",
            "-slices", "4", "-slicecrc", "1", "-g", "12",
        ],
    )


def x264_lossless_size(
    raw_bytes: bytes, width: int, height: int, fps_num: int, fps_den: int
) -> int:
    """Return bytes for single-threaded libx264 at QP 0 with the medium preset."""
    return _matroska_size(
        raw_bytes, width, height, fps_num, fps_den,
        ["-c:v", "libx264", "-qp", "0", "-preset", "medium"],
    )
