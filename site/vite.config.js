import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig } from 'vite';

const source = process.env.FSTANDARD_SITE_SOURCE ?? fileURLToPath(new URL('.', import.meta.url));
const report = JSON.parse(readFileSync(resolve(source, '..', 'benchmarks', 'fstandard_video_results.json'), 'utf8'));

export default defineConfig({
  base: './',
  define: { __FSTANDARD_VIDEO_RESULTS__: JSON.stringify(report) },
  worker: { format: 'es' },
  optimizeDeps: { exclude: ['@bokuweb/zstd-wasm', '@ffmpeg/ffmpeg'] },
});
