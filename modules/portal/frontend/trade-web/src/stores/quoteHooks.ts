import { useSyncExternalStore } from 'react';
import type { Quote, QuoteTick } from '../shared/types';
import { quoteStore } from './quoteStore';

export function useQuote(code: string | null | undefined): Quote | undefined {
  return useSyncExternalStore(
    quoteStore.subscribe,
    () => (code ? quoteStore.get(code) : undefined),
    () => undefined,
  );
}

export function useTicks(code: string | null | undefined): QuoteTick[] {
  return useSyncExternalStore(
    quoteStore.subscribe,
    () => (code ? quoteStore.ticks(code) : []),
    () => [],
  );
}
