"""Build and run the native row-grouping benchmark on the original and fresh fonts.

Run with python3 -B hybrid_bench.py. Requires a C compiler, pkg-config, zlib,
and libzstd. The compiled benchmark and input rasters live in a temporary directory.
"""

import hashlib
import json
import os
import platform
import random
import shlex
import subprocess
import tempfile
from pathlib import Path

from hybrid_corpus import fresh_fonts, validation_fonts
from m2_font import font_splits
from m2_transfer import load_font


METHODS = ("gzip", "zstd", "row_grouped_zstd", "adaptive_zstd")
BUNDLE_METHOD = "interleaved_fonts_zstd"
ORIGINAL_FONT = "https://github.com/dhepper/font8x8/blob/8e279d2d864e79128e96188a6b9526cfa3fbfef9/font8x8_basic.h"
ACORN = "https://github.com/torvalds/linux/blob/v6.12/lib/fonts/font_acorn_8x8.c"


def build(executable):
    flags = subprocess.check_output(["pkg-config", "--cflags", "--libs", "libzstd"], text=True)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    source = Path(__file__).with_name("hybrid_font.c")
    subprocess.run([*compiler, "-std=c11", "-O3", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
                    str(source), *shlex.split(flags), "-lz", "-o", str(executable)], check=True)
    return subprocess.check_output([*compiler, "--version"], text=True).splitlines()[0]


def bundle(name, split, fonts):
    components = [{"dataset": label, "source_url": url, "source_sha256": hashlib.sha256(data).hexdigest()}
                  for label, url, data in fonts]
    return name, split, None, b"".join(data for _, _, data in fonts), components


def cases():
    yield "font8x8 held-out", "development", ORIGINAL_FONT, font_splits()[1], None
    yield "Acorn", "development", ACORN, load_font(), None
    fresh = tuple(fresh_fonts())
    if len(fresh) < 3 or len({data for _, _, data in fresh}) != len(fresh):
        raise ValueError("expected at least three distinct fresh fonts")
    for name, url, data in fresh:
        yield name, "fresh", url, data, None
    yield bundle("Fresh fonts combined", "bundle", fresh)
    validation = tuple(validation_fonts())
    if len(validation) < 3 or len({data for _, _, data in (*fresh, *validation)}) != len(fresh) + len(validation):
        raise ValueError("expected distinct validation fonts")
    yield bundle("Validation fonts combined", "validation_bundle", validation)
    yield "Seeded random bytes", "control", None, random.Random(20261204).randbytes(8192), None


def benchmark():
    datasets = list(cases())
    with tempfile.TemporaryDirectory(prefix="hybrid-font-") as temporary:
        directory = Path(temporary)
        executable = directory / "hybrid_font"
        compiler = build(executable)
        sample = directory / "input.bin"
        results = []
        for name, split, source_url, data, components in datasets:
            if not data or len(data) % 8:
                raise ValueError(f"{name} does not contain complete 8-row records")
            sample.write_bytes(data)
            is_bundle = split in ("bundle", "validation_bundle")
            arguments = ["--font-bundle"] if is_bundle else []
            measured = json.loads(subprocess.check_output([str(executable), str(sample), *arguments], text=True))
            rows = {row["id"]: row for row in measured["rows"]}
            expected = (*METHODS, BUNDLE_METHOD) if is_bundle else METHODS
            assert measured["raw_bytes"] == len(data) and set(rows) == set(expected)
            assert rows["adaptive_zstd"]["bytes"] == min(
                rows["zstd"]["bytes"], rows["row_grouped_zstd"]["bytes"]
            )
            assert all(row[field] > 0 for row in rows.values() for field in ("encode_us", "decode_us"))
            result = {"dataset": name, "split": split, "source_url": source_url,
                      "source_sha256": hashlib.sha256(data).hexdigest(), **measured}
            if components is not None:
                result["components"] = components
            results.append(result)

    cpu = subprocess.check_output(["sysctl", "-n", "machdep.cpu.brand_string"], text=True).strip()
    return {"cpu": cpu, "architecture": platform.machine(), "compiler": compiler,
            "levels": {"gzip": 6, "zstd": 3},
            "timing": "Median microseconds per operation over seven calibrated batches with reused contexts.",
            "zstd_frame": {"content_size": True, "checksum": False},
            "bundle_layout_selection": "Interleaving was selected after testing the axes of Fresh fonts combined.",
            "results": results}


if __name__ == "__main__":
    print(json.dumps(benchmark(), indent=2))
