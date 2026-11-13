import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import { fileURLToPath, URL } from 'node:url';

export default defineConfig({
  plugins: [react()],
  resolve: {
    alias: {
      '@': fileURLToPath(new URL('./src', import.meta.url)),
    },
  },
  server: {
    port: 9991,
    proxy: {
      '/admin': {
        target: 'http://127.0.0.1:19991',
        changeOrigin: true,
      },
    },
  },
});
