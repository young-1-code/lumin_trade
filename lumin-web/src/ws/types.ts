export type { Envelope } from '../shared/types';

export type ConnectionState = 'idle' | 'connecting' | 'open' | 'closed';

export interface WsTransport {
  connect(): void;
  send(message: unknown): void;
  close(): void;
  onOpen(cb: () => void): void;
  onMessage(cb: (message: unknown) => void): void;
  onClose(cb: () => void): void;
}
