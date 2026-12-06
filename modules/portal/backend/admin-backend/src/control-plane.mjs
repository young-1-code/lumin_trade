const DEFAULT_INTERVAL_MS = 5_000;
const WORKER_ROLES = new Set(['worker', 'all']);

const isoNow = () => new Date().toISOString();

export function roleHasWorker(role) {
  return WORKER_ROLES.has(role);
}

export function createControlPlaneWorker({ state, intervalMs = DEFAULT_INTERVAL_MS, now = isoNow } = {}) {
  if (!state) throw new TypeError('control-plane worker requires state');
  let timer = null;

  const ensureState = () => {
    state.controlPlane ??= {};
    state.controlPlane.worker ??= {
      state: 'STOPPED',
      runCount: 0,
      lastRunAt: null,
      lastError: null,
      observed: null,
    };
    return state.controlPlane.worker;
  };

  const runOnce = () => {
    const worker = ensureState();
    const observedAt = now();
    const accounts = Array.isArray(state.accounts) ? state.accounts : [];
    const alerts = Array.isArray(state.alerts) ? state.alerts : [];
    const dispatches = Array.isArray(state.dispatches) ? state.dispatches : [];
    const riskVersions = Array.isArray(state.riskVersions) ? state.riskVersions : [];
    const observed = {
      observedAt,
      accountCount: accounts.length,
      abnormalAccountCount: accounts.filter((item) => item.status !== 'ok').length,
      openAlertCount: alerts.filter((item) => !['RESOLVED', 'CLOSED'].includes(String(item.state || '').toUpperCase())).length,
      dispatchCount: dispatches.length,
      activeRiskVersion: riskVersions.find((item) => item.state === '生效中')?.id || null,
    };

    worker.state = 'READY';
    worker.runCount = Number(worker.runCount || 0) + 1;
    worker.lastRunAt = observedAt;
    worker.lastError = null;
    worker.observed = observed;
    state.metrics ??= {};
    state.metrics.controlPlane = observed;
    return worker;
  };

  const runSafely = () => {
    try {
      return runOnce();
    } catch (err) {
      const worker = ensureState();
      worker.state = 'ERROR';
      worker.lastError = String(err?.message || err);
      return worker;
    }
  };

  const start = () => {
    if (timer) return ensureState();
    runSafely();
    timer = setInterval(runSafely, Math.max(250, Number(intervalMs) || DEFAULT_INTERVAL_MS));
    return ensureState();
  };

  const stop = () => {
    if (timer) clearInterval(timer);
    timer = null;
    const worker = ensureState();
    worker.state = 'STOPPED';
    return worker;
  };

  return {
    runOnce: runSafely,
    start,
    stop,
    isRunning: () => Boolean(timer),
    snapshot: () => ({ ...ensureState() }),
  };
}

export function controlPlaneReadiness({ role, state }) {
  if (!roleHasWorker(role)) return { ready: true, role, worker: state.controlPlane?.worker || null };
  const worker = state.controlPlane?.worker;
  const ready = worker?.state === 'READY' && Boolean(worker.lastRunAt);
  return { ready, role, worker: worker || null };
}

export function controlPlaneMetrics({ role, state }) {
  const roleLabel = String(role || 'unknown').replace(/[^a-zA-Z0-9_.-]/g, '_');
  const worker = state.controlPlane?.worker || {};
  const ready = worker.state === 'READY' ? 1 : 0;
  const running = worker.state === 'STOPPED' ? 0 : 1;
  const storage = state.storage || {};
  const storageMode = String(storage.mode || 'unknown').replace(/[^a-zA-Z0-9_.-]/g, '_');
  const storageState = String(storage.state || 'UNKNOWN').replace(/[^a-zA-Z0-9_.-]/g, '_');
  const storageReady = !state.storage || storageState === 'READY' || storageState === 'MEMORY' ? 1 : 0;
  const outbox = Array.isArray(state.outbox) ? state.outbox : [];
  const pendingOutbox = outbox.filter((item) => !['PUBLISHED', 'DELIVERED'].includes(String(item?.state || '').toUpperCase())).length;
  const failedOutbox = outbox.filter((item) => Boolean(item?.last_error || item?.lastError)).length;
  const agent = state.ops?.agent || {};
  const agentLastSeen = Date.parse(String(agent.lastSeenAt || agent.last_seen_at || ''));
  const agentStale = agent.stale === true || !Number.isFinite(agentLastSeen) || Date.now() - agentLastSeen > 60_000;
  const agentReady = agent.state === 'READY' && !agentStale ? 1 : 0;
  const adminReady = ready && storageReady;
  const lines = [
    '# HELP lumin_admin_ready Whether the admin-backend runtime is ready to serve its configured role.',
    '# TYPE lumin_admin_ready gauge',
    `lumin_admin_ready{role="${roleLabel}"} ${adminReady}`,
    '# HELP lumin_admin_storage_ready Whether the configured admin state store is ready.',
    '# TYPE lumin_admin_storage_ready gauge',
    `lumin_admin_storage_ready{mode="${storageMode}",state="${storageState}"} ${storageReady}`,
    '# HELP lumin_admin_control_plane_worker_ready Whether the admin-backend control-plane worker is ready.',
    '# TYPE lumin_admin_control_plane_worker_ready gauge',
    `lumin_admin_control_plane_worker_ready{role="${roleLabel}"} ${ready}`,
    '# HELP lumin_admin_control_plane_worker_running Whether the admin-backend control-plane worker is running.',
    '# TYPE lumin_admin_control_plane_worker_running gauge',
    `lumin_admin_control_plane_worker_running{role="${roleLabel}"} ${running}`,
    '# HELP lumin_admin_control_plane_worker_runs_total Number of completed control-plane aggregation runs.',
    '# TYPE lumin_admin_control_plane_worker_runs_total counter',
    `lumin_admin_control_plane_worker_runs_total{role="${roleLabel}"} ${Number(worker.runCount || 0)}`,
    '# HELP lumin_admin_outbox_pending Number of admin outbox records not yet delivered.',
    '# TYPE lumin_admin_outbox_pending gauge',
    `lumin_admin_outbox_pending ${pendingOutbox}`,
    '# HELP lumin_admin_outbox_failed Number of admin outbox records with a delivery error.',
    '# TYPE lumin_admin_outbox_failed gauge',
    `lumin_admin_outbox_failed ${failedOutbox}`,
    '# HELP lumin_admin_ops_agent_ready Whether the ops-monitor-agent heartbeat is fresh.',
    '# TYPE lumin_admin_ops_agent_ready gauge',
    `lumin_admin_ops_agent_ready ${agentReady}`,
    '# HELP lumin_admin_ops_agent_stale Whether the ops-monitor-agent heartbeat is stale or missing.',
    '# TYPE lumin_admin_ops_agent_stale gauge',
    `lumin_admin_ops_agent_stale ${agentStale ? 1 : 0}`,
  ];
  return `${lines.join('\n')}\n`;
}
