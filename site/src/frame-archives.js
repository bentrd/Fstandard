const ZSTD_MAGIC = 0xfd2fb528;
const ZXR_MAGIC = 0x3152585a;
const HEADER_BYTES = 8;
const MAX_FILE_BYTES = 0x7fffffff;
const DICTIONARY_ID_BYTES = [0, 1, 2, 4];

export function equalFrameBytes(byteLength, frameCount) {
  if (!Number.isInteger(frameCount) || frameCount < 2 || frameCount > 0xffffffff) {
    throw new Error("Frame count must be an integer from 2 through 4,294,967,295.");
  }
  if (byteLength === 0 || byteLength % frameCount !== 0) {
    throw new Error("Input must divide into the requested number of nonempty equal frames.");
  }
  return byteLength / frameCount;
}

function frameEnd(view, offset) {
  if (offset + 5 > view.byteLength || view.getUint32(offset, true) !== ZSTD_MAGIC) {
    throw new Error("Invalid Zstandard frame in the ZXR1 archive.");
  }
  const descriptor = view.getUint8(offset + 4);
  if (descriptor & 0x08) throw new Error("Invalid Zstandard frame descriptor.");

  const singleSegment = (descriptor & 0x20) !== 0;
  const contentSizeFlag = descriptor >> 6;
  const contentSizeBytes = contentSizeFlag === 0 ? Number(singleSegment) : 1 << contentSizeFlag;
  let position = offset + 5 + Number(!singleSegment) + DICTIONARY_ID_BYTES[descriptor & 3] +
    contentSizeBytes;
  for (;;) {
    if (position + 3 > view.byteLength) throw new Error("Truncated Zstandard block header.");
    const header = view.getUint16(position, true) | (view.getUint8(position + 2) << 16);
    const blockType = (header >> 1) & 3;
    if (blockType === 3) throw new Error("Invalid Zstandard block type.");
    position += 3 + (blockType === 1 ? 1 : header >> 3);
    if (position > view.byteLength) throw new Error("Truncated Zstandard block.");
    if (header & 1) break;
  }

  if (descriptor & 4) position += 4;
  if (position > view.byteLength) throw new Error("Truncated Zstandard checksum.");
  return position;
}

export function createFrameXorCodec(zstd) {
  return {
    id: "xor_zstd",
    label: "Fstandard",
    description: "With a frame count, XOR each frame against its predecessor and pack each residual in its own Zstandard level 3 frame. Otherwise emit a stock Zstandard stream.",
    async encode(source, { frameCount } = {}) {
      if (frameCount == null) {
        return { bytes: await zstd.encode(source), mode: "Stock Zstandard fallback", extension: ".zst" };
      }
      const frameBytes = equalFrameBytes(source.length, frameCount);
      const residual = new Uint8Array(frameBytes);
      const chunks = [];
      let outputBytes = HEADER_BYTES;

      for (let offset = 0; offset < source.length; offset += frameBytes) {
        let frame = source.subarray(offset, offset + frameBytes);
        if (offset !== 0) {
          for (let index = 0; index < frameBytes; index += 1) {
            residual[index] = frame[index] ^ source[offset - frameBytes + index];
          }
          frame = residual;
        }
        const packed = await zstd.encode(frame);
        chunks.push(packed);
        outputBytes += packed.length;
        if (outputBytes > MAX_FILE_BYTES) throw new Error("ZXR1 archive exceeds browser buffer limits.");
      }

      const output = new Uint8Array(outputBytes);
      const header = new DataView(output.buffer);
      header.setUint32(0, ZXR_MAGIC, true);
      header.setUint32(4, frameCount, true);
      let offset = HEADER_BYTES;
      for (const chunk of chunks) {
        output.set(chunk, offset);
        offset += chunk.length;
      }
      return { bytes: output, mode: "ZXR1 frame XOR", extension: ".zxr" };
    },
    async decode(packed) {
      const view = new DataView(packed.buffer, packed.byteOffset, packed.byteLength);
      if (view.byteLength >= 4 && view.getUint32(0, true) === ZSTD_MAGIC) {
        return zstd.decode(packed);
      }
      if (view.byteLength < HEADER_BYTES || view.getUint32(0, true) !== ZXR_MAGIC) {
        throw new Error("Invalid ZXR1 archive header.");
      }
      const frameCount = view.getUint32(4, true);
      if (frameCount < 2 || frameCount > (packed.length - HEADER_BYTES) / 9) {
        throw new Error("Invalid number of ZXR1 frames.");
      }

      let position = HEADER_BYTES;
      const firstEnd = frameEnd(view, position);
      const first = await zstd.decode(packed.subarray(position, firstEnd));
      const frameBytes = first.length;
      if (frameBytes === 0 || frameBytes > Math.floor(MAX_FILE_BYTES / frameCount)) {
        throw new Error("Invalid ZXR1 decoded length.");
      }
      const output = new Uint8Array(frameBytes * frameCount);
      output.set(first);
      position = firstEnd;

      for (let frame = 1; frame < frameCount; frame += 1) {
        const end = frameEnd(view, position);
        const residual = await zstd.decode(packed.subarray(position, end));
        if (residual.length !== frameBytes) throw new Error("ZXR1 frames have unequal decoded lengths.");
        const offset = frame * frameBytes;
        for (let index = 0; index < frameBytes; index += 1) {
          output[offset + index] = residual[index] ^ output[offset - frameBytes + index];
        }
        position = end;
      }
      if (position !== packed.length) throw new Error("Trailing bytes after the ZXR1 frames.");
      return output;
    }
  };
}
