import { useEffect } from 'react';
import { useQueryClient } from '@tanstack/react-query';
import { api, apiMode, backend, eventSource } from '../api';
import { queryKeys, useBoot } from '../api/hooks';
import { toRiskEvent, type RiskEventPayload } from '../features/risk/riskEvent';
import type { KlineBar, KlineInterval, Order, Quote, QuoteTick } from '../shared/types';
import { quoteStore } from '../stores/quoteStore';
import { useSessionStore } from '../stores/session';
import { useUiStore } from '../stores/ui';
import { klineStore } from '../stores/klineStore';
import { WsClient } from './client';
import { createMockTransport } from './mockTransport';
import { createRealTransport } from './realTransport';

/** 订阅行情/委托/风控告警，把 WS 事件写回 Query 缓存与行情 store。 */
export function useRealtimeBridge(acctId: string | null): void {
  const queryClient = useQueryClient();
  const setConnState = useUiStore((state) => state.setConnState);
  const bumpAlerts = useUiStore((state) => state.bumpAlerts);
  const setLastTick = useUiStore((state) => state.setLastTick);
  const bumpReconnect = useUiStore((state) => state.bumpReconnect);
  const pushRiskEvent = useUiStore((state) => state.pushRiskEvent);
  const activeCode = useUiStore((state) => state.activeCode);
  const { data: boot } = useBoot();
  const watchlist = boot?.watchlist ?? [];
  const watchlistKey = watchlist.join(',');

  // 数组身份每次渲染都会变，effect 只依赖 join 出来的 key。
  useEffect(() => {
    const codes = watchlistKey ? watchlistKey.split(',') : [];
    let hasOpened = false;
    const configuredWsUrl = import.meta.env.VITE_WS_URL as string | undefined;
    const wsUrl =
      configuredWsUrl ||
      `${window.location.protocol === 'https:' ? 'wss' : 'ws'}://${window.location.host}/ws`;
    const transport =
      apiMode === 'mock'
        ? createMockTransport(eventSource)
        : createRealTransport(wsUrl, () => useSessionStore.getState().wsToken);

    const client = new WsClient({
      transport,
      onState: (state) => {
        setConnState(state);
        // 首次连接之前也会经过 connecting，只有曾经连上过的重连才计数。
        if (state === 'open') {
          hasOpened = true;
        } else if (state === 'connecting' && hasOpened) {
          bumpReconnect();
        }
      },
      onEnvelope: (envelope) => {
        const topic = envelope.topic;
        if (topic.startsWith('kline:')) {
          const match = topic.match(/^kline:([A-Za-z0-9]{1,15}):(1m|5m|30m|60m|1d)$/);
          if (!match) return;
          const [_, code, interval] = match as [string, string, KlineInterval];
          if (envelope.type === 'bar.snapshot' && Array.isArray(envelope.data)) {
            klineStore.replace(code, interval, envelope.data as KlineBar[]);
          } else if (envelope.type === 'bar.update' || envelope.type === 'bar.close') {
            klineStore.apply(envelope.data as KlineBar);
          }
          return;
        }
        if (topic.startsWith('quote:')) {
          setLastTick(envelope.ts);
          const code = topic.slice('quote:'.length);
          if (envelope.type === 'quote.tick') {
            quoteStore.pushTick(code, envelope.data as QuoteTick);
            return;
          }
          quoteStore.apply(code, envelope.data as Quote);
          return;
        }
        if (topic.startsWith('orders:')) {
          const order = envelope.data as Order;
          queryClient.setQueryData<Order[]>(
            queryKeys.orders('today', acctId),
            (old) => {
              if (!old) {
                return [order];
              }
              // The optimistic row uses a temporary order id while the
              // backend assigns the final order id. Reconcile by client id
              // whenever the transport preserves it, otherwise match the
              // still-pending row by the immutable order fields so a report
              // arriving before the mutation response cannot duplicate it.
              const index = old.findIndex((item) =>
                item.orderId === order.orderId ||
                item.clientOrderId === order.clientOrderId ||
                (item.status === 'pending' &&
                  item.acctId === order.acctId &&
                  item.code === order.code &&
                  item.side === order.side &&
                  item.orderType === order.orderType &&
                  item.price === order.price &&
                  item.quantity === order.quantity),
              );
              if (index < 0) {
                return [order, ...old];
              }
              const next = [...old];
              next[index] = order;
              return next;
            },
          );
          return;
        }
        if (topic.startsWith('account:')) {
          // 成交/资金变动后持仓与资金快照失效，由下一次查询刷新（文档 §5.3）。
          void queryClient.invalidateQueries({ queryKey: queryKeys.positions(acctId) });
          return;
        }
        if (topic.startsWith('risk:')) {
          bumpAlerts();
          const event = toRiskEvent(envelope.data as RiskEventPayload, envelope.ts);
          // D0 只在消息中心静默留痕，不进入打扰交易员的提示队列。
          if (event.level !== 'D0') {
            pushRiskEvent(event);
          }
          void queryClient.invalidateQueries({ queryKey: ['alerts'] });
          return;
        }
        if (topic.startsWith('parent:')) {
          void queryClient.invalidateQueries({ queryKey: ['parents'] });
          void queryClient.invalidateQueries({ queryKey: ['parent'] });
          return;
        }
        if (topic.startsWith('t0:')) {
          void queryClient.invalidateQueries({ queryKey: ['t0'] });
        }
      },
    });

    client.connect();
    for (const code of codes) {
      client.subscribe(`quote:${code}`);
      api
        .quotes(code)
        .then((quote) => quoteStore.apply(code, quote))
        .catch(() => undefined);
    }
    if (acctId) {
      client.subscribe(`orders:${acctId}`);
      client.subscribe(`risk:${acctId}`);
      client.subscribe(`account:${acctId}`);
    }
    if (activeCode) {
      const klineInterval: KlineInterval = '5m';
      const topic = `kline:${activeCode}:${klineInterval}`;
      client.subscribe(topic);
      api.bars(activeCode, klineInterval)
        .then((bars) => klineStore.replace(activeCode, klineInterval, bars))
        .catch(() => undefined);
    }

    const ticker =
      apiMode === 'mock' ? setInterval(() => backend.tickQuotes(), 500) : null;

    return () => {
      if (ticker !== null) {
        clearInterval(ticker);
      }
      client.close();
    };
  }, [acctId, activeCode, watchlistKey, queryClient, setConnState, bumpAlerts, setLastTick, bumpReconnect, pushRiskEvent]);
}
