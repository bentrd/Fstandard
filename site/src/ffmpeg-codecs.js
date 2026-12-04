import { FFmpeg } from '@ffmpeg/ffmpeg';
import workerURL from '@ffmpeg/ffmpeg/worker?worker&url';
import coreURL from '@ffmpeg/core?url';
import wasmURL from '@ffmpeg/core/wasm?url';

const MAX_VIDEO_INPUT_BYTES = 256 * 1024 * 1024;
const MAX_VIDEO_SAMPLE_BYTES = 32 * 1024 * 1024;
const MAX_VIDEO_FRAMES = 60;
const LOCAL_VIDEO_INPUT = [
  '-protocol_whitelist', 'file',
  '-format_whitelist', 'mov,mp4,m4a,3gp,3g2,mj2,matroska,webm,avi,mpegts,ogg',
  '-max_alloc', String(MAX_VIDEO_INPUT_BYTES),
];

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

function readVideoSample(output, width, height, frameLimit) {
  const decoder = new TextDecoder();
  const headerEnd = output.subarray(0, 512).indexOf(10);
  const tags = decoder.decode(output.subarray(0, Math.max(0, headerEnd))).split(' ');
  if (headerEnd < 0 || tags[0] !== 'YUV4MPEG2' || !tags.includes(`W${width}`) ||
    !tags.includes(`H${height}`) || !tags.some((tag) => /^C420(?:jpeg|mpeg2|paldv)?$/.test(tag))) {
    throw new Error('The decoded video does not have a supported, uniform YUV420p frame size.');
  }

  const frameBytes = width * height * 3 / 2;
  const capacity = Math.min(frameLimit, Math.floor((output.length - headerEnd - 1) / (frameBytes + 6)));
  const pixels = new Uint8Array(capacity * frameBytes);
  let frameCount = 0;
  let position = headerEnd + 1;
  while (position < output.length) {
    const markerEnd = output.subarray(position, position + 256).indexOf(10);
    const marker = decoder.decode(output.subarray(position, position + markerEnd));
    const start = position + markerEnd + 1;
    if (markerEnd < 0 || (marker !== 'FRAME' && !marker.startsWith('FRAME ')) ||
      start + frameBytes > output.length || frameCount >= capacity) {
      throw new Error('The decoded video does not contain complete, uniformly sized frames.');
    }
    pixels.set(output.subarray(start, start + frameBytes), frameCount * frameBytes);
    frameCount++;
    position = start + frameBytes;
  }
  if (!frameCount) throw new Error('No video frames could be decoded.');
  const source = pixels.length === frameCount * frameBytes ? pixels : pixels.slice(0, frameCount * frameBytes);
  return { source: source.buffer, width, height, frameCount };
}

export async function preparePackagedVideo(input) {
  if (!input.length) throw new Error('Choose a nonempty video file.');
  if (input.length > MAX_VIDEO_INPUT_BYTES) throw new Error('Choose a video file no larger than 256 MiB.');

  const ffmpeg = await loadEngine();
  const inputName = 'input.video';
  const probeName = 'stream.json';
  const outputName = 'sample.y4m';
  let lastMessage = '';
  const capture = ({ message }) => { if (message.trim() && message !== 'Aborted()') lastMessage = message.trim(); };
  ffmpeg.on('log', capture);
  try {
    await ffmpeg.writeFile(inputName, input);
    const probeStatus = await ffmpeg.ffprobe([
      '-v', 'error', ...LOCAL_VIDEO_INPUT, '-select_streams', 'V:0',
      '-show_entries', 'stream=index,codec_name,width,height', '-of', 'json', inputName, '-o', probeName,
    ], 12000);
    // This WASM core can return -1 even when ffprobe successfully writes its JSON.
    const probe = await ffmpeg.readFile(probeName, 'utf8').catch(() => undefined);
    const invalidVideo = 'Could not open this packaged video. Try a complete MP4, MOV, WebM, MKV, or AVI file.';
    if (probeStatus > 0 || typeof probe !== 'string') throw new Error(invalidVideo);
    const [stream] = JSON.parse(probe).streams ?? [];
    if (!stream && lastMessage) throw new Error(invalidVideo);
    if (!stream) throw new Error('This file does not contain a video track.');
    // The pinned WASM build only includes an AV1 decoder that needs hardware access.
    if (stream.codec_name === 'av1') {
      throw new Error('AV1 video is unavailable in this demo. Try an H.264 MP4 or a VP9 WebM.');
    }
    const { index, width, height } = stream;
    if (![index, width, height].every(Number.isSafeInteger) || index < 0 || width <= 0 || height <= 0) {
      throw new Error('Could not determine the video frame dimensions.');
    }
    if (width % 2 !== 0 || height % 2 !== 0) {
      throw new Error('Packaged-video sampling requires even frame dimensions.');
    }
    const frameLimit = Math.min(MAX_VIDEO_FRAMES, Math.floor(MAX_VIDEO_SAMPLE_BYTES / (width * height * 3 / 2)));
    if (!frameLimit) throw new Error('A single decoded frame exceeds the 32 MiB sample limit.');

    lastMessage = '';
    const decodeStatus = await ffmpeg.exec([
      '-hide_banner', '-loglevel', 'error', '-nostdin', '-xerror', ...LOCAL_VIDEO_INPUT,
      '-max_pixels', String(Math.floor(MAX_VIDEO_SAMPLE_BYTES * 2 / 3)), '-threads:v', '1',
      '-noautorotate', '-i', inputName, '-map', `0:${index}`, '-pix_fmt', 'yuv420p',
      '-frames:v', String(frameLimit), '-fps_mode', 'passthrough', '-f', 'yuv4mpegpipe', outputName,
    ], 30000);
    if (decodeStatus !== 0) {
      throw new Error(lastMessage ? `Could not decode the video. ${lastMessage}` : 'Could not decode the video within the sample limits.');
    }
    const output = await ffmpeg.readFile(outputName);
    if (!(output instanceof Uint8Array)) throw new Error('Expected binary video frames.');
    return readVideoSample(output, width, height, frameLimit);
  } finally {
    ffmpeg.off('log', capture);
    await Promise.allSettled([ffmpeg.deleteFile(inputName), ffmpeg.deleteFile(probeName), ffmpeg.deleteFile(outputName)]);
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
