import type { WsTransport } from './types';

/** 浏览器 WebSocket transport（BFF 就绪后启用，文档 §5 协议）。 */
export function createRealTransport(
  url: string,
  tokenProvider: () => string | null,
): WsTransport {
  let socket: WebSocket | null = null;
  let openCb: () => void = () => {};
  let messageCb: (message: unknown) => void = () => {};
  let closeCb: () => void = () => {};

  return {
    connect() {
      const token = tokenProvider();
      const target = token
        ? `${url}${url.includes('?') ? '&' : '?'}token=${encodeURIComponent(token)}`
        : url;
      socket = new WebSocket(target);
      socket.onopen = () => openCb();
      socket.onmessage = (event) => {
        try {
          messageCb(JSON.parse(String(event.data)));
        } catch {
          // 非法帧直接丢弃：协议层只接受 JSON。
        }
      };
      socket.onclose = () => {
        socket = null;
        closeCb();
      };
    },
    send(message: unknown) {
      socket?.send(JSON.stringify(message));
    },
    close() {
      socket?.close();
      socket = null;
    },
    onOpen(cb) {
      openCb = cb;
    },
    onMessage(cb) {
      messageCb = cb;
    },
    onClose(cb) {
      closeCb = cb;
    },
  };
}
