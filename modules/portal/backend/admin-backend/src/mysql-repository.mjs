import fs from 'node:fs/promises';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { loadDatabaseConfig, redactDatabaseConfig } from './database-config.mjs';

// 管理域迁移统一放在仓库根目录的 db_migrate，和其他服务的数据库迁移集中管理。
const migrationDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../../../db_migrate');
const migrationFiles = ['001_admin_domain.sql', '002_admin_user_root.sql', '003_admin_idempotency.sql', '004_admin_runtime_config.sql'];

const json = (value, fallback = {}) => JSON.stringify(value ?? fallback);
const parseJson = (value, fallback) => {
  if (value === null || value === undefined) return fallback;
  if (typeof value !== 'string') return value;
  try { return JSON.parse(value); } catch { return fallback; }
};

// mysql2 does not accept JavaScript's ISO-8601 `T...Z` string as a MySQL
// DATETIME parameter on every server configuration. Keep timestamps in the
// HTTP/domain state as ISO strings, but bind them as Date objects at the SQL
// boundary. Invalid values are left untouched so MySQL still reports the
// original field error instead of silently changing business data.
const dbDate = (value, fallback = null) => {
  if (value === null || value === undefined || value === '') return fallback;
  if (value instanceof Date) return value;
  const date = new Date(value);
  return Number.isNaN(date.getTime()) ? value : date;
};

