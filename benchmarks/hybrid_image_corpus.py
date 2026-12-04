"""Reproduce the larger image inputs for the hybrid benchmark in memory.

The public source files are SHA-256 pinned. The two aligned sequences retain
source sample values. The Kodak pixels are center-cropped to a shared geometry,
and their original PNG files also form a separate exact-byte archive input.
"""

import tarfile
from collections.abc import Iterator
from hashlib import sha256
from io import BytesIO

from PIL import Image

from m2_font import run

ImageCase = tuple[str, bytes, int, dict[str, object]]

CELLS_URL = (
    "https://gitlab.com/scikit-image/data/-/raw/2cdc5ce89b334d28f06a58c9f0ca21aa6992a5ba/cells3d.tif"
)
CELLS_SHA256 = "afc7c7d80d38bfde09788b4064ac1e64ec14e88454ab785ebdc8dbba5ca3b222"
AKIYO_URL = "https://media.xiph.org/video/derf/y4m/akiyo_qcif.y4m"
AKIYO_SHA256 = "df88d83cbf6d99f3ec41f2c1fd2e67665d2a71ff8caa08f8b6bc46bf4567ea2e"
KODAK_BASE = "https://r0k.us/graphics/kodak/kodak/"
KODAK_FILES = (
    ("kodim01.png", "a56e27cbf5f843c048b6af1d6e090760e9c92fadba88b7dee0205918a37523bd"),
    ("kodim04.png", "e3b946107c5d3441c022f678d0c3caf1e224d81b1604ba840a4f88e562de61aa"),
    ("kodim07.png", "b77d3f006f42414bb242222e0482e750c0fb9e5ee8d4bed2f6f11c5605fe54a4"),
    ("kodim10.png", "9dfb70f5867c29ff9ed6313683f19b3d867849e40fbc0c4c54a4a89df341cf23"),
    ("kodim13.png", "bc34a3ce58dea09dce1704c997171602de90cb34d0c8503a988b77f473d39b08"),
    ("kodim16.png", "a89c7268ccd4718ba424a99fc4643c572cf692ca6eae887185ceb4e9f11d2e54"),
    ("kodim19.png", "b7450b264b1b0a411390d8931b112c27905a992520fc90569dc4b920aa32bbdc"),
    ("kodim23.png", "e3111a2fd4da24af15d6459ef9eacfe54106b38e27b4a21821b75c3f5d2d5baf"),
)


def _download(url: str, expected_hash: str) -> bytes:
    data = run(["curl", "-fsSL", "--retry", "1", "--max-time", "25", url], b"")
    if sha256(data).hexdigest() != expected_hash:
        raise ValueError(f"source SHA-256 did not match for {url}")
    return data


def _cells() -> ImageCase:
    tiff = _download(CELLS_URL, CELLS_SHA256)
    if tiff[:4] != b"II*\0":
        raise ValueError("Cells3D source must be little-endian TIFF")
    frame_count = 60
    with Image.open(BytesIO(tiff)) as source:
        if source.n_frames != 2 * frame_count:
            raise ValueError("unexpected Cells3D page count")
        frames = []
        for plane in range(frame_count):
            source.seek(2 * plane)
            if source.mode != "I;16" or source.size != (256, 256):
                raise ValueError(f"unexpected geometry or mode in Cells3D plane {plane}")
            frames.append(source.tobytes())
    return "Cells3D membrane stack", b"".join(frames), frame_count, {
        "kind": "aligned-volume",
        "urls": [CELLS_URL],
        "source_sha256": [CELLS_SHA256],
        "source_dimensions": [60, 2, 256, 256],
        "source_axes": "ZCYX",
        "frame_dimensions": [256, 256],
        "planes": [[256, 256]],
        "dtype": "uint16-le",
        "layout": "ZYX",
        "decoded": True,
        "transform": "Decode TIFF, retain channel 0 (membrane) at all Z positions; no resampling.",
    }


