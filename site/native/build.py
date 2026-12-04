"""Rebuild the checked-in browser codec module with Emscripten 4.0.12."""

import hashlib
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


COMMIT = "f272a2c99a1423e14be1d49deee1a5f60de1fea9"  # C-Blosc2 3.9.0
SOURCE_HASH = "0d15fd7170fe958ec241de1992510e000125359a6ddf51afe1d773e09b7796b5"
HERE = Path(__file__).resolve().parent
SITE = HERE.parent


def run(*arguments):
    subprocess.run(arguments, check=True)


def cmake_path(workspace):
    cmake = shutil.which("cmake")
    if cmake:
        return cmake
    target = workspace / "cmake-tool"
    run(sys.executable, "-m", "pip", "install", "--quiet", "--no-cache-dir",
        "--target", str(target), "cmake==3.31.6")
    return str(target / "cmake" / "data" / "bin" / "cmake")


def build(workspace):
    archive = workspace / "source.tar.gz"
    run("curl", "-fsSL", "--max-time", "60", f"https://codeload.github.com/Blosc/c-blosc2/tar.gz/{COMMIT}",
        "-o", str(archive))
    if hashlib.sha256(archive.read_bytes()).hexdigest() != SOURCE_HASH:
        raise ValueError("C-Blosc2 source hash mismatch")
    run("tar", "-xzf", str(archive), "-C", str(workspace))
    source = workspace / f"c-blosc2-{COMMIT}"
    cmake = cmake_path(workspace)
    output = workspace / "build"
    install = workspace / "install"
    run("emcmake", cmake, "-S", str(source), "-B", str(output), "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_INSTALL_PREFIX={install}", "-DCMAKE_INSTALL_LIBDIR=lib",
        "-DBLOSC_DEPENDENCY_MODE=BUNDLED", "-DDEACTIVATE_ZLIB=ON", "-DBLOSC_ENABLE_ZFP=OFF",
        "-DBUILD_STATIC=ON", "-DBUILD_SHARED=OFF", "-DBUILD_TESTS=OFF", "-DBUILD_PLUGINS=OFF",
        "-DBUILD_FUZZERS=OFF", "-DBUILD_BENCHMARKS=OFF", "-DBUILD_EXAMPLES=OFF",
        "-DCMAKE_HAVE_LIBC_PTHREAD=1", "-DTHREADS_PREFER_PTHREAD_FLAG=OFF")
    run(cmake, "--build", str(output), "--parallel", "4")
    run(cmake, "--install", str(output))

    zstd_source = output / "_deps" / "zstd-src"
    lz4_source = output / "_deps" / "lz4-src"
    zstd_header = zstd_source / "lib" / "zstd.h"
    dependency_archives = [next(output.glob(f"**/lib{name}.a")) for name in ("zstd", "lz4")]
    exports = ("_malloc,_free,_framez_blosc_encode,_framez_blosc_decode,"
               "_framez_prefix_encode,_framez_prefix_decode")
    module = workspace / "framez-native.mjs"
    run("emcc", "-O3", "-flto", "-I", str(install / "include"), "-I", str(zstd_header.parent),
        str(HERE / "browser-codecs.c"), str(install / "lib" / "libblosc2.a"),
        *map(str, dependency_archives),
        "--no-entry", "-sEXPORT_ES6=1", "-sMODULARIZE=1", "-sENVIRONMENT=web,worker",
        "-sFILESYSTEM=0", "-sALLOW_MEMORY_GROWTH=1", "-sMAXIMUM_MEMORY=536870912",
        "-sSTACK_SIZE=131072", "-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAPU32",
        f"-sEXPORTED_FUNCTIONS={exports}", "-o", str(module))

    generated = SITE / "src" / "generated"
    generated.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(module, generated / module.name)
    shutil.copyfile(module.with_suffix(".wasm"), generated / "framez-native.wasm")
    licenses = SITE / "public" / "licenses"
    licenses.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / "LICENSE.txt", licenses / "c-blosc2.txt")
    for name in ("FASTLZ", "BITSHUFFLE"):
        shutil.copyfile(source / "LICENSES" / f"{name}.txt", licenses / f"{name.lower()}.txt")
    shutil.copyfile(zstd_source / "LICENSE", licenses / "zstd.txt")
    shutil.copyfile(lz4_source / "lib" / "LICENSE", licenses / "lz4.txt")


if __name__ == "__main__":
    if not shutil.which("emcc"):
        raise SystemExit("Activate Emscripten 4.0.12 before rebuilding the browser module")
    with tempfile.TemporaryDirectory(prefix="framez-browser-build-") as temporary:
        build(Path(temporary))
