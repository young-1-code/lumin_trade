import { ApiError, type AuditLog, type ChildOrder, type Order, type RiskAlert, type Side, type T0Detail, type T0Instance } from '../domain/types.js';
import type { Ledger } from '../domain/ledger.js';
import type http2 from 'node:http2';
import { GrpcTransport, type GrpcTlsOptions } from './grpcTransport.js';
import { codeName } from '../domain/seed.js';

/**
 * Read-side contract for strategy, risk and audit facts.
 *
 * These facts are deliberately separate from the order/account query
 * contract: T0 state and risk/audit records have different retention and
 * ownership rules, and must not be reconstructed from the BFF Ledger.
 */
export interface TradeOperationalQueryClient {
  listT0Instances(accountIds: readonly string[]): Promise<T0Instance[]>;
  getT0Detail(instanceId: string, accountIds: readonly string[]): Promise<T0Detail>;
  listRiskAlerts(accountIds: readonly string[]): Promise<RiskAlert[]>;
  listAuditLogs(accountIds: readonly string[]): Promise<AuditLog[]>;
}

/** Explicit local-only adapter used by embedded tests and the memory demo. */
export class LedgerOperationalQueryClient implements TradeOperationalQueryClient {
  constructor(private readonly ledger: Ledger) {}

  async listT0Instances(accountIds: readonly string[]): Promise<T0Instance[]> {
    return this.ledger.listInstances(accountIds);
  }

  async getT0Detail(instanceId: string, accountIds: readonly string[]): Promise<T0Detail> {
    const detail = this.ledger.getInstance(instanceId);
    if (!accountIds.includes(detail.instance.acctId)) {
      throw new ApiError(40004, '无权访问该 T0 实例', 403);
    }
    return detail;
  }

  async listRiskAlerts(accountIds: readonly string[]): Promise<RiskAlert[]> {
    return this.ledger.listAlerts(accountIds);
  }

  async listAuditLogs(accountIds: readonly string[]): Promise<AuditLog[]> {
    return this.ledger.listAudits(accountIds);
  }
}

type Decoded = Map<number, bigint | string | Buffer | Buffer[]>;

function varint(value: bigint): Buffer {
  let current = BigInt.asUintN(64, value);
  const bytes: number[] = [];
  do {
    let next = Number(current & 0x7fn);
    current >>= 7n;
    if (current !== 0n) next |= 0x80;
    bytes.push(next);
  } while (current !== 0n);
  return Buffer.from(bytes);
}

