import type { Quote, QuoteTick } from '../shared/types';
import { useUiStore } from './ui';

export interface QuoteStore {
  apply(code: string, quote: Quote): void;
  get(code: string): Quote | undefined;
  pushTick(code: string, tick: QuoteTick): void;
  ticks(code: string): QuoteTick[];
  subscribe(listener: () => void): () => void;
  flushNow(): void;
  getFlushMs(): number;
  setFlushMs(ms: number): void;
  stop(): void;
}

export interface QuoteStoreOptions {
  flushMs?: number;
}

const TICK_LIMIT = 50;
const EMPTY_TICKS: QuoteTick[] = [];

/**
 * 行情热路径：立即写入最新值，但通知按 flushMs 合帧（默认 100ms = 10Hz）。
 * 组件通过 useSyncExternalStore 订阅，刷新频率与推送频率解耦。
 */
export function createQuoteStore(options: QuoteStoreOptions = {}): QuoteStore {
  let flushMs = options.flushMs ?? 100;
  const quotes = new Map<string, Quote>();
  const tickLists = new Map<string, QuoteTick[]>();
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

  const restartTimer = () => {
    if (timer !== null) {
      clearInterval(timer);
      timer = setInterval(flush, flushMs);
    }
  };

  return {
    apply(code, quote) {
      quotes.set(code, quote);
      // 没有订阅者时不需要合帧定时器；下一次订阅后的行情再重新启动。
      if (stopped || listeners.size === 0) {
        return;
      }
      if (timer === null) {
        timer = setInterval(flush, flushMs);
      }
    },
    get(code) {
      return quotes.get(code);
    },
    pushTick(code, tick) {
      const current = tickLists.get(code) ?? EMPTY_TICKS;
      tickLists.set(code, [tick, ...current].slice(0, TICK_LIMIT));
      if (stopped || listeners.size === 0) {
        return;
      }
      if (timer === null) {
        timer = setInterval(flush, flushMs);
      }
    },
    ticks(code) {
      return tickLists.get(code) ?? EMPTY_TICKS;
    },
    subscribe(listener) {
      listeners.add(listener);
      return () => {
        listeners.delete(listener);
        if (listeners.size === 0 && timer !== null) {
          clearInterval(timer);
          timer = null;
        }
      };
    },
    flushNow: flush,
    getFlushMs() {
      return flushMs;
    },
    setFlushMs(ms) {
      if (ms === flushMs || ms <= 0) {
        return;
      }
      flushMs = ms;
      restartTimer();
    },
    stop() {
      stopped = true;
      if (timer !== null) {
        clearInterval(timer);
        timer = null;
      }
    },
  };
}

// 启动时沿用设置页持久化的刷新频率，而不是永远回到默认 100ms。
export const quoteStore = createQuoteStore({
  flushMs: useUiStore.getState().prefs.quoteFlushMs,
});
