const { delta_video, standard_video_speed, standard_compression } = __RECORDED_BENCHMARKS__;

const labels = {
  xor_per_frame_zstd: "Fstandard (per-frame XOR + zstd)",
  frame_xor_zstd: "Single-stream XOR + zstd",
  blosc2_delta_zstd: "C-Blosc2 Delta + zstd (16-frame chunks)",
  zstd_prefix: "Previous-frame zstd prefix",
  ffv1: "FFV1",
  x264_lossless: "Lossless x264",
  gzip: "gzip",
  zstd: "Zstandard",
  interleaved_zstd: "Interleaved + zstd",
  adaptive_zstd: "Adaptive transform + zstd",
};

const heldOut = delta_video.results.filter((clip) => !clip.development);
const total = {
  dataset: "Held-out total (3 clips)",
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

function suite(label, file, report, datasets, methodology) {
  return {
    label,
    presets: datasets.map((dataset) => ({
      name: dataset.development ? `${dataset.dataset} (tuning clip)` : dataset.dataset,
      rawBytes: dataset.raw_bytes,
      frames: dataset.frame_count,
      width: dataset.width,
      height: dataset.height,
      cpu: report.cpu,
      methodology,
      source: `https://github.com/bentrd/Fstandard/blob/main/benchmarks/${file}_results.json`,
      rows: [...dataset.rows, ...Object.entries(dataset.video_reference_bytes ?? {})
        .map(([id, bytes]) => ({ id, bytes }))].map((row) => ({
        id: row.id,
        label: labels[row.id] ?? row.id,
        packedBytes: row.bytes,
        encodeMs: row.encode_us / 1000,
        decodeMs: row.decode_us / 1000,
        verified: true,
      })),
    })),
  };
}

export const benchmarkSuites = [
  suite("Xiph QCIF · Fstandard default", "delta_video", delta_video, [total, ...heldOut, ...delta_video.results.filter((clip) => clip.development)],
    `First recorded run. ${delta_video.timing}`),
  suite("Xiph QCIF · FFV1 and x264", "standard_video_speed", standard_video_speed, standard_video_speed.results,
    `This run used the earlier single-stream XOR. ${standard_video_speed.scope}`),
  suite("Xiph QCIF · gzip and zstd", "standard_compression", standard_compression, standard_compression.xiph_video.results,
    standard_compression.notes.timing),
  suite("Canterbury Corpus", "standard_compression", standard_compression, standard_compression.canterbury.results,
    "Native medians with warmed, reused contexts. Fstandard uses stock Zstandard for these inputs."),
];
