import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import fs from 'node:fs';
import { fileURLToPath, URL } from 'node:url';

function configValue(key: string, fallback: string): string {
  const path = process.env.LUMIN_CONFIG_FILE ?? fileURLToPath(new URL('../../../../config/trade_web.toml', import.meta.url));
  try {
    const source = fs.readFileSync(path, 'utf8');
    const match = source.match(new RegExp(`^\\s*${key}\\s*=\\s*(?:"([^"]*)"|'([^']*)'|([^#\\s]+))`, 'm'));
    return match?.[1] ?? match?.[2] ?? match?.[3] ?? fallback;
  } catch {
    return fallback;
  }
}

const apiMode = configValue('api_mode', 'real');
const apiBase = configValue('api_base', 'http://127.0.0.1:19990');
const wsUrl = configValue('ws_url', 'ws://127.0.0.1:19990/ws');
const port = Number(configValue('port', '9990'));
const host = configValue('host', '0.0.0.0');

export default defineConfig({
  plugins: [react()],
  resolve: {
    alias: {
      '@': fileURLToPath(new URL('./src', import.meta.url)),
    },
  },
  define: {
    'import.meta.env.VITE_API_MODE': JSON.stringify(apiMode),
    'import.meta.env.VITE_API_BASE': JSON.stringify(apiBase),
    'import.meta.env.VITE_WS_URL': JSON.stringify(wsUrl),
  },
  server: {
    host,
    port,
    allowedHosts: true,
  },
});