function tag(number: number, wireType: number): Buffer { return varint(BigInt((number << 3) | wireType)); }
function intField(number: number, value: bigint): Buffer { return Buffer.concat([tag(number, 0), varint(value)]); }
function frame(message: Buffer): Buffer {
  const header = Buffer.allocUnsafe(5);
  header[0] = 0;
  header.writeUInt32BE(message.length, 1);
  return Buffer.concat([header, message]);
}
function readVarint(buffer: Buffer, offset: number): { value: bigint; next: number } {
  let value = 0n;
  let shift = 0n;
  let cursor = offset;
  while (cursor < buffer.length && shift <= 63n) {
    const byte = buffer[cursor++];
    value |= BigInt(byte & 0x7f) << shift;
    if ((byte & 0x80) === 0) return { value, next: cursor };
    shift += 7n;
  }
  throw new Error('invalid operational protobuf varint');
}
function decode(buffer: Buffer): Decoded {
  const fields: Decoded = new Map();
  let offset = 0;
  while (offset < buffer.length) {
    const header = readVarint(buffer, offset);
    offset = header.next;
    const number = Number(header.value >> 3n);
    const wireType = Number(header.value & 7n);
    if (wireType === 0) {
      const value = readVarint(buffer, offset);
      offset = value.next;
      fields.set(number, value.value);
    } else if (wireType === 2) {
      const length = readVarint(buffer, offset);
      offset = length.next;
      const end = offset + Number(length.value);
      if (end > buffer.length) throw new Error('invalid operational protobuf length');
      const value = buffer.subarray(offset, end);
      const previous = fields.get(number);
      fields.set(number, previous instanceof Array ? [...previous, value] : value);
      offset = end;
    } else {
      throw new Error(`unsupported operational protobuf wire type ${wireType}`);
    }
  }
  return fields;
}
function bigintField(fields: Decoded, number: number): bigint {
  const value = fields.get(number);
  return typeof value === 'bigint' ? value : 0n;
}
function signedField(fields: Decoded, number: number): bigint {
  const value = bigintField(fields, number);
  return value >= (1n << 63n) ? value - (1n << 64n) : value;
}
function stringField(fields: Decoded, number: number): string {
  const value = fields.get(number);
  if (typeof value === 'string') return value;
  if (Buffer.isBuffer(value)) return value.toString('utf8');
  return '';
}
function nestedField(fields: Decoded, number: number): Decoded | null {
  const value = fields.get(number);
  return Buffer.isBuffer(value) ? decode(value) : null;
}
function nestedFields(fields: Decoded, number: number): Decoded[] {
  const value = fields.get(number);
  if (Buffer.isBuffer(value)) return [decode(value)];
  return Array.isArray(value) ? value.map((item) => decode(item)) : [];
}
function accountNumber(acctId: string): bigint {
  const digits = acctId.replace(/\D/g, '');
  if (!digits) throw new ApiError(10004, '账户编号无法映射到交易管理器');
  return BigInt(digits);
}
function id(value: bigint): string { return value > 0n ? value.toString() : ''; }
function numberValue(value: bigint): number {
  const result = Number(value);
  return Number.isSafeInteger(result) ? result : 0;
}
function nsToMs(value: bigint): number {
  return value > 0n ? Number(value / 1_000_000n) : Date.now();
}
function t0Status(value: bigint): T0Instance['status'] {
  switch (Number(value)) {
    case 2: return 'RUNNING';
    case 3: return 'PAUSED';
    case 4: return 'FINISHED';
    default: return 'LOADED';
  }
}
function side(value: bigint): Side { return Number(value) === 2 ? 'sell' : 'buy'; }
function orderStatus(value: bigint): Order['status'] {
  switch (Number(value)) {
    case 2: return 'submitted';
    case 3: return 'partial';
    case 4: return 'filled';
    case 5: return 'cancelled';
    case 6: case 7: return 'rejected';
    default: return 'pending';
  }
}
function bizType(value: bigint): Order['bizType'] {
  return Number(value) === 8 ? 'future' : Number(value) === 2 ? 'margin' : 'spot';
}
function orderType(value: bigint): Order['orderType'] {
  switch (Number(value)) {
    case 2: return 'counterparty';
    case 3: return 'queue';
    default: return 'limit';
  }
}
function orderFromRow(fields: Decoded): ChildOrder {
  const numeric = id(bigintField(fields, 1));
  const code = stringField(fields, 6);
  const parent = id(bigintField(fields, 2));
  const updatedAt = nsToMs(signedField(fields, 14));
  return {
    orderId: `GW-${numeric}`,
    clientOrderId: `GW-${id(bigintField(fields, 3)) || numeric}`,
    parentId: parent ? `P-${parent}` : `P-${numeric}`,
    acctId: `A${bigintField(fields, 5).toString().padStart(4, '0')}`,
    bizType: bizType(bigintField(fields, 16)),
    code,
    codeName: codeName(code),
    side: side(bigintField(fields, 15)),
    orderType: orderType(bigintField(fields, 17)),
    price: id(signedField(fields, 9)) || null,
    quantity: numberValue(signedField(fields, 10)),
    filledQty: numberValue(signedField(fields, 11)),
    avgPrice: id(signedField(fields, 12)) || null,
    status: orderStatus(bigintField(fields, 8)),
    createdAt: updatedAt,
    updatedAt,
  };
}
function t0FromRow(fields: Decoded): T0Instance {
  const account = bigintField(fields, 2).toString();
  const acctId = `A${account.padStart(4, '0')}`;
  const code = stringField(fields, 3);
  const forcedCloseAt = stringField(fields, 18) || '14:50';
  return {
    instanceId: `T0-${id(bigintField(fields, 1))}`,
    code,
    codeName: codeName(code),
    acctId,
    status: t0Status(bigintField(fields, 4)),
    baseQty: numberValue(signedField(fields, 5)),
    buyQty: numberValue(signedField(fields, 6)),
    sellQty: numberValue(signedField(fields, 7)),
    netExposure: numberValue(signedField(fields, 8)),
    exposureLimit: numberValue(signedField(fields, 9)),
    tReturnPpm: numberValue(bigintField(fields, 11)),
    pnl: signedField(fields, 10).toString(),
    signalCount: numberValue(bigintField(fields, 12)),
    forcedCloseAt,
    params: {
      effectiveStartDate: stringField(fields, 14), effectiveEndDate: stringField(fields, 15),
      startTime: stringField(fields, 16) || '09:30', endTime: stringField(fields, 17) || '14:50',
      buySignalPpm: numberValue(bigintField(fields, 19)), sellSignalPpm: numberValue(bigintField(fields, 20)),
      qtyPerLevel: numberValue(signedField(fields, 21)), maxDeviationQty: numberValue(signedField(fields, 22)),
      bandStepPpm: numberValue(bigintField(fields, 23)), bandLevels: numberValue(bigintField(fields, 24)),
      confidenceLowPpm: numberValue(bigintField(fields, 25)), confidenceHighPpm: numberValue(bigintField(fields, 26)),
      signalStaleSeconds: 0, panicMovePpm: 0, forcedCloseAt, signalSource: 'builtin',
    },
    updatedAt: nsToMs(signedField(fields, 13)),
  };
}

