import { useSyncExternalStore } from 'react';
import type { KlineInterval } from '../shared/types';
import { klineStore } from './klineStore';

const EMPTY_KLINE = klineStore.get('__empty__', '5m');

export function useKline(symbol: string | null | undefined, interval: KlineInterval) {
  return useSyncExternalStore(
    klineStore.subscribe,
    () => symbol ? klineStore.get(symbol, interval) : EMPTY_KLINE,
    () => EMPTY_KLINE,
  );
}
