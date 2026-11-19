import test from 'node:test';
import assert from 'node:assert/strict';
import { createOutboxWorker } from '../src/outbox-worker.mjs';

test('outbox worker stays fail-closed without a downstream target', async () => {
  const state = { outbox: [{ id: 'e1', state: 'PENDING' }] };
  const worker = createOutboxWorker({ state });
  const result = await worker.runOnce();
  assert.equal(result.blocked, 1);
  assert.equal(state.outbox[0].state, 'PENDING');
});

test('outbox worker publishes only after downstream acknowledgement', async () => {
  const state = { outbox: [{ id: 'e2', state: 'PENDING', payload: { action: 'stop' } }] };
  const previousFetch = globalThis.fetch;
  globalThis.fetch = async (_url, request) => {
    assert.equal(request.method, 'POST');
    assert.match(String(request.headers.authorization), /secret/);
    return { ok: true, status: 200 };
  };
  try {
    const worker = createOutboxWorker({ state, targetUrl: 'http://dispatcher.test/control', token: 'secret' });
    const result = await worker.runOnce();
    assert.equal(result.dispatched, 1);
    assert.equal(state.outbox[0].state, 'PUBLISHED');
    assert.ok(state.outbox[0].publishedAt);
  } finally {
    globalThis.fetch = previousFetch;
  }
});

test('outbox worker retries failed delivery with backoff', async () => {
  const state = { outbox: [{ id: 'e3', state: 'PENDING' }] };
  const previousFetch = globalThis.fetch;
  globalThis.fetch = async () => ({ ok: false, status: 503 });
  try {
    const worker = createOutboxWorker({ state, targetUrl: 'http://dispatcher.test/control' });
    const result = await worker.runOnce();
    assert.equal(result.dispatched, 0);
    assert.equal(state.outbox[0].state, 'RETRY');
    assert.equal(state.outbox[0].attempts, 1);
    assert.ok(state.outbox[0].nextAttemptAt);
    assert.match(state.outbox[0].lastError, /503/);
  } finally {
    globalThis.fetch = previousFetch;
  }
});
