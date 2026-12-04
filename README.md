# Fstandard

Fstandard is a lossless compressor for sequences of equally sized frames. It XORs each frame with its predecessor and compresses the residual in an independent Zstandard frame. Without a frame count, it writes a standard zstd stream.

[Open the benchmark](https://bentrd.github.io/Fstandard/) · [Recorded results and runners](benchmarks/) · [CLI source](fstandard.c)

## Use the codec

Build with a C11 compiler, `make`, `pkg-config`, and `libzstd`.

```sh
make
./Fstandard encode --frames 300 input.yuv output.zxr
./Fstandard decode output.zxr restored.yuv
cmp input.yuv restored.yuv
```

`--frames N` requires at least two equally sized, nonempty frames. Every byte of the input is restored in the original order. For an ordinary file, run `./Fstandard encode input.bin output.zst`. The decoder accepts both archive types. The native codec supports individual XOR frames up to 64 MiB.

A `.zxr` archive begins with `ZXR1` and a little-endian 32-bit frame count. Each following zstd frame contains one whole residual and declares its original length. Independent zstd frames reset the compression history. Pixel reconstruction still depends on previous frames, so a decoder reconstructs from the beginning of the bundle.

## Benchmarks

The table totals the three held-out 300-frame Xiph QCIF clips, Container, Foreman, and Coastguard. Akiyo was used to select the C-Blosc2 chunk length. All seven methods recovered identical YUV420p bytes. Timings sum each clip’s single-threaded median on an Apple M2, including codec setup and excluding disk I/O and process launch. Packed sizes include framing. For each clip, the Fstandard timing harness uses the production codec and its archive matches the CLI's output byte for byte. [Xiph test media](https://media.xiph.org/video/derf/) · [Recorded results](benchmarks/fstandard_video_results.json)

| Method | Total packed bytes | Encode | Decode |
|---|---:|---:|---:|
| **Fstandard, per-frame XOR + zstd** | **17,256,675** | 110.6 ms | 43.1 ms |
| gzip level 6 | 23,420,588 | 1,259.4 ms | 69.0 ms |
| Zstandard level 3 | 22,877,304 | 151.2 ms | 43.1 ms |
| C-Blosc2 Delta + zstd, 16-frame chunks | 21,624,652 | **95.1 ms** | 42.3 ms |
| Previous-frame zstd prefix | 24,726,424 | 121.2 ms | **38.1 ms** |
| FFV1 v3 | 15,922,166 | 903.0 ms | 1,139.3 ms |
| Lossless x264, QP 0 | **10,419,419** | 1,732.2 ms | 674.3 ms |

Fstandard used **24.6% fewer bytes than stock zstd** and took **26.8% less time to encode**. Their decode times were within 0.1 ms in total. Blosc2 encoded fastest, while the prefix method decoded fastest. Fstandard’s 20.2% size lead over the fixed Blosc2 configuration falls to 7.5% when Blosc2 gets the best of seven chunk lengths on each held-out clip. Each Blosc2 chunk can be decoded independently. [C-Blosc2 implementation](https://github.com/Blosc/c-blosc2/blob/v3.9.0/blosc/blosc2.c)

FFV1 and x264 produced smaller totals than Fstandard. Lossless x264 had the smallest output, at **39.6% fewer bytes than Fstandard**, and took about 15.7 times as long to encode on these clips.

### Reproduce the comparison

The runner fetches hash-pinned Xiph inputs and a pinned C-Blosc2 release. It builds the native executables in a temporary directory. In addition to the CLI prerequisites, it uses `liblz4`, `zlib`, FFmpeg development libraries (`libavcodec`, `libavformat`, `libavutil`) with libx264 support, `curl`, `tar`, and Python 3.10 or later. A local CMake is used when available. The runner otherwise stages a pinned CMake in its temporary build directory.

```sh
python3 -B benchmarks/delta_video_bench.py --sensitivity > fstandard_video_reproduced.json
```

The sensitivity option runs the Blosc2 chunk-length sweep. Compare the output with the [recorded results](benchmarks/fstandard_video_results.json). File sizes are deterministic with the recorded library versions. Timings depend on the machine and run conditions.

## Browser benchmark

The demo compresses local files in a browser worker and verifies the decoded output before offering a download. **Load benchmark** opens the current Fstandard comparison on the Xiph QCIF clips. Rank either set of results by packed size, encode time, or decode time. [Open the demo](https://bentrd.github.io/Fstandard/) · [Demo source](site/)

Choose a supported video such as H.264 MP4 or VP9 WebM to benchmark the first decoded YUV420p frames. The demo samples up to 60 frames at even coded dimensions within a 32 MiB decoded budget, from files up to 256 MiB. All codecs get the same raw pixels, and the benchmark times start after extraction. **Original file** compares the complete uploaded file bytes, including audio and container data, and is also available for codecs such as AV1. Downloads from **Video frames** restore the sampled pixels.

Gzip, zstd, and Fstandard can test any original file. For your own bundle of equal-sized raw records, enter the frame count to enable Fstandard's XOR mode, C-Blosc2 Delta + zstd, and previous-frame zstd prefixes. Enter the even pixel dimensions for unpackaged `yuv420p` frames to enable FFV1 and lossless x264. The browser uses its own JavaScript and WebAssembly engines. Its timings describe that browser run. [Browser dependencies and licenses](site/public/third-party.txt)

```sh
cd site
npm ci
npm run dev
```

Use Node.js 22.12 or later. The compiled browser module is included. To rebuild it from source, activate Emscripten 4.0.12 and run `python3 -B native/build.py` from `site/`.

The [Pages workflow](.github/workflows/pages.yml) builds and deploys the static site after a push to `main`. In the hosted repository, select **GitHub Actions** as the Pages source. [GitHub Pages publishing settings](https://docs.github.com/en/pages/getting-started-with-github-pages/configuring-a-publishing-source-for-your-github-pages-site)