/** gRPC read client for T0 and operational fact snapshots owned by trade-manager. */
export class TradeManagerOperationalQueryClient implements TradeOperationalQueryClient {
  private readonly transport: GrpcTransport;
  private readonly token: string;

  constructor(address: string, token = '', tls: GrpcTlsOptions = {}) {
    this.transport = new GrpcTransport(address, tls);
    this.token = token.trim();
  }

  async listT0Instances(accountIds: readonly string[]): Promise<T0Instance[]> {
    const result: T0Instance[] = [];
    for (const acctId of accountIds) {
      const rows = await this.stream(
        '/lumin.trading.v1.TradeOperationalQueryService/GetT0Instances',
        Buffer.concat([intField(1, accountNumber(acctId)), intField(2, 1000n)]),
      );
      result.push(...rows.map(t0FromRow));
    }
    return result;
  }

  async getT0Detail(instanceId: string, accountIds: readonly string[]): Promise<T0Detail> {
    const match = instanceId.match(/(?:T0-)?(\d+)$/i);
    if (!match) throw new ApiError(20002, 'T0 实例号格式无效', 404);
    for (const acctId of accountIds) {
      let fields: Decoded;
      try {
        fields = decode(await this.request(
          '/lumin.trading.v1.TradeOperationalQueryService/GetT0Detail',
          Buffer.concat([intField(1, BigInt(match[1])), intField(2, accountNumber(acctId))]),
        ));
      } catch (error) {
        if (error instanceof ApiError && error.status === 404) continue;
        throw error;
      }
      const instanceFields = nestedField(fields, 1);
      if (!instanceFields) throw new ApiError(50201, '交易管理器返回了无效 T0 详情', 502);
      const instance = t0FromRow(instanceFields);
      const signals = nestedFields(fields, 2).map((row) => ({
        ts: nsToMs(signedField(row, 1)), side: side(bigintField(row, 2)),
        price: signedField(row, 3).toString(), qty: numberValue(signedField(row, 4)),
      }));
      const exposureSeries = nestedFields(fields, 3).map((row) => ({
        ts: nsToMs(signedField(row, 1)), exposure: numberValue(signedField(row, 2)),
      }));
      const children = nestedFields(fields, 4).map(orderFromRow);
      return { instance, signals, exposureSeries, children };
    }
    throw new ApiError(40402, 'T0 实例不存在', 404);
  }

  async listRiskAlerts(accountIds: readonly string[]): Promise<RiskAlert[]> {
    const result: RiskAlert[] = [];
    for (const acctId of accountIds) {
      const rows = await this.stream(
        '/lumin.trading.v1.TradeOperationalQueryService/GetRiskAlerts',
        intField(1, accountNumber(acctId)),
      );
      result.push(...rows.map((row) => ({
        alertId: stringField(row, 1), level: stringField(row, 2) as RiskAlert['level'],
        acctId, code: stringField(row, 4) || undefined, rule: stringField(row, 5),
        message: stringField(row, 6), ts: nsToMs(signedField(row, 7)), read: bigintField(row, 8) !== 0n,
      })));
    }
    return result;
  }

