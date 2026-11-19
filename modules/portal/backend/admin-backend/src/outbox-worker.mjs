/**
 * Durable control-plane outbox publisher.
 *
 * The worker only marks an event PUBLISHED after the configured downstream
 * acknowledges it with a 2xx response. With no target configured it leaves
 * events PENDING, making the missing dispatch path visible instead of
 * claiming that a trading process received the command.
 */
export function createOutboxWorker({ state, targetUrl = '', token = '', intervalMs = 1000, onStateChange = async () => {} } = {}) {
  if (!state) throw new TypeError('outbox worker requires state');
  let timer = null;
  let running = false;

  const candidates = () => state.outbox.filter((event) =>
    (event.state === 'PENDING' || event.state === 'RETRY') &&
    (!event.nextAttemptAt || Date.parse(event.nextAttemptAt) <= Date.now()),
  ).slice(0, 50);

  const runOnce = async () => {
    if (running) return { dispatched: 0, blocked: 0, busy: true };
    running = true;
    const pending = candidates();
    if (!targetUrl) {
      running = false;
      return { dispatched: 0, blocked: pending.length, busy: false };
    }
    let dispatched = 0;
    try {
      for (const event of pending) {
        event.state = 'DISPATCHING';
        event.attempts = Number(event.attempts || 0) + 1;
        try {
        const response = await fetch(targetUrl, {
          method: 'POST',
          headers: { 'content-type': 'application/json', ...(token ? { authorization: `Bearer ${token}` } : {}) },
          body: JSON.stringify(event),
          signal: AbortSignal.timeout(2000),
        });
        if (!response.ok) throw new Error(`downstream HTTP ${response.status}`);
        event.state = 'PUBLISHED';
        event.publishedAt = new Date().toISOString();
        event.lastError = null;
        dispatched += 1;
        } catch (error) {
          event.state = 'RETRY';
          event.lastError = String(error?.message || error);
          event.nextAttemptAt = new Date(Date.now() + Math.min(30_000, 250 * 2 ** Math.min(event.attempts, 8))).toISOString();
        }
      }
    } finally {
      running = false;
    }
    if (dispatched || pending.length) await onStateChange();
    return { dispatched, blocked: 0, busy: false };
  };

  const start = () => {
    if (timer) return;
    timer = setInterval(() => { void runOnce(); }, Math.max(250, Number(intervalMs) || 1000));
    timer.unref?.();
  };
  const stop = () => { if (timer) clearInterval(timer); timer = null; };
  return { runOnce, start, stop, isRunning: () => Boolean(timer) };
}
