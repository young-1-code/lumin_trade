import { afterEach, describe, expect, test, vi } from 'vitest';
import { ApiError } from './client';
import { createRealApi } from './real';
import { useSessionStore } from '../stores/session';

afterEach(() => {
  vi.unstubAllGlobals();
  useSessionStore.setState({ token: null });
});

describe('real API response handling', () => {
  test('treats 204 as success without parsing a body', async () => {
    const json = vi.fn();
    vi.stubGlobal(
      'fetch',
      vi.fn().mockResolvedValue({ status: 204, ok: true, json }),
    );

    await expect(createRealApi().cancelOrder('ORD-1')).resolves.toBeUndefined();
    expect(json).not.toHaveBeenCalled();
  });

  test('turns a non-JSON error response into a readable ApiError', async () => {
    const json = vi.fn().mockRejectedValue(new SyntaxError('Unexpected token <'));
    vi.stubGlobal(
      'fetch',
      vi.fn().mockResolvedValue({ status: 502, ok: false, json }),
    );

    await expect(createRealApi().boot()).rejects.toMatchObject({
      name: 'ApiError',
      code: 50_000,
      message: 'HTTP 502',
    });
    await expect(createRealApi().boot()).rejects.toBeInstanceOf(ApiError);
  });

  test('adds the session token to authenticated requests', async () => {
    useSessionStore.setState({ token: 'session-token' });
    vi.stubGlobal(
      'fetch',
      vi.fn().mockResolvedValue({
        status: 200,
        ok: true,
        json: async () => ({ code: 0, message: 'ok', data: { accounts: [], codes: [], watchlist: [], orders: [], serverTime: 0 } }),
      }),
    );

    await createRealApi().boot();
    expect(fetch).toHaveBeenCalledWith(
      expect.stringContaining('/boot'),
      expect.objectContaining({
        headers: expect.objectContaining({ Authorization: 'Bearer session-token' }),
      }),
    );
  });
});
