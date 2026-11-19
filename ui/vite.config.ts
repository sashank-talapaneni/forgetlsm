/// <reference types="vitest" />
import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';

// The dev server proxies the bridge (bridge/forgetlsm_bridge, port 8765): HTTP and the
// WebSocket at /api/events.
const BRIDGE = process.env.FL_BRIDGE ?? 'http://127.0.0.1:8765';

export default defineConfig({
  plugins: [react()],
  server: {
    port: 5173,
    proxy: { '/api': { target: BRIDGE, ws: true, changeOrigin: true } },
  },
  preview: {
    port: 4173,
    proxy: { '/api': { target: BRIDGE, ws: true, changeOrigin: true } },
  },
  test: {
    environment: 'jsdom',
    setupFiles: ['./src/test/setup.ts'],
    include: ['src/**/*.test.{ts,tsx}'],
  },
});