  async listAuditLogs(accountIds: readonly string[]): Promise<AuditLog[]> {
    const result: AuditLog[] = [];
    for (const acctId of accountIds) {
      const rows = await this.stream(
        '/lumin.trading.v1.TradeOperationalQueryService/GetAuditLogs',
        intField(1, accountNumber(acctId)),
      );
      result.push(...rows.map((row) => ({
        logId: stringField(row, 1), actor: stringField(row, 2), acctId,
        action: stringField(row, 4), target: stringField(row, 5), detail: stringField(row, 6),
        ts: nsToMs(signedField(row, 7)),
      })));
    }
    return result;
  }

  private stream(path: string, message: Buffer): Promise<Decoded[]> {
    return this.request(path, message, true).then((body) => {
      const rows: Decoded[] = [];
      let pending = body;
      while (pending.length >= 5) {
        const length = pending.readUInt32BE(1);
        if (pending[0] !== 0 || pending.length < length + 5) throw new ApiError(50201, '交易管理器返回了无效操作查询流', 502);
        rows.push(decode(pending.subarray(5, length + 5)));
        pending = pending.subarray(length + 5);
      }
      if (pending.length !== 0) throw new ApiError(50201, '交易管理器操作查询流不完整', 502);
      return rows;
    });
  }

  private request(path: string, message: Buffer, streaming = false): Promise<Buffer> {
    return new Promise((resolve, reject) => {
      const session = this.transport.connect();
      const chunks: Buffer[] = [];
      let status = '0';
      let grpcMessage = '';
      const timer = setTimeout(() => {
        session.close();
        reject(new ApiError(50400, '交易管理器操作查询 gRPC 请求超时', 504));
      }, 5_000);
      const request = session.request({
        ':method': 'POST', ':path': path, 'content-type': 'application/grpc', te: 'trailers', 'grpc-encoding': 'identity',
        ...(this.token ? { 'x-lumin-service-token': this.token } : {}),
      });
      const headers = (value: http2.IncomingHttpHeaders) => {
        if (value['grpc-status'] !== undefined) status = String(value['grpc-status']);
        if (value['grpc-message'] !== undefined) {
          try { grpcMessage = decodeURIComponent(String(value['grpc-message'])); } catch { grpcMessage = String(value['grpc-message']); }
        }
      };
      const fail = (error: unknown) => { clearTimeout(timer); session.close(); reject(error); };
      request.on('response', (value) => {
        headers(value);
        if (Number(value[':status'] ?? 0) !== 200) fail(new ApiError(50200, '交易管理器操作查询 HTTP 状态异常', 502));
      });
      request.on('trailers', headers);
      request.on('data', (chunk: Buffer) => chunks.push(Buffer.from(chunk)));
      request.on('error', fail);
      session.on('error', fail);
      request.on('end', () => {
        clearTimeout(timer);
        session.close();
        if (status !== '0') {
          const numeric = Number(status);
          const unavailable = numeric === 12;
          reject(new ApiError(unavailable ? 50306 : numeric === 5 ? 40402 : 50200,
            unavailable ? 'T0、风控和审计事实查询服务尚未启用' : grpcMessage || `交易管理器操作查询 gRPC 错误 ${status}`,
            unavailable ? 503 : numeric === 5 ? 404 : 502));
          return;
        }
        const data = Buffer.concat(chunks);
        if (streaming) { resolve(data); return; }
        if (data.length < 5 || data[0] !== 0) {
          reject(new ApiError(50201, '交易管理器返回了无效操作查询响应', 502));
          return;
        }
        const length = data.readUInt32BE(1);
        if (data.length < length + 5) {
          reject(new ApiError(50201, '交易管理器操作查询响应不完整', 502));
          return;
        }
        resolve(data.subarray(5, length + 5));
      });
      request.end(frame(message));
    });
  }
}

/**
 * Fail-closed implementation used when the durable operational query service
 * has not been configured yet. It is preferable to returning a stale or
 * process-local T0/risk/audit projection in production.
 */
export class UnavailableOperationalQueryClient implements TradeOperationalQueryClient {
  private unavailable(): never {
    throw new ApiError(50306, 'T0、风控和审计查询服务尚未接入交易事实中心', 503);
  }

  listT0Instances(_accountIds: readonly string[]): Promise<T0Instance[]> { return this.unavailable(); }
  getT0Detail(_instanceId: string, _accountIds: readonly string[]): Promise<T0Detail> { return this.unavailable(); }
  listRiskAlerts(_accountIds: readonly string[]): Promise<RiskAlert[]> { return this.unavailable(); }
  listAuditLogs(_accountIds: readonly string[]): Promise<AuditLog[]> { return this.unavailable(); }
}
