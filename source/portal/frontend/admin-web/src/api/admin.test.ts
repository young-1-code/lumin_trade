// @vitest-environment jsdom
import { beforeEach, describe, expect, it, vi } from 'vitest';

const storage = new Map<string, string>();
Object.defineProperty(window, 'localStorage', {
  configurable: true,
  value: { getItem: (key: string) => storage.get(key) ?? null, setItem: (key: string, value: string) => storage.set(key, value), removeItem: (key: string) => storage.delete(key) },
});
const { adminApi } = await import('./admin');

describe('ops monitor admin API adapter', () => {
  beforeEach(() => {
    vi.restoreAllMocks();
    vi.stubGlobal('fetch', vi.fn(async (input: RequestInfo | URL) => {
      const path = String(input);
      const data = path.endsWith('/admin/monitor/agent')
        ? { state: 'READY', lastSeenAt: '2026-11-14T01:02:03.000Z', stale: false }
        : { items: [{ incident_id: 'inc-1', status: 'OPEN', severity: 'P2', stale: true, events: ['evt-1'] }], total: 1, stale: true };
      return new Response(JSON.stringify({ code: 0, message: 'ok', data, requestId: 'test' }), { status: 200, headers: { 'content-type': 'application/json' } });
    }));
  });

  it('normalizes incident projection and exposes agent health', async () => {
    const incidents = await adminApi.incidents();
    expect(Array.isArray(incidents)).toBe(false);
    if (Array.isArray(incidents)) return;
    expect(incidents.items[0]).toMatchObject({ id: 'inc-1', incidentId: 'inc-1', state: 'OPEN', evidenceCount: 1, stale: true });
    expect(incidents.stale).toBe(true);

    const agent = await adminApi.agent();
    expect(agent).toMatchObject({ state: 'READY', stale: false });
  });
});
