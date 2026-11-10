import type { EventSource } from '../api/client';
import type { WsTransport } from './types';

/**
 * 把 Mock 后端的事件源包装成 WebSocket transport：订阅某个 topic 后，
 * 该 topic 的每条事件都按 topic 独立 seq 打包成信封。
 */
export function createMockTransport(events: EventSource): WsTransport {
  let openCb: () => void = () => {};
  let messageCb: (message: unknown) => void = () => {};
  let closeCb: () => void = () => {};
  const unsubscribers = new Map<string, () => void>();
  const seqByTopic = new Map<string, number>();
  let connected = false;

  const connect = () => {
    connected = true;
    openCb();
  };

  const send = (message: unknown) => {
    const control = message as { op?: string; topic?: string };
    if (control.op === 'subscribe' && control.topic) {
      const topic = control.topic;
      if (unsubscribers.has(topic)) {
        return;
      }
      const unsubscribe = events.subscribe((eventTopic, payload, type) => {
        if (eventTopic !== topic) {
          return;
        }
        const seq = (seqByTopic.get(topic) ?? 0) + 1;
        seqByTopic.set(topic, seq);
        messageCb({ seq, topic, type: type ?? 'update', ts: Date.now(), data: payload });
      });
      unsubscribers.set(topic, unsubscribe);
      return;
    }
    if (control.op === 'unsubscribe' && control.topic) {
      unsubscribers.get(control.topic)?.();
      unsubscribers.delete(control.topic);
      return;
    }
    if (control.op === 'ping') {
      messageCb({ op: 'pong', ts: Date.now() });
      return;
    }
    // resync：Mock 后端不保存环形缓冲，差量补推由下一次事件自然追平。
  };

  const close = () => {
    if (!connected) {
      return;
    }
    connected = false;
    for (const unsubscribe of unsubscribers.values()) {
      unsubscribe();
    }
    unsubscribers.clear();
    closeCb();
  };

  return {
    connect,
    send,
    close,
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
