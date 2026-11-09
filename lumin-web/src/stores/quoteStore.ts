import type { Quote } from '../shared/types';

export interface QuoteStore {
  apply(code: string, quote: Quote): void;
  get(code: string): Quote | undefined;
  subscribe(listener: () => void): () => void;
  flushNow(): void;
  stop(): void;
}

export interface QuoteStoreOptions {
  flushMs?: number;
}

/**
 * 行情热路径：立即写入最新值，但通知按 flushMs 合帧（默认 100ms = 10Hz）。
 * 组件通过 useSyncExternalStore 订阅，刷新频率与推送频率解耦。
 */
export function createQuoteStore(options: QuoteStoreOptions = {}): QuoteStore {
  const flushMs = options.flushMs ?? 100;
  const quotes = new Map<string, Quote>();
  const listeners = new Set<() => void>();
  let timer: ReturnType<typeof setInterval> | null = null;
  let stopped = false;

  const flush = () => {
    if (listeners.size === 0) {
      return;
    }
    for (const listener of [...listeners]) {
      listener();
    }
  };

  return {
    apply(code, quote) {
      quotes.set(code, quote);
      if (stopped) {
        return;
      }
      if (timer === null) {
        timer = setInterval(flush, flushMs);
      }
    },
    get(code) {
      return quotes.get(code);
    },
    subscribe(listener) {
      listeners.add(listener);
      return () => {
        listeners.delete(listener);
      };
    },
    flushNow: flush,
    stop() {
      stopped = true;
      if (timer !== null) {
        clearInterval(timer);
        timer = null;
      }
    },
  };
}

export const quoteStore = createQuoteStore();
