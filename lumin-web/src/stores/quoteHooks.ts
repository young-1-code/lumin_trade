import { useSyncExternalStore } from 'react';
import type { Quote } from '../shared/types';
import { quoteStore } from './quoteStore';

export function useQuote(code: string | null | undefined): Quote | undefined {
  return useSyncExternalStore(
    quoteStore.subscribe,
    () => (code ? quoteStore.get(code) : undefined),
    () => undefined,
  );
}
