const factory = import.meta.glob("./generated/framez-native.mjs", { import: "default" })
  ["./generated/framez-native.mjs"];
const wasmAsset = import.meta.glob("./generated/framez-native.wasm", { query: "?url", import: "default" })
  ["./generated/framez-native.wasm"];
const MAX_NATIVE_BYTES = 0x7fffffff;
const methods = [
  {
    id: "blosc2_delta_zstd",
    label: "C-Blosc2 Delta + Zstandard",
    description: "C-Blosc2 WASM, one frame per block and 16 frames per chunk. Delta filter followed by Zstandard level 3.",
    extension: ".b2frame",
    entry: "blosc"
  },
  {
    id: "zstd_prefix",
    label: "Previous-frame Zstandard prefix",
    description: "Zstandard level 3 with the preceding frame as a raw prefix. Outputs a ZPR1 archive.",
    extension: ".zpr",
    entry: "prefix"
  }
];

export const nativeCodecDefinitions = factory && wasmAsset
  ? methods.map(({ entry, ...method }) => ({ ...method, requiresFrames: true }))
  : [];

function allocate(module, size) {
  if (!Number.isSafeInteger(size) || size <= 0 || size > MAX_NATIVE_BYTES) {
    throw new Error("Byte length exceeds the native browser codec limits.");
  }
  const pointer = module._malloc(size) >>> 0;
  if (pointer === 0) throw new Error("The browser could not allocate native codec memory.");
  return pointer;
}

function encode(module, operation, input, frameCount) {
  const source = allocate(module, input.length);
  let slot = 0;
  let output = 0;
  try {
    slot = allocate(module, 4);
    module.HEAPU8.set(input, source);
    module.HEAPU32[slot >>> 2] = 0;
    const written = operation(source, input.length, frameCount, slot);
    output = module.HEAPU32[slot >>> 2];
    if (written <= 0 || output === 0 || written > module.HEAPU8.length - output) {
      throw new Error("The native codec could not encode the supplied frames.");
    }
    return module.HEAPU8.slice(output, output + written);
  } finally {
    module._free(output);
    module._free(slot);
    module._free(source);
  }
}

function decode(module, operation, packed, outputBytes) {
  const source = allocate(module, packed.length);
  let output = 0;
  try {
    output = allocate(module, outputBytes);
    module.HEAPU8.set(packed, source);
    const written = operation(source, packed.length, output, outputBytes);
    if (written !== outputBytes) throw new Error("The native codec could not decode the packed frame.");
    return module.HEAPU8.slice(output, output + written);
  } finally {
    module._free(output);
    module._free(source);
  }
}

export async function createNativeCodecs() {
  if (!factory || !wasmAsset) throw new Error("Native browser codec assets are unavailable.");
  const [createModule, wasmURL] = await Promise.all([factory(), wasmAsset()]);
  const absoluteWasm = new URL(wasmURL, import.meta.url).href;
  const native = await createModule({
    locateFile: (name, prefix) => name.endsWith(".wasm") ? absoluteWasm : prefix + name
  });
  return methods.map(({ entry }, index) => {
    const encoder = native[`_framez_${entry}_encode`];
    const decoder = native[`_framez_${entry}_decode`];
    if (typeof encoder !== "function" || typeof decoder !== "function") {
      throw new Error("The browser's native codec module is missing an expected export.");
    }
    return {
      ...nativeCodecDefinitions[index],
      encode: (input, { frameCount }) => encode(native, encoder, input, frameCount),
      decode: (packed, { outputBytes }) => decode(native, decoder, packed, outputBytes)
    };
  });
}
