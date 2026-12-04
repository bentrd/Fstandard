"""Full QCIF clips for the lossless video benchmark.

The Xiph-hosted source files are SHA-256 pinned. The loader removes Y4M
framing and preserves all 300 native Y, U, and V planes in frame order.
"""

from collections.abc import Iterator
from hashlib import sha256

from m2_font import run

VideoCase = tuple[str, bytes, int, dict[str, object]]

XIPH_QCIF = "https://media.xiph.org/video/derf/y4m/"
WIDTH, HEIGHT = 176, 144
FPS_NUM, FPS_DEN = 30000, 1001
FRAME_COUNT = 300
FRAME_BYTES = WIDTH * HEIGHT * 3 // 2
FRAME_MARKER = b"FRAME\n"
Y4M_HEADER = f"YUV4MPEG2 W{WIDTH} H{HEIGHT} F{FPS_NUM}:{FPS_DEN} Ip A128:117\n".encode("ascii")

# Akiyo was used during development. The three validation clips were selected
# for their different scenes and motion before comparing codecs.
CLIPS = (
    ("Akiyo", "df88d83cbf6d99f3ec41f2c1fd2e67665d2a71ff8caa08f8b6bc46bf4567ea2e", True),
    ("Container", "dcb97fbd0a93d4f95eba39854d1f10fb757cd8acf9c2c06caeafa8884fc83a4b", False),
    ("Foreman", "9b37e95ae2d06b3b173d6130965f450009216084bae12b2025248814baf057af", False),
    ("Coastguard", "94b615bcb5f89edc601b0e570a599ef584e066e647647b9b5d8b70fb8ebb0146", False),
)


def _strip_y4m(source: bytes, label: str) -> bytes:
    """Check the pinned QCIF stream layout and return its native planar pixels."""
    header_bytes = len(Y4M_HEADER)
    stride = len(FRAME_MARKER) + FRAME_BYTES
    expected_size = header_bytes + FRAME_COUNT * stride
    if not source.startswith(Y4M_HEADER) or len(source) != expected_size:
        raise ValueError(f"{label} has an unexpected Y4M header or length")

    frames = []
    view = memoryview(source)
    for frame_index in range(FRAME_COUNT):
        start = header_bytes + frame_index * stride
        if not source.startswith(FRAME_MARKER, start):
            raise ValueError(f"{label} has an unexpected Y4M header for frame {frame_index}")
        frames.append(view[start + len(FRAME_MARKER):start + stride])
    return b"".join(frames)


def video_cases() -> Iterator[VideoCase]:
    """Yield the clip label, native frame bytes, frame count, and source metadata."""
    for label, digest, development in CLIPS:
        url = f"{XIPH_QCIF}{label.lower()}_qcif.y4m"
        source = run(["curl", "-fsSL", "--retry", "1", "--max-time", "25", url], b"")
        if sha256(source).hexdigest() != digest:
            raise ValueError(f"source SHA-256 did not match for {url}")
        raw = _strip_y4m(source, label)
        yield label, raw, FRAME_COUNT, {
            "source_url": url,
            "source_sha256": digest,
            "sha256": sha256(raw).hexdigest(),
            "width": WIDTH,
            "height": HEIGHT,
            "fps_num": FPS_NUM,
            "fps_den": FPS_DEN,
            "chroma": "420",
            "chroma_location": "unspecified",
            "pixel_format": "yuv420p",
            "frame_bytes": FRAME_BYTES,
            "development": development,
        }
