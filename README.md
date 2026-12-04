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

The table totals the three held-out 300-frame Xiph QCIF clips, Container, Foreman, and Coastguard. Akiyo was used to select the C-Blosc2 chunk length before evaluating the other clips. All methods recovered identical YUV420p bytes. Output sizes include all archive framing. The timing ranges span two native, single-threaded runs on an Apple M2, with codec setup included and file I/O and process launch outside the timers. [Xiph test media](https://media.xiph.org/video/derf/)

| Method | Total packed bytes | Encode | Decode |
|---|---:|---:|---:|
| **Fstandard default, per-frame XOR + zstd** | **17,256,675** | 107–109 ms | 38–39 ms |
| Single-stream XOR + zstd | 17,533,836 | 139–142 ms | 36–39 ms |
| C-Blosc2 Delta + zstd, 16-frame chunks | 21,624,652 | **94.7–94.8 ms** | 41.8–41.9 ms |
| Zstd with the previous frame as a reference prefix | 24,726,424 | 121–125 ms | 38–40 ms |

Fstandard used **20.2% fewer bytes than the selected Blosc2 configuration**. Blosc2 encoded **about 12–13% faster**, and Fstandard decoded **about 8–9% faster** in these two runs. A separate sensitivity sweep gave Blosc2 the smallest result per test clip across seven chunk lengths. That reduced Fstandard's size lead to **7.5%**. Each Blosc2 chunk can be decoded independently. C-Blosc2 3.9.0 used its Delta filter with one frame per block and `clevel=2`, which maps to zstd level 3. [C-Blosc2 implementation](https://github.com/Blosc/c-blosc2/blob/v3.9.0/blosc/blosc2.c)

Resetting zstd at each residual used **1.6% fewer bytes** and reduced encode time by **about 23%** compared with our earlier single-stream XOR. Decode times for the two layouts overlapped across runs. [Results with every clip and tuning run](benchmarks/delta_video_results.json)

Adjacent-frame XOR and reversible data filters have prior implementations. Fstandard measures this framing against nearby methods. The [benchmark directory](benchmarks/) also contains results for [raw images](benchmarks/hybrid_image_results.json), [fonts](benchmarks/hybrid_results.json), and [standard byte and video corpora](benchmarks/standard_compression_results.json), along with the original [model-counting experiments](benchmarks/m3_benchmark.py). The [FFV1 and x264 speed comparison](benchmarks/standard_video_speed_results.json) used the earlier single-stream XOR version.

### Reproduce the comparison

The runner fetches hash-pinned Xiph inputs and a pinned C-Blosc2 release. It builds the native executables in a temporary directory. In addition to the CLI prerequisites, it uses `liblz4`, `curl`, `tar`, and Python 3.10 or later. A local CMake is used when available. The runner otherwise stages a pinned CMake in its temporary build directory.

```sh
python3 -B benchmarks/delta_video_bench.py --sensitivity > delta_video_reproduced.json
```

The sensitivity option runs the Blosc2 chunk-length sweep. Compare the output with the [recorded results](benchmarks/delta_video_results.json). File sizes are deterministic with the recorded library versions. Timings depend on the machine and run conditions.

## Browser benchmark

The demo compresses local files in a browser worker and verifies the decoded output before offering a download. **Load benchmark** opens recorded native measurements for the Xiph QCIF clips and Canterbury Corpus. Rank either set of results by packed size, encode time, or decode time. [Open the demo](https://bentrd.github.io/Fstandard/) · [Demo source](site/)

Gzip, zstd, and Fstandard can test any file. Enter a frame count to enable Fstandard's XOR mode, C-Blosc2 Delta + zstd, and previous-frame zstd prefixes. To run FFV1 and lossless x264, use an unpackaged `yuv420p` file and enter its even width and height in pixels. The browser uses its own JavaScript and WebAssembly engines. Its timings describe that browser run, separately from the native table above. [Browser dependencies and licenses](site/public/third-party.txt)

```sh
cd site
npm ci
npm run dev
```

Use Node.js 22.12 or later. The compiled browser module is included. To rebuild it from source, activate Emscripten 4.0.12 and run `python3 -B native/build.py` from `site/`.

The [Pages workflow](.github/workflows/pages.yml) builds and deploys the static site after a push to `main`. In the hosted repository, select **GitHub Actions** as the Pages source. [GitHub Pages publishing settings](https://docs.github.com/en/pages/getting-started-with-github-pages/configuring-a-publishing-source-for-your-github-pages-site)
