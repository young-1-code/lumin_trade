import { defineConfig } from 'vite';
import react from '@vitejs/plugin-react';
import fs from 'node:fs';
import { fileURLToPath, URL } from 'node:url';

function configValue(key: string, fallback: string): string {
  const path = process.env.LUMIN_CONFIG_FILE ?? fileURLToPath(new URL('../../../../config/admin_web.toml', import.meta.url));
  try {
    const source = fs.readFileSync(path, 'utf8');
    const match = source.match(new RegExp(`^\\s*${key}\\s*=\\s*(?:"([^"]*)"|'([^']*)'|([^#\\s]+))`, 'm'));
    return match?.[1] ?? match?.[2] ?? match?.[3] ?? fallback;
  } catch {
    return fallback;
  }
}

const host = configValue('host', '0.0.0.0');
const port = Number(configValue('port', '9991'));
const adminBackendUrl = configValue('admin_backend_url', 'http://127.0.0.1:19991');

export default defineConfig(({ command }) => {
  // Development uses Vite on 9991 and proxies /admin to the backend. The
  // production build is served by admin-backend itself, so the browser must
  // use same-origin /admin requests.
  const production = command === 'build';
  return {
    plugins: [react()],
    resolve: {
      alias: {
        '@': fileURLToPath(new URL('./src', import.meta.url)),
      },
    },
    define: {
      'import.meta.env.VITE_ADMIN_API_URL': JSON.stringify(production ? '' : adminBackendUrl),
    },
    server: {
      host,
      port,
      proxy: {
        '/admin': {
          target: adminBackendUrl,
          changeOrigin: true,
        },
      },
    },
  };
});
