import { afterEach, describe, expect, test, vi } from 'vitest';
import { createRealTransport } from './realTransport';

class FakeSocket {
  static instances: FakeSocket[] = [];

  onopen: (() => void) | null = null;
  onmessage: ((event: { data: string }) => void) | null = null;
  onclose: (() => void) | null = null;
  closed = false;

  constructor(readonly url: string) {
    FakeSocket.instances.push(this);
  }

  send() {}

  close() {
    this.closed = true;
  }

  fireClose() {
    this.onclose?.();
  }
}

function makeTransport() {
  return createRealTransport('ws://test/ws', () => 'token');
}

afterEach(() => {
  vi.unstubAllGlobals();
  FakeSocket.instances = [];
});

describe('real WebSocket transport', () => {
  test('ignores a late close event from a replaced socket', () => {
    vi.stubGlobal('WebSocket', FakeSocket);
    const transport = makeTransport();
    const closed = vi.fn();
    transport.onClose(closed);

    transport.connect();
    const first = FakeSocket.instances[0];
    transport.close();
    transport.connect();
    const second = FakeSocket.instances[1];

    // 旧连接关闭事件在重连之后才到达。
    first.fireClose();

    expect(closed).not.toHaveBeenCalled();
    expect(second.closed).toBe(false);
    transport.close();
    expect(second.closed).toBe(true);
  });

  test('reports a close event from the current socket', () => {
    vi.stubGlobal('WebSocket', FakeSocket);
    const transport = makeTransport();
    const closed = vi.fn();
    transport.onClose(closed);

    transport.connect();
    FakeSocket.instances[0].fireClose();

    expect(closed).toHaveBeenCalledTimes(1);
  });
});