function rowsToState(state, users, rows) {
  state.products = rows.products.map((row) => ({ id: row.id, name: row.name, type: row.type, status: row.status, nav: String(row.nav_value ?? '0'), strategyIds: [], createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  state.strategies = rows.strategies.map((row) => ({ id: row.id, name: row.name, status: row.status, productIds: [], createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  for (const row of rows.strategyProducts) {
    const strategy = state.strategies.find((item) => item.id === row.strategy_id);
    const product = state.products.find((item) => item.id === row.product_id);
    if (strategy) strategy.productIds = [...new Set([...(strategy.productIds || []), row.product_id])];
    if (product) product.strategyIds = [...new Set([...(product.strategyIds || []), row.strategy_id])];
  }
  state.tradingAccounts = rows.tradingAccounts.map((row) => ({ id: row.id, name: row.name, productId: row.product_id, strategyIds: parseJson(row.strategy_ids_json, []), permissions: parseJson(row.permissions_json, []), status: row.status, lifecycleStatus: row.lifecycle_status, fundAccountIds: [], createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  for (const row of rows.tradingAccountFunds) { const account = state.tradingAccounts.find((item) => item.id === row.trading_account_id); if (account) account.fundAccountIds = [...new Set([...(account.fundAccountIds || []), row.fund_account_id])]; }
  state.templates = rows.templates.map((row) => ({ id: row.id, name: row.name, brokerType: row.broker_type, protocolVersion: row.protocol_version, front: row.front_ref, secretRef: row.secret_ref, publicConfig: parseJson(row.public_config_json, {}), status: row.status, createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  state.connectionConfigs = rows.connectionConfigs.map((row) => ({ id: row.id, name: row.name, templateId: row.template_id, brokerType: row.broker_type || state.templates.find((template) => template.id === row.template_id)?.brokerType || null, secretRef: row.secret_ref, publicConfig: parseJson(row.public_config_json, {}), version: row.version, state: row.state, proposerId: row.proposer_id, reviewerId: row.reviewer_id, reviewedAt: row.reviewed_at?.toISOString?.() || row.reviewed_at, createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  state.accounts = rows.fundAccounts.map((row) => ({ id: row.id, name: row.name || row.id, productId: row.product_id, accountNoMasked: row.account_no_masked, broker: row.broker_type, brokerType: row.broker_type, templateId: row.template_id, connectionConfigId: row.connection_config_id, permissions: parseJson(row.permissions_json, []), status: row.status, lifecycleStatus: row.lifecycle_status, connectionState: row.connection_state, heartbeatMs: null, reconnects: 0, createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  const bindingRows = rows.bindings;
  state.accountBindings = bindingRows.map((row) => ({ id: row.id, accountType: row.account_type, accountId: row.account_id, productId: row.product_id, strategyId: row.strategy_id, status: row.status, createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  for (const row of bindingRows) {
    const account = row.account_type === 'fund' ? state.accounts.find((item) => item.id === row.account_id) : state.tradingAccounts.find((item) => item.id === row.account_id);
    if (account && row.account_type === 'trading') account.fundAccountIds = account.fundAccountIds || [];
    if (account && row.strategy_id) account.strategyIds = [...new Set([...(account.strategyIds || []), row.strategy_id])];
  }
  state.openingApplications = rows.openingRequests.map((row) => ({ id: row.id, accountType: row.account_type, applicantName: row.applicant_name, name: row.name, accountId: row.account_id, productId: row.product_id, brokerType: row.broker_type, templateId: row.template_id, connectionConfigId: row.connection_config_id, accountNoMasked: row.account_no_masked, permissions: parseJson(row.permissions_json, []), credentialsRef: row.credentials_ref, state: row.state, requestedBy: row.requested_by, reviewerId: row.reviewer_id, requestedAt: row.requested_at?.toISOString?.() || row.requested_at, reviewedAt: row.reviewed_at?.toISOString?.() || row.reviewed_at, reviewReason: row.review_reason, reason: row.reason, connectionState: row.connection_state, createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  state.approvalRecords = rows.approvals.map((row) => ({ id: row.id, targetType: row.target_type, targetId: row.target_id, action: row.action, state: row.state, actorId: row.actor_id, reviewerId: row.reviewer_id, reason: row.reason, createdAt: row.created_at?.toISOString?.() || row.created_at }));
  state.configVersions = rows.configVersions.map((row) => ({ id: row.id, configType: row.config_type, version: row.version, state: row.state, payload: parseJson(row.payload_json, {}), proposerId: row.proposer_id, reviewerId: row.reviewer_id, reviewedAt: row.reviewed_at?.toISOString?.() || row.reviewed_at, publishedAt: row.published_at?.toISOString?.() || row.published_at, createdAt: row.created_at?.toISOString?.() || row.created_at, updatedAt: row.updated_at?.toISOString?.() || row.updated_at }));
  state.dispatches = rows.dispatches.map((row) => ({ id: row.id, type: row.config_type, version: row.version, target: row.target, state: row.state, latencyMs: row.latency_ms, errorCode: row.error_code, time: row.time?.toISOString?.() || row.time }));
  state.audits = rows.audits.map((row) => ({ id: row.id, time: row.created_at?.toISOString?.() || row.created_at, actor: row.actor_id, role: row.actor_role, ip: row.source_ip, action: row.action, target: row.target_id, result: row.result, before: parseJson(row.before_json, null), after: parseJson(row.after_json, null) }));
  state.outbox = rows.outbox.map((row) => ({ id: row.id, type: row.event_type, aggregateType: row.aggregate_type, aggregateId: row.aggregate_id, actorId: row.actor_id, payload: parseJson(row.payload_json, {}), state: row.state, publishedAt: row.published_at?.toISOString?.() || row.published_at, createdAt: row.created_at?.toISOString?.() || row.created_at }));
  const runtimeConfig = new Map((rows.runtimeConfig || []).map((row) => [row.config_key, parseJson(row.payload_json, null)]));
  if (runtimeConfig.has('settings')) state.settings = runtimeConfig.get('settings');
  if (runtimeConfig.has('risk_versions')) state.riskVersions = runtimeConfig.get('risk_versions');
  if (runtimeConfig.has('blacklist')) state.blacklist = runtimeConfig.get('blacklist');
  if (runtimeConfig.has('codes')) state.codes = runtimeConfig.get('codes');
  if (runtimeConfig.has('margin_pool')) state.marginPool = runtimeConfig.get('margin_pool');
  if (runtimeConfig.has('approval_config')) state.approvals = runtimeConfig.get('approval_config');
  state.idempotency.clear();
  for (const row of rows.idempotency || []) {
    const key = row.idempotency_key;
    const value = parseJson(row.response_json, null);
    if (key && value !== null) state.idempotency.set(key, value);
  }
  users.clear();
  rows.users.forEach((row) => users.set(row.id, { id: row.id, role: row.role, passwordHash: row.password_hash, totp: row.totp || '000000', status: row.status, passwordChangeRequired: Boolean(row.password_change_required), createdAt: row.created_at?.toISOString?.() || row.created_at, lastLoginAt: row.last_login_at?.toISOString?.() || row.last_login_at }));
}

async function loadMysql() {
  try { return await import('mysql2/promise'); } catch (error) { throw new Error(`缺少 mysql2 依赖，请在 admin-backend 目录执行 npm install：${error.message}`); }
}

function adminUserFromRow(row) {
  if (!row) return null;
  return {
    id: row.id,
    role: row.role,
    passwordHash: row.password_hash,
    totp: row.totp || '000000',
    status: row.status,
    passwordChangeRequired: Boolean(row.password_change_required),
    createdAt: row.created_at?.toISOString?.() || row.created_at,
    lastLoginAt: row.last_login_at?.toISOString?.() || row.last_login_at,
  };
}

export async function createMysqlRepository({ config = loadDatabaseConfig(), autoMigrate = process.env.ADMIN_BACKEND_AUTO_MIGRATE !== '0' } = {}) {
  if (!config) return null;
  const mysql = await loadMysql();
  const pool = mysql.createPool({
    host: config.host,
    port: config.port,
    user: config.user,
    password: config.password,
    database: config.database,
    waitForConnections: true,
    connectionLimit: Number(process.env.ADMIN_MYSQL_POOL_SIZE || 8),
    queueLimit: 0,
    connectTimeout: Number(process.env.ADMIN_MYSQL_CONNECT_TIMEOUT_MS || 5000),
    enableKeepAlive: true,
    timezone: 'Z',
    charset: 'utf8mb4',
    multipleStatements: true,
  });
  const repository = {
    kind: 'mysql',
    config: redactDatabaseConfig(config),
    pool,
    async migrate() {
      for (const file of migrationFiles) {
        const sql = await fs.readFile(path.join(migrationDir, file), 'utf8');
        await pool.query(sql);
      }
    },
    async ping() { await pool.query('SELECT 1 AS ok'); },
    async getAdminUser(id) {
      const [rows] = await pool.execute('SELECT * FROM admin_user WHERE id = ? LIMIT 1', [id]);
      return adminUserFromRow(rows[0]);
    },
    async listAdminUsers() {
      const [rows] = await pool.execute('SELECT * FROM admin_user ORDER BY created_at ASC, id ASC');
      return rows.map(adminUserFromRow);
    },
    async createAdminUser(user) {
      await pool.execute('INSERT INTO admin_user (id, role, password_hash, totp, status, password_change_required, created_at, last_login_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)', [user.id, user.role, user.passwordHash, user.totp || '000000', user.status || 'active', user.passwordChangeRequired ? 1 : 0, dbDate(user.createdAt, new Date()), dbDate(user.lastLoginAt)]);
      return user;
    },
    async updateAdminUser(user) {
      await pool.execute('UPDATE admin_user SET role = ?, password_hash = ?, totp = ?, status = ?, password_change_required = ?, last_login_at = ? WHERE id = ?', [user.role, user.passwordHash, user.totp || '000000', user.status, user.passwordChangeRequired ? 1 : 0, dbDate(user.lastLoginAt), user.id]);
      return user;
    },
    async deleteAdminUser(id) {
      await pool.execute('DELETE FROM admin_user WHERE id = ?', [id]);
    },
    async hydrateState(state, users) {
      const query = async (table) => { const [result] = await pool.query(`SELECT * FROM ${table}`); return result; };
      const [products, strategies, strategyProducts, tradingAccounts, tradingAccountFunds, templates, connectionConfigs, fundAccounts, bindings, openingRequests, approvals, configVersions, dispatches, audits, outbox, idempotency, adminUsers, runtimeConfig] = await Promise.all([
        query('product'), query('strategy'), query('strategy_product'), query('trading_account'), query('trading_account_fund'), query('broker_template'), query('connection_config'), query('fund_account'), query('account_binding'), query('account_opening_request'), query('approval_record'), query('config_version'), query('dispatch_record'), query('audit_event'), query('outbox_event'), query('idempotency_record'), query('admin_user'), query('admin_runtime_config'),
      ]);
      rowsToState(state, users, { products, strategies, strategyProducts, tradingAccounts, tradingAccountFunds, templates, connectionConfigs, fundAccounts, bindings, openingRequests, approvals, configVersions, dispatches, audits, outbox, idempotency, users: adminUsers, runtimeConfig });
    },
    async persistState(state, users) {
      const connection = await pool.getConnection();
      try {
        await connection.beginTransaction();
        // The management state is a snapshot, while the SQL writes below are
        // mostly upserts. Remove rows that no longer exist in the snapshot
        // before writing it, otherwise a deleted account/product/binding is
        // loaded back on the next restart. Keep audit, approval, outbox and
        // config history append-only; those tables intentionally outlive the
        // current projection.
        const notIn = (column, values, nullable = false) => {
          if (!values.length) return { sql: nullable ? `${column} IS NOT NULL` : '1=1', params: [] };
          const clause = `${column} NOT IN (${values.map(() => '?').join(',')})`;
          return { sql: nullable ? `${column} IS NOT NULL AND ${clause}` : clause, params: values };
        };
        const deleteMissing = async (table, column, values) => {
          const condition = notIn(column, values);
          await connection.execute(`DELETE FROM ${table} WHERE ${condition.sql}`, condition.params);
        };
        const deleteOrphans = async (table, columns) => {
          const conditions = columns.map(([column, values, nullable]) => notIn(column, values, nullable));
          await connection.execute(
            `DELETE FROM ${table} WHERE ${conditions.map((condition) => condition.sql).join(' OR ')}`,
            conditions.flatMap((condition) => condition.params),
          );
        };
        const productIds = state.products.map((item) => item.id);
        const strategyIds = state.strategies.map((item) => item.id);
        const tradingAccountIds = state.tradingAccounts.map((item) => item.id);
        const fundAccountIds = state.accounts.map((item) => item.id);
        const accountIds = [...new Set([...tradingAccountIds, ...fundAccountIds])];
        const templateIds = state.templates.map((item) => item.id);
        const connectionConfigIds = state.connectionConfigs.map((item) => item.id);

        await deleteMissing('admin_user', 'id', [...users.keys()]);
        await deleteOrphans('strategy_product', [['strategy_id', strategyIds], ['product_id', productIds]]);
        await deleteOrphans('trading_account_fund', [['trading_account_id', tradingAccountIds], ['fund_account_id', fundAccountIds]]);
        await deleteOrphans('account_binding', [
          ['id', state.accountBindings.map((item) => item.id)],
          ['account_id', accountIds],
          ['product_id', productIds, true],
          ['strategy_id', strategyIds, true],
        ]);
        await deleteOrphans('account_opening_request', [
          ['id', state.openingApplications.map((item) => item.id)],
          ['account_id', accountIds, true],
          ['product_id', productIds, true],
          ['template_id', templateIds, true],
          ['connection_config_id', connectionConfigIds, true],
        ]);
        await deleteMissing('fund_account', 'id', fundAccountIds);
        await deleteMissing('trading_account', 'id', tradingAccountIds);
        await deleteOrphans('connection_config', [['id', connectionConfigIds], ['template_id', templateIds]]);
        await deleteMissing('broker_template', 'id', templateIds);
        await deleteMissing('strategy', 'id', strategyIds);
        await deleteMissing('product', 'id', productIds);

        await connection.execute('DELETE FROM admin_runtime_config WHERE config_key IN (?, ?, ?, ?, ?, ?)', ['settings', 'risk_versions', 'blacklist', 'codes', 'margin_pool', 'approval_config']);
        for (const [configKey, payload] of [
          ['settings', state.settings],
          ['risk_versions', state.riskVersions],
          ['blacklist', state.blacklist],
          ['codes', state.codes],
          ['margin_pool', state.marginPool],
          ['approval_config', state.approvals],
        ]) {
          await connection.execute('INSERT INTO admin_runtime_config (config_key, payload_json, updated_at) VALUES (?, ?, CURRENT_TIMESTAMP(6))', [configKey, json(payload)]);
        }

        for (const user of users.values()) await connection.execute(`INSERT INTO admin_user (id, role, password_hash, totp, status, password_change_required, created_at, last_login_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE role=VALUES(role), password_hash=VALUES(password_hash), totp=VALUES(totp), status=VALUES(status), password_change_required=VALUES(password_change_required), last_login_at=VALUES(last_login_at)`, [user.id, user.role, user.passwordHash, user.totp || '000000', user.status, user.passwordChangeRequired ? 1 : 0, dbDate(user.createdAt, new Date()), dbDate(user.lastLoginAt)]);
        for (const product of state.products) await connection.execute(`INSERT INTO product (id, name, type, nav_value, status, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE name=VALUES(name), type=VALUES(type), nav_value=VALUES(nav_value), status=VALUES(status), updated_at=VALUES(updated_at)`, [product.id, product.name, product.type, product.nav || '0', product.status || 'active', dbDate(product.createdAt, new Date()), dbDate(product.updatedAt, new Date())]);
        for (const strategy of state.strategies) {
          await connection.execute(`INSERT INTO strategy (id, name, status, created_at, updated_at) VALUES (?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE name=VALUES(name), status=VALUES(status), updated_at=VALUES(updated_at)`, [strategy.id, strategy.name, strategy.status || 'active', dbDate(strategy.createdAt, new Date()), dbDate(strategy.updatedAt, new Date())]);
          await connection.execute('DELETE FROM strategy_product WHERE strategy_id = ?', [strategy.id]);
          for (const productId of strategy.productIds || []) await connection.execute('INSERT IGNORE INTO strategy_product (strategy_id, product_id) VALUES (?, ?)', [strategy.id, productId]);
        }
        for (const template of state.templates) await connection.execute(`INSERT INTO broker_template (id, name, broker_type, protocol_version, front_ref, secret_ref, public_config_json, status, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE name=VALUES(name), broker_type=VALUES(broker_type), protocol_version=VALUES(protocol_version), front_ref=VALUES(front_ref), secret_ref=VALUES(secret_ref), public_config_json=VALUES(public_config_json), status=VALUES(status), updated_at=VALUES(updated_at)`, [template.id, template.name, template.brokerType, template.protocolVersion, template.front || null, template.secretRef || null, json(template.publicConfig), template.status || 'active', dbDate(template.createdAt, new Date()), dbDate(template.updatedAt, new Date())]);
        for (const config of state.connectionConfigs) await connection.execute(`INSERT INTO connection_config (id, name, template_id, broker_type, secret_ref, public_config_json, version, state, proposer_id, reviewer_id, reviewed_at, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE name=VALUES(name), template_id=VALUES(template_id), broker_type=VALUES(broker_type), secret_ref=VALUES(secret_ref), public_config_json=VALUES(public_config_json), version=VALUES(version), state=VALUES(state), proposer_id=VALUES(proposer_id), reviewer_id=VALUES(reviewer_id), reviewed_at=VALUES(reviewed_at), updated_at=VALUES(updated_at)`, [config.id, config.name, config.templateId, config.brokerType || null, config.secretRef || null, json(config.publicConfig), config.version || 1, config.state || 'DRAFT', config.proposerId || null, config.reviewerId || null, dbDate(config.reviewedAt), dbDate(config.createdAt, new Date()), dbDate(config.updatedAt, new Date())]);
        for (const account of state.accounts) await connection.execute(`INSERT INTO fund_account (id, name, product_id, account_no_masked, broker_type, template_id, connection_config_id, permissions_json, status, lifecycle_status, connection_state, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE name=VALUES(name), product_id=VALUES(product_id), account_no_masked=VALUES(account_no_masked), broker_type=VALUES(broker_type), template_id=VALUES(template_id), connection_config_id=VALUES(connection_config_id), permissions_json=VALUES(permissions_json), status=VALUES(status), lifecycle_status=VALUES(lifecycle_status), connection_state=VALUES(connection_state), updated_at=VALUES(updated_at)`, [account.id, account.name || account.id, account.productId || null, account.accountNoMasked || null, account.brokerType || account.broker || 'LDP', account.templateId || null, account.connectionConfigId || null, json(account.permissions, []), account.status || 'ok', account.lifecycleStatus || 'active', account.connectionState || 'DISCONNECTED', dbDate(account.createdAt, new Date()), dbDate(account.updatedAt, new Date())]);
        for (const account of state.tradingAccounts) await connection.execute(`INSERT INTO trading_account (id, name, product_id, permissions_json, strategy_ids_json, status, lifecycle_status, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE name=VALUES(name), product_id=VALUES(product_id), permissions_json=VALUES(permissions_json), strategy_ids_json=VALUES(strategy_ids_json), status=VALUES(status), lifecycle_status=VALUES(lifecycle_status), updated_at=VALUES(updated_at)`, [account.id, account.name, account.productId || null, json(account.permissions, []), json(account.strategyIds, []), account.status || 'active', account.lifecycleStatus || 'active', dbDate(account.createdAt, new Date()), dbDate(account.updatedAt, new Date())]);
        for (const account of state.tradingAccounts) {
          await connection.execute('DELETE FROM trading_account_fund WHERE trading_account_id = ?', [account.id]);
          for (const fundAccountId of account.fundAccountIds || []) await connection.execute('INSERT IGNORE INTO trading_account_fund (trading_account_id, fund_account_id) VALUES (?, ?)', [account.id, fundAccountId]);
        }
        for (const binding of state.accountBindings) await connection.execute(`INSERT INTO account_binding (id, account_type, account_id, product_id, strategy_id, status, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE product_id=VALUES(product_id), strategy_id=VALUES(strategy_id), status=VALUES(status), updated_at=VALUES(updated_at)`, [binding.id, binding.accountType, binding.accountId, binding.productId || null, binding.strategyId || null, binding.status || 'active', dbDate(binding.createdAt, new Date()), dbDate(binding.updatedAt, new Date())]);
        for (const request of state.openingApplications) await connection.execute(`INSERT INTO account_opening_request (id, account_type, applicant_name, name, account_id, product_id, broker_type, template_id, connection_config_id, account_no_masked, permissions_json, state, requested_by, reviewer_id, requested_at, reviewed_at, review_reason, reason, credentials_ref, connection_state, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE applicant_name=VALUES(applicant_name), name=VALUES(name), account_id=VALUES(account_id), state=VALUES(state), reviewer_id=VALUES(reviewer_id), reviewed_at=VALUES(reviewed_at), review_reason=VALUES(review_reason), reason=VALUES(reason), credentials_ref=VALUES(credentials_ref), connection_state=VALUES(connection_state), updated_at=VALUES(updated_at)`, [request.id, request.accountType, request.applicantName, request.name || null, request.accountId || null, request.productId || null, request.brokerType || 'LDP', request.templateId || null, request.connectionConfigId || null, request.accountNoMasked || null, json(request.permissions, []), request.state, request.requestedBy, request.reviewerId || null, dbDate(request.requestedAt, new Date()), dbDate(request.reviewedAt), request.reviewReason || null, request.reason || null, request.credentialsRef || null, request.connectionState || null, dbDate(request.createdAt, new Date()), dbDate(request.updatedAt, new Date())]);
        for (const record of state.approvalRecords) await connection.execute(`INSERT IGNORE INTO approval_record (id, target_type, target_id, action, state, actor_id, reviewer_id, reason, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`, [record.id, record.targetType, record.targetId, record.action, record.state, record.actorId || null, record.reviewerId || null, record.reason || null, dbDate(record.createdAt, new Date())]);
        for (const version of state.configVersions) await connection.execute(`INSERT INTO config_version (id, config_type, version, state, payload_json, proposer_id, reviewer_id, reviewed_at, published_at, created_at, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE state=VALUES(state), payload_json=VALUES(payload_json), proposer_id=VALUES(proposer_id), reviewer_id=VALUES(reviewer_id), reviewed_at=VALUES(reviewed_at), published_at=VALUES(published_at), updated_at=VALUES(updated_at)`, [version.id, version.configType, version.version, version.state, json(version.payload), version.proposerId || null, version.reviewerId || null, dbDate(version.reviewedAt), dbDate(version.publishedAt), dbDate(version.createdAt, new Date()), dbDate(version.updatedAt, new Date())]);
        for (const dispatch of state.dispatches) await connection.execute(`INSERT INTO dispatch_record (id, config_type, version, target, state, latency_ms, error_code, time) VALUES (?, ?, ?, ?, ?, ?, ?, ?) ON DUPLICATE KEY UPDATE state=VALUES(state), latency_ms=VALUES(latency_ms), error_code=VALUES(error_code), time=VALUES(time)`, [dispatch.id, dispatch.type || 'unknown', dispatch.version || '', dispatch.target || '', dispatch.state || 'PENDING', dispatch.latencyMs || null, dispatch.errorCode || null, dispatch.time || new Date()]);
        for (const event of state.outbox) await connection.execute(`INSERT IGNORE INTO outbox_event (id, event_type, aggregate_type, aggregate_id, actor_id, payload_json, state, published_at, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`, [event.id, event.type, event.aggregateType, event.aggregateId, event.actorId || null, json(event.payload), event.state || 'PENDING', dbDate(event.publishedAt), dbDate(event.createdAt, new Date())]);
        for (const entry of state.audits) await connection.execute(`INSERT IGNORE INTO audit_event (id, actor_id, actor_role, source_ip, action, target_id, result, before_json, after_json, created_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, [entry.id, entry.actor, entry.role, entry.ip || null, entry.action, entry.target, entry.result, entry.before ? json(entry.before) : null, entry.after ? json(entry.after) : null, dbDate(entry.time, new Date())]);
        for (const [key, value] of state.idempotency.entries()) {
          await connection.execute(`INSERT INTO idempotency_record (idempotency_hash, idempotency_key, response_json, created_at, updated_at) VALUES (SHA2(?, 256), ?, ?, ?, ?) ON DUPLICATE KEY UPDATE idempotency_key=VALUES(idempotency_key), response_json=VALUES(response_json), updated_at=VALUES(updated_at)`, [key, key, json(value, null), new Date(), new Date()]);
        }
        await connection.commit();
      } catch (error) { await connection.rollback(); throw error; } finally { connection.release(); }
    },
    async close() { await pool.end(); },
  };
  if (autoMigrate) await repository.migrate();
  await repository.ping();
  return repository;
}
