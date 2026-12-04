import { compress, decompress, init as initZstd } from "@bokuweb/zstd-wasm";
import { gzipSync, gunzipSync } from "fflate";
import { createFfmpegCodecs, preparePackagedVideo, releaseFfmpegCodecs, videoCodecDefinitions } from "./ffmpeg-codecs.js";
import { createFrameXorCodec, equalFrameBytes } from "./frame-archives.js";
import { createNativeCodecs, nativeCodecDefinitions } from "./native-codecs.js";

const REPEATS = 3;
const ZSTD_LEVEL = 3;
const ZSTD = {
  id: "zstd",
  label: "Zstandard",
  description: "Stock Zstandard level 3. No frame or image structure required.",
  extension: ".zst",
  encode: (bytes) => compress(bytes, ZSTD_LEVEL),
  decode: (bytes) => decompress(bytes)
};
const GZIP = {
  id: "gzip",
  label: "gzip",
  description: "gzip level 6. No frame or image structure required.",
  extension: ".gz",
  encode: (bytes) => gzipSync(bytes, { level: 6, mtime: 0 }),
  decode: (bytes) => gunzipSync(bytes)
};

const codecs = new Map([[GZIP.id, GZIP]]);
const optionalCodecs = new Map([
  ...videoCodecDefinitions.map((definition) => [definition.id, { definition, load: createFfmpegCodecs }]),
  ...nativeCodecDefinitions.map((definition) => [definition.id, { definition, load: createNativeCodecs }])
]);
const optionalModules = new Map();
let active = false;

function message(error) {
  return error instanceof Error ? error.message : String(error);
}

function metadata({ id, label, description, requiresFrames, requiresGeometry }) {
  return { id, label, description, requiresFrames, requiresGeometry };
}

function sameBytes(expected, actual) {
  if (!(actual instanceof Uint8Array) || actual.length !== expected.length) return false;
  for (let index = 0; index < actual.length; index += 1) {
    if (expected[index] !== actual[index]) return false;
  }
  return true;
}

function median(values) {
  return values.sort((left, right) => left - right)[Math.floor(values.length / 2)];
}

async function roundTrip(codec, source, options) {
  const start = performance.now();
  const result = await codec.encode(source, options);
  const encodeMs = performance.now() - start;
  const frame = result instanceof Uint8Array ? { bytes: result } : result;
  if (!(frame?.bytes instanceof Uint8Array) || frame.bytes.length === 0) {
    throw new Error("Encoder did not return a packed byte stream.");
  }

  const decodeStart = performance.now();
  const decoded = await codec.decode(frame.bytes, { ...options, outputBytes: source.length });
  const decodeMs = performance.now() - decodeStart;
  if (!sameBytes(source, decoded)) throw new Error("Decoded bytes do not match the input.");
  return { frame, encodeMs, decodeMs };
}

async function benchmark(codec, source, options) {
  await roundTrip(codec, source, options);
  const encodeTimes = [];
  const decodeTimes = [];
  let encoded;
  for (let repeat = 0; repeat < REPEATS; repeat += 1) {
    const sample = await roundTrip(codec, source, options);
    encodeTimes.push(sample.encodeMs);
    decodeTimes.push(sample.decodeMs);
    encoded = sample.frame;
  }
  const compressed = encoded.bytes.slice().buffer;
  return {
    id: codec.id,
    label: codec.label,
    mode: encoded.mode,
    packedBytes: compressed.byteLength,
    encodeMs: median(encodeTimes),
    decodeMs: median(decodeTimes),
    verified: true,
    filename: encoded.extension ?? codec.extension,
    compressed
  };
}

function checkRequirements(definition, source, options) {
  if (!definition.requiresFrames && !definition.requiresGeometry) return;
  const { frameCount, width, height } = options;
  const frameBytes = equalFrameBytes(source.length, frameCount);
  if (definition.requiresGeometry &&
      (!Number.isSafeInteger(width) || !Number.isSafeInteger(height) ||
       width <= 0 || height <= 0 || width % 2 !== 0 || height % 2 !== 0 ||
       width * height * 3 / 2 !== frameBytes)) {
    throw new Error("Enter even width and height matching the raw YUV420p frames.");
  }
}

async function getCodec(algorithmId, source, options) {
  const core = codecs.get(algorithmId);
  if (core) {
    checkRequirements(core, source, options);
    return core;
  }
  const entry = optionalCodecs.get(algorithmId);
  if (!entry) throw new Error("This codec is unavailable in the browser.");
  checkRequirements(entry.definition, source, options);
  if (!optionalModules.has(entry.load)) optionalModules.set(entry.load, entry.load());
  try {
    const methods = await optionalModules.get(entry.load);
    const codec = methods.find(({ id }) => id === algorithmId);
    if (!codec) throw new Error("This codec is unavailable in its browser module.");
    return codec;
  } catch (error) {
    optionalModules.delete(entry.load);
    throw error;
  }
}

async function initialize() {
  const warnings = [];
  try {
    await initZstd();
    codecs.set(ZSTD.id, ZSTD);
    const xor = createFrameXorCodec(ZSTD);
    codecs.set(xor.id, xor);
  } catch (error) {
    warnings.push(`Zstandard did not initialize: ${message(error)}`);
  }
  self.postMessage({
    type: "ready",
    algorithms: [
      ...codecs.values(), ...Array.from(optionalCodecs.values(), ({ definition }) => definition)
    ].map(metadata),
    warnings
  });
}

const initialized = initialize();

async function prepareVideo({ preparationId, source }) {
  if (active) {
    self.postMessage({ type: "video_error", preparationId, message: "Another benchmark or video sample is running." });
    return;
  }
  active = true;
  try {
    if (!(source instanceof ArrayBuffer)) throw new Error("Expected a video file as bytes.");
    const sample = await preparePackagedVideo(new Uint8Array(source));
    self.postMessage({ type: "video_ready", preparationId, ...sample }, [sample.source]);
  } catch (error) {
    self.postMessage({ type: "video_error", preparationId, message: message(error) });
  } finally {
    releaseFfmpegCodecs();
    active = false;
  }
}

self.addEventListener("message", async ({ data }) => {
  if (data?.type === "prepare_video") {
    await prepareVideo(data);
    return;
  }
  if (data?.type !== "run") return;
  const { runId, source, options = {} } = data;
  if (active) {
    self.postMessage({ type: "error", runId, message: "Another benchmark is running." });
    return;
  }
  active = true;
  try {
    await initialized;
    if (!(source instanceof ArrayBuffer)) throw new Error("Expected an input file as bytes.");
    const bytes = new Uint8Array(source);
    const algorithmIds = options.algorithmIds ?? [...codecs.keys()];
    if (!Array.isArray(algorithmIds)) throw new Error("Expected a list of selected codecs.");
    for (const algorithmId of new Set(algorithmIds)) {
      self.postMessage({ type: "progress", runId, algorithmId, status: "running" });
      try {
        const codec = await getCodec(algorithmId, bytes, options);
        const result = await benchmark(codec, bytes, options);
        self.postMessage({ type: "result", runId, result }, [result.compressed]);
      } catch (error) {
        self.postMessage({ type: "error", runId, algorithmId, message: message(error) });
      } finally {
        if (optionalModules.delete(createFfmpegCodecs)) releaseFfmpegCodecs();
      }
    }
  } catch (error) {
    self.postMessage({ type: "error", runId, message: message(error) });
  } finally {
    active = false;
    self.postMessage({ type: "done", runId });
  }
});