def _akiyo() -> ImageCase:
    source = _download(AKIYO_URL, AKIYO_SHA256)
    header = b"YUV4MPEG2 W176 H144 F30000:1001 Ip A128:117\n"
    width, height = 176, 144
    frame_bytes = width * height * 3 // 2
    marker = b"FRAME\n"
    stride = len(marker) + frame_bytes
    if not source.startswith(header) or len(source) != len(header) + 300 * stride:
        raise ValueError("unexpected Akiyo QCIF Y4M geometry or length")
    frame_count = 96
    frames = []
    for frame_index in range(frame_count):
        start = len(header) + frame_index * stride
        if not source.startswith(marker, start):
            raise ValueError(f"unexpected Akiyo frame header at frame {frame_index}")
        frames.append(source[start + len(marker):start + stride])
    return "Akiyo QCIF video", b"".join(frames), frame_count, {
        "kind": "aligned-video",
        "urls": [AKIYO_URL],
        "source_sha256": [AKIYO_SHA256],
        "source_dimensions": [300, width, height],
        "source_axes": "frames,width,height (luma)",
        "frame_dimensions": [width, height],
        "planes": [[width, height], [width // 2, height // 2], [width // 2, height // 2]],
        "dtype": "uint8",
        "layout": "YUV420P",
        "decoded": False,
        "transform": "Extract native planar samples of frames 0 through 95; remove Y4M headers.",
    }


def _kodak() -> Iterator[ImageCase]:
    archive = BytesIO()
    frames = []
    source_dimensions = []
    crop_boxes = []
    crop_size = 512
    with tarfile.open(fileobj=archive, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, digest in KODAK_FILES:
            png = _download(KODAK_BASE + name, digest)
            member = tarfile.TarInfo(name)
            member.mode = 0o644
            member.size = len(png)
            tar.addfile(member, BytesIO(png))
            with Image.open(BytesIO(png)) as source:
                width, height = source.size
                if source.format != "PNG" or source.mode != "RGB" or sorted(source.size) != [512, 768]:
                    raise ValueError(f"expected a Kodak 24-bit RGB PNG, got {name} with {source.mode} {source.size}")
                left, top = (width - crop_size) // 2, (height - crop_size) // 2
                box = (left, top, left + crop_size, top + crop_size)
                frames.append(source.crop(box).tobytes())
                source_dimensions.append([width, height])
                crop_boxes.append(list(box))
    originals = {
        "urls": [KODAK_BASE + name for name, _ in KODAK_FILES],
        "source_sha256": [digest for _, digest in KODAK_FILES],
        "source_dimensions": source_dimensions,
        "source_axes": "width,height per PNG in archive order",
    }
    yield "Kodak RGB photographs", b"".join(frames), len(frames), {
        **originals,
        "kind": "unrelated-photos",
        "frame_dimensions": [crop_size, crop_size],
        "dtype": "uint8",
        "layout": "RGB24",
        "decoded": True,
        "crop_boxes": crop_boxes,
        "transform": "Decode and center-crop each PNG to 512×512; no resampling or color conversion.",
    }
    yield "Kodak original PNG archive", archive.getvalue(), 0, {
        **originals,
        "kind": "opaque-archive",
        "frame_dimensions": None,
        "dtype": "bytes",
        "layout": "USTAR",
        "decoded": False,
        "transform": "Store the original PNG payloads byte for byte in fixed order with zero mtimes and owner IDs.",
    }


def image_cases() -> Iterator[ImageCase]:
    """Yield (label, bytes, equal-sized frame count, metadata), or zero frames for the archive."""
    for load in (_cells, _akiyo):
        label, data, frame_count, metadata = load()
        yield label, data, frame_count, {**metadata, "sha256": sha256(data).hexdigest()}
    for label, data, frame_count, metadata in _kodak():
        yield label, data, frame_count, {**metadata, "sha256": sha256(data).hexdigest()}
