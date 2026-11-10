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
      // 重连先关掉旧连接，避免两个 socket 同时存活。
      socket?.close();
      const next = new WebSocket(target);
      socket = next;
      next.onopen = () => {
        if (socket === next) {
          openCb();
        }
      };
      next.onmessage = (event) => {
        // 旧 socket 的迟到消息不能写进新连接的状态。
        if (socket !== next) {
          return;
        }
        try {
          messageCb(JSON.parse(String(event.data)));
        } catch {
          // 非法帧直接丢弃：协议层只接受 JSON。
        }
      };
      next.onclose = () => {
        // 已被替换的连接关闭时只忽略事件，不能清空新 socket 句柄。
        if (socket !== next) {
          return;
        }
        socket = null;
        closeCb();
      };
    },
    send(message: unknown) {
      socket?.send(JSON.stringify(message));
    },
    close() {
      const current = socket;
      socket = null;
      current?.close();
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
