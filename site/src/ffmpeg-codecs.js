import { FFmpeg } from '@ffmpeg/ffmpeg';
import workerURL from '@ffmpeg/ffmpeg/worker?worker&url';
import coreURL from '@ffmpeg/core?url';
import wasmURL from '@ffmpeg/core/wasm?url';

let engine;

function absolute(url) {
  return new URL(url, import.meta.url).href;
}

async function loadEngine() {
  if (!engine) {
    engine = new FFmpeg();
    try {
      await engine.load({ classWorkerURL: absolute(workerURL), coreURL: absolute(coreURL), wasmURL: absolute(wasmURL) });
    } catch (error) {
      engine.terminate();
      engine = undefined;
      throw error;
    }
  }
  return engine;
}

async function convert(ffmpeg, input, inputName, outputName, arguments_) {
  await ffmpeg.writeFile(inputName, input.slice());
  const messages = [];
  const capture = ({ message }) => { messages.push(message); };
  ffmpeg.on('log', capture);
  try {
    const status = await ffmpeg.exec(['-hide_banner', '-loglevel', 'error', '-nostdin', ...arguments_]);
    if (status !== 0) {
      throw new Error(messages.slice(-2).join(' ').trim() || `FFmpeg exited with status ${status}`);
    }
    const result = await ffmpeg.readFile(outputName);
    if (!(result instanceof Uint8Array)) throw new Error('Expected binary output from FFmpeg');
    return result;
  } finally {
    ffmpeg.off('log', capture);
    await Promise.allSettled([ffmpeg.deleteFile(inputName), ffmpeg.deleteFile(outputName)]);
  }
}

const methods = [
  { id: 'ffv1', label: 'FFV1', description: 'Lossless video · single-threaded FFV1 v3 in Matroska',
    flags: (width, height) => ['-c:v', 'ffv1', '-level', '3', '-coder', 'range_tab', '-context', '1',
      '-slices', Math.min(width, height) === 2 ? '1' : '4', '-slicecrc', '1', '-g', '12'] },
  { id: 'x264_lossless', label: 'Lossless x264', description: 'Lossless video · single-threaded QP 0, medium preset',
    flags: () => ['-c:v', 'libx264', '-qp', '0', '-preset', 'medium'] },
];

export const videoCodecDefinitions = methods.map(({ flags, ...method }) => ({
  ...method, requiresFrames: true, requiresGeometry: true, extension: '.mkv',
}));

export function releaseFfmpegCodecs() {
  engine?.terminate();
  engine = undefined;
}

export async function createFfmpegCodecs() {
  const ffmpeg = await loadEngine();
  return methods.map((method, index) => ({
    ...videoCodecDefinitions[index],
    encode(bytes, { width, height, frameCount }) {
      if (!Number.isSafeInteger(width) || !Number.isSafeInteger(height) || width <= 0 || height <= 0 ||
        width % 2 !== 0 || height % 2 !== 0 || bytes.length !== width * height * 3 / 2 * frameCount) {
        throw new Error('Enter even dimensions that match the declared raw YUV420p frames');
      }
      return convert(ffmpeg, bytes, 'source.yuv', 'packed.mkv', [
        '-f', 'rawvideo', '-pixel_format', 'yuv420p', '-video_size', `${width}x${height}`,
        '-framerate', '30', '-i', 'source.yuv', '-map', '0:v:0', '-pix_fmt', '+yuv420p',
        '-fps_mode', 'passthrough', '-threads:v', '1', '-flags:v', '+bitexact',
        ...method.flags(width, height), '-fflags', '+bitexact', '-f', 'matroska', 'packed.mkv',
      ]);
    },
    decode(bytes) {
      return convert(ffmpeg, bytes, 'packed.mkv', 'restored.yuv', [
        '-threads:v', '1', '-i', 'packed.mkv', '-map', '0:v:0', '-c:v', 'rawvideo',
        '-pix_fmt', '+yuv420p', '-fps_mode', 'passthrough', '-threads:v', '1',
        '-f', 'rawvideo', 'restored.yuv',
      ]);
    },
  }));
}
