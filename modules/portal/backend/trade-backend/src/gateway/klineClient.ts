import WebSocket from 'ws';

export const KLINE_TOPIC = /^kline:([A-Za-z0-9]{1,15}):(1m|5m|30m|60m|1d)$/;
export interface KlineFrame { type: string; data: unknown }
export interface KlineSource {
  history(params: URLSearchParams): Promise<unknown>;
  watch(topic: string, receive: (frame: KlineFrame) => void): () => void;
  /** Optional dependency probe used by the BFF readiness endpoint. */
  ready?(): Promise<boolean>;
}

/** Private service transport. Push server reference-counts one watch per topic. */
export class KlineClient implements KlineSource {
  private readonly base: URL;
  constructor(url: string) {
    this.base = new URL(url);
    if (!['http:', 'https:'].includes(this.base.protocol)) throw new Error('invalid kline_service_url');
  }

  async history(params: URLSearchParams): Promise<unknown> {
    const url = new URL('/api/v1/market/bars', this.base);
    url.search = params.toString();
    const response = await fetch(url, { signal: AbortSignal.timeout(5000) });
    if (!response.ok) throw new Error(`K-line service returned ${response.status}`);
    return response.json();
  }

  async ready(): Promise<boolean> {
    try {
      const response = await fetch(new URL('/readyz', this.base), {
        signal: AbortSignal.timeout(1500),
      });
      return response.ok;
    } catch {
      return false;
    }
  }

  watch(topic: string, receive: (frame: KlineFrame) => void): () => void {
    const match = topic.match(KLINE_TOPIC);
    if (!match) throw new Error('invalid K-line topic');
    const url = new URL(`/ws/kline/${match[1]}/${match[2]}`, this.base);
    url.protocol = url.protocol === 'https:' ? 'wss:' : 'ws:';
    let stopped = false;
    let socket: WebSocket | undefined;
    let timer: ReturnType<typeof setTimeout> | undefined;
    const connect = () => {
      socket = new WebSocket(url, { handshakeTimeout: 5000, maxPayload: 8 * 1024 * 1024 });
      socket.on('message', (raw) => {
        try {
          const frame = JSON.parse(raw.toString()) as KlineFrame;
          if (['bar.snapshot', 'bar.update', 'bar.close', 'bar.gap'].includes(frame.type)) receive(frame);
        } catch {
          receive({ type: 'bar.gap', data: { reason: 'invalid_upstream_frame', resync: true } });
          socket?.close();
        }
      });
      socket.on('error', () => { socket?.terminate(); });
      socket.on('close', () => {
        if (stopped) return;
        receive({ type: 'bar.gap', data: { reason: 'upstream_disconnected', resync: true } });
        timer = setTimeout(connect, 1000);
        timer.unref();
      });
    };
    connect();
    return () => {
      stopped = true;
      clearTimeout(timer);
      socket?.terminate();
    };
  }
}
