const report = __FSTANDARD_VIDEO_RESULTS__;

const labels = {
  xor_per_frame_zstd: "Fstandard (per-frame XOR + zstd)",
  blosc2_delta_zstd: `C-Blosc2 Delta + zstd (${report.blosc_chunk_frames}-frame chunks)`,
  zstd_prefix: "Previous-frame zstd prefix",
  ffv1: "FFV1",
  x264_lossless: "Lossless x264",
  gzip: "gzip",
  zstd: "Zstandard",
};

const heldOut = report.results.filter((clip) => !clip.development);
const total = {
  dataset: `Held-out total (${heldOut.length} clips)`,
  raw_bytes: heldOut.reduce((sum, clip) => sum + clip.raw_bytes, 0),
  frame_count: heldOut.reduce((sum, clip) => sum + clip.frame_count, 0),
  width: heldOut[0].width,
  height: heldOut[0].height,
  rows: heldOut[0].rows.map(({ id }) => {
    const records = heldOut.map((clip) => clip.rows.find((row) => row.id === id));
    return {
      id,
      bytes: records.reduce((sum, row) => sum + row.bytes, 0),
      encode_us: records.reduce((sum, row) => sum + row.encode_us, 0),
      decode_us: records.reduce((sum, row) => sum + row.decode_us, 0),
    };
  }),
};

const tuning = report.results.filter((clip) => clip.development);

export const recordedBenchmarks = [total, ...heldOut, ...tuning].map((dataset) => ({
  name: dataset.development ? `${dataset.dataset} (tuning clip)` : dataset.dataset,
  rawBytes: dataset.raw_bytes,
  frames: dataset.frame_count,
  width: dataset.width,
  height: dataset.height,
  cpu: report.cpu,
  methodology: report.timing,
  source: "https://github.com/bentrd/Fstandard/blob/main/benchmarks/fstandard_video_results.json",
  rows: dataset.rows.map((row) => ({
    id: row.id,
    label: labels[row.id] ?? row.id,
    packedBytes: row.bytes,
    encodeMs: row.encode_us / 1000,
    decodeMs: row.decode_us / 1000,
    verified: true,
  })),
}));
