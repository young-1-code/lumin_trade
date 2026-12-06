import type { ReactNode } from 'react';
import { beforeEach, describe, expect, test } from 'vitest';
import { act, renderHook, waitFor } from '@testing-library/react';
import { QueryClient, QueryClientProvider } from '@tanstack/react-query';
import { backend } from '../api';
import { queryKeys } from '../api/hooks';
import type { PositionsData } from '../shared/types';
import { useSessionStore } from '../stores/session';
import { quoteStore } from '../stores/quoteStore';
import { klineStore } from '../stores/klineStore';
import { useUiStore } from '../stores/ui';
import { useRealtimeBridge } from './useRealtimeBridge';

const seedPositions: PositionsData = {
  positions: [],
  funds: {
    acctId: 'A1001',
    available: '0',
    frozen: '0',
    marketValue: '0',
    totalAsset: '0',
  },
  marginDebt: null,
};

beforeEach(() => {
  backend.reset();
  sessionStorage.clear();
  localStorage.clear();
  useSessionStore.getState().logout();
  useSessionStore.getState().login({
    user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
    token: 'token-1',
    wsToken: 'ws-1',
    accounts: [{ acctId: 'A1001', name: '自营现货账户', type: 'cash' }],
  });
  klineStore.clear('600519', '5m');
  useUiStore.setState({
    connState: 'idle',
    lastTickTs: null,
    reconnectCount: 0,
    riskEvents: [],
  });
});

function mountBridge() {
  const queryClient = new QueryClient({
    defaultOptions: {
      queries: { retry: false, staleTime: Infinity, gcTime: Infinity },
    },
  });
  const wrapper = ({ children }: { children: ReactNode }) => (
    <QueryClientProvider client={queryClient}>{children}</QueryClientProvider>
  );
  const view = renderHook(() => useRealtimeBridge('A1001'), { wrapper });
  return { queryClient, ...view };
}

describe('useRealtimeBridge', () => {
  test('account events invalidate positions for the active account', async () => {
    const { queryClient, unmount } = mountBridge();
    const key = queryKeys.positions('A1001');
    queryClient.setQueryData(key, seedPositions);

    await waitFor(() => {
      expect(useUiStore.getState().connState).toBe('open');
    });

    await act(async () => {
      await backend.api.placeOrder({
        acctId: 'A1001',
        bizType: 'spot',
        code: '600519',
        side: 'buy',
        orderType: 'limit',
        price: '16880000',
        quantity: 100,
      });
    });

    await waitFor(() => {
      expect(queryClient.getQueryState(key)?.isInvalidated).toBe(true);
    });
    unmount();
  });

  test('routes quote.tick to the tick list without overwriting the quote', async () => {
    const { unmount } = mountBridge();

    await waitFor(() => {
      expect(useUiStore.getState().connState).toBe('open');
    });
    // 行情 topic 在 boot 返回自选列表后才订阅。
    await waitFor(() => {
      expect(quoteStore.get('600519')).toBeDefined();
    });

    const beforeQuote = quoteStore.get('600519');
    const before = quoteStore.ticks('600519').length;
    act(() => {
      backend.emit(
        'quote:600519',
        { ts: 1, price: '99999999', qty: 300, side: 'buy', synthetic: true },
        'quote.tick',
      );
    });

    expect(quoteStore.ticks('600519')).toHaveLength(before + 1);
    expect(quoteStore.get('600519')).toBe(beforeQuote);
    unmount();
  });

  test('loads the active symbol K-line snapshot into the stable store', async () => {
    const { unmount } = mountBridge();
    await waitFor(() => {
      expect(klineStore.get('600519', '5m').length).toBeGreaterThan(0);
    });
    expect(klineStore.get('600519', '5m').at(-1)?.interval).toBe('5m');
    unmount();
  });

  test('risk events enter the alert queue except silent D0', async () => {
    const { unmount } = mountBridge();

    await waitFor(() => {
      expect(useUiStore.getState().connState).toBe('open');
    });

    act(() => {
      backend.emit('risk:A1001', {
        rule: 'G01',
        action: 'D2',
        code: 31001,
        detail: { text: '级联终止' },
      });
    });

    const queue = useUiStore.getState().riskEvents;
    expect(queue[queue.length - 1]).toMatchObject({
      level: 'D2',
      rule: 'G01',
      message: '级联终止',
    });

    act(() => {
      backend.emit('risk:A1001', {
        rule: 'M01',
        action: 'D0',
        detail: { text: '纯告警' },
      });
    });
    expect(useUiStore.getState().riskEvents).toHaveLength(1);
    unmount();
  });
});
