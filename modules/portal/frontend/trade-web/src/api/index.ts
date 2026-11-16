import { createMockBackend } from './mockBackend';
import { createRealApi } from './real';

const mode = (import.meta.env.VITE_API_MODE as string | undefined) ?? 'mock';

export const apiMode: 'mock' | 'real' = mode === 'real' ? 'real' : 'mock';

export const backend = createMockBackend();

export const api = apiMode === 'real' ? createRealApi() : backend.api;

export const eventSource = backend.events;
