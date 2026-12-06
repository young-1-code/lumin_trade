import test from 'node:test';
import assert from 'node:assert/strict';
import { controlPlaneMetrics, controlPlaneReadiness, createControlPlaneWorker, roleHasWorker } from '../src/control-plane.mjs';

function fixture() {
  return {
    accounts: [{ status: 'ok' }, { status: 'disabled' }],
    alerts: [{ state: 'OPEN' }, { state: 'RESOLVED' }],
    dispatches: [{ id: 'd1' }],
    riskVersions: [{ id: 'v1', state: '生效中' }],
    metrics: {},
    controlPlane: { worker: { state: 'STOPPED', runCount: 0, lastRunAt: null, lastError: null, observed: null } },
  };
}

test('control-plane worker aggregates config and monitor state', () => {
  const state = fixture();
  const worker = createControlPlaneWorker({ state, now: () => '2026-11-14T00:00:00.000Z' });
  const snapshot = worker.runOnce();

  assert.equal(snapshot.state, 'READY');
  assert.equal(snapshot.runCount, 1);
  assert.deepEqual(snapshot.observed, {
    observedAt: '2026-11-14T00:00:00.000Z',
    accountCount: 2,
    abnormalAccountCount: 1,
    openAlertCount: 1,
    dispatchCount: 1,
    activeRiskVersion: 'v1',
  });
  assert.deepEqual(state.metrics.controlPlane, snapshot.observed);
  assert.equal(controlPlaneReadiness({ role: 'all', state }).ready, true);
  assert.equal(controlPlaneReadiness({ role: 'api', state }).ready, true);
});

test('worker lifecycle is explicit and exposes Prometheus metrics', () => {
  const state = fixture();
  const worker = createControlPlaneWorker({ state, intervalMs: 250, now: () => '2026-11-14T00:00:00.000Z' });
  assert.equal(roleHasWorker('worker'), true);
  assert.equal(roleHasWorker('api'), false);
  worker.start();
  assert.equal(worker.isRunning(), true);
  assert.equal(controlPlaneReadiness({ role: 'worker', state }).ready, true);
  state.storage = { mode: 'mysql', state: 'READY' };
  state.outbox = [
    { state: 'PENDING', last_error: null },
    { state: 'PUBLISHED', last_error: null },
    { state: 'PENDING', last_error: 'temporary failure' },
  ];
  state.ops = { agent: { state: 'READY', lastSeenAt: new Date().toISOString(), stale: false } };
  const metrics = controlPlaneMetrics({ role: 'worker', state });
  assert.match(metrics, /lumin_admin_ready\{role="worker"\} 1/);
  assert.match(metrics, /lumin_admin_storage_ready\{mode="mysql",state="READY"\} 1/);
  assert.match(metrics, /lumin_admin_control_plane_worker_ready\{role="worker"\} 1/);
  assert.match(metrics, /lumin_admin_outbox_pending 2/);
  assert.match(metrics, /lumin_admin_outbox_failed 1/);
  assert.match(metrics, /lumin_admin_ops_agent_ready 1/);
  assert.match(metrics, /lumin_admin_ops_agent_stale 0/);
  worker.stop();
  assert.equal(worker.isRunning(), false);
  assert.equal(state.controlPlane.worker.state, 'STOPPED');
});
