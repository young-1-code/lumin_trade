import type { KlineBar, KlineInterval } from '../shared/types';

export interface KlineStore {
  replace(symbol: string, interval: KlineInterval, bars: KlineBar[]): void;
  apply(bar: KlineBar): void;
  get(symbol: string, interval: KlineInterval): KlineBar[];
  subscribe(listener: () => void): () => void;
  clear(symbol?: string, interval?: KlineInterval): void;
}

const LIMIT = 2_000;

export function createKlineStore(): KlineStore {
  const values = new Map<string, Map<string, KlineBar>>();
  const snapshots = new Map<string, KlineBar[]>();
  const listeners = new Set<() => void>();
  const EMPTY: KlineBar[] = [];
  const key = (symbol: string, interval: KlineInterval) => `${symbol}:${interval}`;
  const notify = () => { for (const listener of [...listeners]) listener(); };
  const refresh = (id: string, items: Map<string, KlineBar>) => {
    snapshots.set(id, [...items.values()].sort((left, right) =>
      BigInt(left.bucket_start_ns) < BigInt(right.bucket_start_ns) ? -1 :
        BigInt(left.bucket_start_ns) > BigInt(right.bucket_start_ns) ? 1 : 0));
  };
  const trim = (items: Map<string, KlineBar>) => {
    while (items.size > LIMIT) {
      let oldest: string | undefined;
      for (const bucket of items.keys()) {
        if (oldest === undefined || BigInt(bucket) < BigInt(oldest)) oldest = bucket;
      }
      if (oldest === undefined) break;
      items.delete(oldest);
    }
  };

  return {
    replace(symbol, interval, bars) {
      const id = key(symbol, interval);
      // REST and WS snapshots can overlap. Keep a newer in-memory version so
      // a slower REST response cannot roll back a live bar correction.
      const items = new Map(values.get(id));
      const ordered = [...bars].sort((left, right) =>
        BigInt(left.bucket_start_ns) < BigInt(right.bucket_start_ns) ? -1 :
          BigInt(left.bucket_start_ns) > BigInt(right.bucket_start_ns) ? 1 : 0);
      for (const bar of ordered) {
        const previous = items.get(bar.bucket_start_ns);
        if (!previous || previous.version <= bar.version) items.set(bar.bucket_start_ns, bar);
      }
      trim(items);
      values.set(id, items);
      refresh(id, items);
      notify();
    },
    apply(bar) {
      const id = key(bar.symbol, bar.interval);
      const items = values.get(id) ?? new Map<string, KlineBar>();
      const previous = items.get(bar.bucket_start_ns);
      if (previous && previous.version >= bar.version) return;
      items.set(bar.bucket_start_ns, bar);
      trim(items);
      values.set(id, items);
      refresh(id, items);
      notify();
    },
    get(symbol, interval) {
      return snapshots.get(key(symbol, interval)) ?? EMPTY;
    },
    subscribe(listener) { listeners.add(listener); return () => listeners.delete(listener); },
    clear(symbol, interval) {
      if (symbol && interval) {
        const id = key(symbol, interval);
        values.delete(id);
        snapshots.delete(id);
      } else if (symbol) {
        for (const item of values.keys()) if (item.startsWith(`${symbol}:`)) {
          values.delete(item);
          snapshots.delete(item);
        }
      } else {
        values.clear();
        snapshots.clear();
      }
      notify();
    },
  };
}

export const klineStore = createKlineStore();
