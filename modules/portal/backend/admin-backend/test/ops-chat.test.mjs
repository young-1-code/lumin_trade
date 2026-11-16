import test from 'node:test';
import assert from 'node:assert/strict';
import { askOpsAgent, relayOpsAgentStream } from '../src/server.mjs';

test('admin backend forwards debug chat to the agent with service authentication', async () => {
  const previous = globalThis.fetch;
  const calls = [];
  globalThis.fetch = async (url, init) => {
    calls.push({ url, init });
    return new Response(JSON.stringify({ code: 0, data: { state: 'answered', text: '只读诊断完成', actionTaken: false, modelName: 'test-model' } }), { status: 200, headers: { 'content-type': 'application/json' } });
  };
  try {
    const result = await askOpsAgent({ text: '检查网关状态', actorId: 'admin', requestId: 'req-test', idempotencyKey: 'idem-test' });
    assert.equal(result.state, 'answered');
    assert.equal(result.text, '只读诊断完成');
    assert.equal(result.actionTaken, false);
    assert.equal(calls.length, 1);
    assert.match(calls[0].url, /\/internal\/ops\/debug\/chat$/);
    assert.equal(calls[0].init.headers['x-ops-agent-token'], 'ops-agent-local-dev');
    assert.equal(calls[0].init.headers['idempotency-key'], 'idem-test');
  } finally {
    globalThis.fetch = previous;
  }
});

test('admin backend keeps a readable unavailable reply when agent is down', async () => {
  const previous = globalThis.fetch;
  globalThis.fetch = async () => { throw new Error('connection refused'); };
  try {
    const result = await askOpsAgent({ text: '查询状态', actorId: 'admin', requestId: 'req-down' });
    assert.equal(result.state, 'unavailable');
    assert.match(result.text, /Agent 当前不可用/);
    assert.equal(result.actionTaken, false);
  } finally {
    globalThis.fetch = previous;
  }
});

test('admin backend relays streaming deltas and completion events', async () => {
  const previous = globalThis.fetch;
  const events = [];
  globalThis.fetch = async () => new Response(new ReadableStream({
    start(controller) {
      controller.enqueue(new TextEncoder().encode('data: {"type":"delta","text":"只读 "}\n\n'));
      controller.enqueue(new TextEncoder().encode('data: {"type":"done","text":"只读 诊断"}\n\n'));
      controller.close();
    },
  }), { status: 200, headers: { 'content-type': 'text/event-stream' } });
  try {
    await relayOpsAgentStream({ text: '检查状态', actorId: 'admin', requestId: 'req-stream', onEvent: (event) => events.push(event) });
    assert.deepEqual(events, [{ type: 'delta', text: '只读 ' }, { type: 'done', text: '只读 诊断' }]);
  } finally {
    globalThis.fetch = previous;
  }
});
