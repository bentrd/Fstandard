import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';

const source = process.env.FSTANDARD_SITE_SOURCE ?? fileURLToPath(new URL('.', import.meta.url));
const reports = Object.fromEntries(['delta_video', 'standard_video_speed', 'standard_compression'].map((name) => [
  name, JSON.parse(readFileSync(resolve(source, '..', 'benchmarks', `${name}_results.json`), 'utf8')),
]));

export default defineConfig({
  base: './',
  define: { __RECORDED_BENCHMARKS__: JSON.stringify(reports) },
  worker: { format: 'es' },
  optimizeDeps: { exclude: ['@bokuweb/zstd-wasm', '@ffmpeg/ffmpeg'] },
});
