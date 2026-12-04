import { defineConfig } from 'vite';

export default defineConfig({
  base: './',
  worker: { format: 'es' },
  optimizeDeps: { exclude: ['@bokuweb/zstd-wasm', '@ffmpeg/ffmpeg'] },
});
