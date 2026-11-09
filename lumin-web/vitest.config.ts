import { defineConfig } from 'vitest/config';
import react from '@vitejs/plugin-react';
import { fileURLToPath, URL } from 'node:url';

export default defineConfig({
  plugins: [react()],
  resolve: {
    alias: {
      '@': fileURLToPath(new URL('./src', import.meta.url)),
    },
  },
  test: {
    environment: 'jsdom',
    globals: true,
    setupFiles: ['./src/test/setup.ts'],
    css: false,
    restoreMocks: true,
    // antd + AG Grid + userEvent 的交互用例在 jsdom 下较慢，默认 5s 不够；
    // 全量并行时 CPU 争抢会再翻倍，30s + 4 worker 才能稳定跑完。
    testTimeout: 30_000,
    maxWorkers: 4,
    minWorkers: 1,
  },
});
