"""Build the C-Blosc2 Delta benchmark under a caller-owned temporary directory."""

import hashlib
import os
import shlex
import shutil
import subprocess
import sys
from pathlib import Path


BLOSC2_VERSION = "3.9.0"
SOURCE_COMMIT = "f272a2c99a1423e14be1d49deee1a5f60de1fea9"
SOURCE_SHA256 = "0d15fd7170fe958ec241de1992510e000125359a6ddf51afe1d773e09b7796b5"
SOURCE_URL = f"https://codeload.github.com/Blosc/c-blosc2/tar.gz/{SOURCE_COMMIT}"
CMAKE_VERSION = "3.31.6"


def build_delta_blosc(directory: Path) -> Path:
    """Return a benchmark binary linked to pinned C-Blosc2 and local libzstd/liblz4."""
    directory = Path(directory).resolve() / "delta-blosc2"
    directory.mkdir()
    archive = directory / "source.tar.gz"
    subprocess.run(["curl", "-fsSL", "--max-time", "60", SOURCE_URL, "-o", str(archive)], check=True)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SOURCE_SHA256:
        raise ValueError(f"C-Blosc2 {BLOSC2_VERSION} source archive SHA-256 mismatch")
    subprocess.run(["tar", "-xzf", str(archive), "-C", str(directory)], check=True)

    cmake = shutil.which("cmake")
    if cmake is None:
        cmake_tool = directory / "cmake-tool"
        subprocess.run(
            [
                sys.executable, "-m", "pip", "install", "--disable-pip-version-check",
                "--quiet", "--no-cache-dir", "--target", str(cmake_tool), f"cmake=={CMAKE_VERSION}",
            ],
            check=True,
            stdout=sys.stderr,
        )
        cmake = str(cmake_tool / "cmake" / "data" / "bin" / "cmake")

    pkg_flags = subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "libzstd", "liblz4"], text=True
    )
    prefixes = {
        subprocess.check_output(["pkg-config", "--variable=prefix", library], text=True).strip()
        for library in ("libzstd", "liblz4")
    }
    source = directory / f"c-blosc2-{SOURCE_COMMIT}"
    build = directory / "build"
    install = directory / "install"
    subprocess.run(
        [
            cmake, "-S", str(source), "-B", str(build), "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_INSTALL_PREFIX={install}", "-DCMAKE_INSTALL_LIBDIR=lib",
            f"-DCMAKE_PREFIX_PATH={';'.join(sorted(prefixes))}",
            "-DBLOSC_DEPENDENCY_MODE=EXTERNAL", "-DDEACTIVATE_ZLIB=ON",
            "-DBLOSC_ENABLE_ZFP=OFF", "-DBUILD_STATIC=ON", "-DBUILD_SHARED=OFF",
            "-DBUILD_TESTS=OFF", "-DBUILD_FUZZERS=OFF", "-DBUILD_BENCHMARKS=OFF",
            "-DBUILD_EXAMPLES=OFF", "-DBUILD_PLUGINS=OFF",
        ],
        check=True,
        stdout=sys.stderr,
    )
    subprocess.run([cmake, "--build", str(build), "--parallel", "4"], check=True, stdout=sys.stderr)
    subprocess.run([cmake, "--install", str(build)], check=True, stdout=sys.stderr)

    executable = directory / "delta_blosc_bench"
    compiler = shlex.split(os.environ.get("CC", "cc"))
    subprocess.run(
        [
            *compiler, "-std=c11", "-O3", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
            "-isystem", str(install / "include"), str(Path(__file__).with_name("delta_blosc_bench.c")),
            str(install / "lib" / "libblosc2.a"), *shlex.split(pkg_flags),
            "-pthread", "-lm", "-o", str(executable),
        ],
        check=True,
    )
    return executable
