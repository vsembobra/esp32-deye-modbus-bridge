import { defineConfig } from 'vite';
import preact from '@preact/preset-vite';

export default defineConfig({
  plugins: [preact()],
  base: './',
  build: {
    outDir: '../firmware/data/www',
    emptyOutDir: true,
    chunkSizeWarningLimit: 700,
  },
  server: {
    // point this at the gateway when developing the UI
    proxy: {
      '/api': 'http://192.168.4.1',
      '/ws': { target: 'ws://192.168.4.1', ws: true },
    },
  },
});
