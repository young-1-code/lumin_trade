import { ApiError, type PositionsData } from '../domain/types.js';
import type { Ledger } from '../domain/ledger.js';
import type http2 from 'node:http2';
import { GrpcTransport, type GrpcTlsOptions } from './grpcTransport.js';
import { codeName } from '../domain/seed.js';

/** Durable account facts required by the account overview pages. */
export interface TradeAccountQueryClient {
  positions(acctId: string): Promise<PositionsData>;
}

/** Explicit local-only adapter for memory mode and tests. */
export class LedgerAccountQueryClient implements TradeAccountQueryClient {
  constructor(private readonly ledger: Ledger) {}

  async positions(acctId: string): Promise<PositionsData> {
    return this.ledger.positions(acctId);
  }
}

export function unavailableAccountQuery(): never {
  throw new ApiError(50305, '持仓、资金查询服务尚未接入交易事实中心', 503);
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

function fieldTag(number: number, wireType: number): Buffer {
  return varint(BigInt((number << 3) | wireType));
}

function field(number: number, value: bigint): Buffer {
  return Buffer.concat([fieldTag(number, 0), varint(value)]);
}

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
  throw new Error('invalid protobuf varint');
}

function decode(buffer: Buffer): Decoded {
  const result: Decoded = new Map();
  let offset = 0;
  while (offset < buffer.length) {
    const header = readVarint(buffer, offset);
    offset = header.next;
    const number = Number(header.value >> 3n);
    const wireType = Number(header.value & 7n);
    if (wireType === 0) {
      const value = readVarint(buffer, offset);
      offset = value.next;
      result.set(number, value.value);
    } else if (wireType === 2) {
      const length = readVarint(buffer, offset);
      offset = length.next;
      const end = offset + Number(length.value);
      if (end > buffer.length) throw new Error('invalid protobuf length');
      const value = buffer.subarray(offset, end);
      const previous = result.get(number);
      result.set(number, previous instanceof Array ? [...previous, value] : value);
      offset = end;
    } else {
      throw new Error(`unsupported protobuf wire type ${wireType}`);
    }
  }
  return result;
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
  if (Array.isArray(value) && value.length > 0) return value[0].toString('utf8');
  return '';
}

function nestedFields(fields: Decoded, number: number): Decoded[] {
  const value = fields.get(number);
  if (!Array.isArray(value)) return Buffer.isBuffer(value) ? [decode(value)] : [];
  return value.map((item) => decode(item));
}

function accountNumber(accountId: string): bigint {
  const digits = accountId.replace(/\D/g, '');
  if (!digits) throw new ApiError(10004, '账户编号无法映射到交易管理器');
  return BigInt(digits);
}

function fixed(value: bigint): string {
  return value.toString();
}

/** gRPC account-facts client backed by trade-manager's snapshot repository. */
export class TradeManagerAccountQueryClient implements TradeAccountQueryClient {
  private readonly transport: GrpcTransport;
  private readonly token: string;

  constructor(address: string, token = '', tls: GrpcTlsOptions = {}) {
    this.transport = new GrpcTransport(address, tls);
    this.token = token.trim();
  }

  async positions(acctId: string): Promise<PositionsData> {
    const account = accountNumber(acctId);
    const rows = await this.stream('/lumin.trading.v1.TradeAccountQueryService/GetPositions', field(1, account));
    const positionRows = rows.map((row) => {
      const code = stringField(row, 2);
      return {
        acctId,
        code,
        codeName: codeName(code),
        qty: Number(signedField(row, 3)),
        availableQty: Number(signedField(row, 4)),
        avgCost: fixed(signedField(row, 5)),
        last: fixed(signedField(row, 6)),
        marketValue: fixed(signedField(row, 7)),
        pnl: fixed(signedField(row, 8)),
        pnlPpm: 0,
      };
    });
    const funds = await this.unary('/lumin.trading.v1.TradeAccountQueryService/GetFunds', field(1, account));
    let marginDebt: PositionsData['marginDebt'] = null;
    try {
      const debt = await this.unary('/lumin.trading.v1.TradeAccountQueryService/GetMarginDebt', field(1, account));
      marginDebt = {
        acctId,
        debtBalance: fixed(signedField(debt, 2)),
        interest: fixed(signedField(debt, 3)),
        maintenanceRatioPpm: Number(bigintField(debt, 4)),
      };
    } catch (error) {
      if (!(error instanceof ApiError) || error.status !== 404) throw error;
    }
    return {
      positions: positionRows,
      funds: {
        acctId,
        available: fixed(signedField(funds, 2)),
        frozen: fixed(signedField(funds, 3)),
        marketValue: fixed(signedField(funds, 4)),
        totalAsset: fixed(signedField(funds, 5)),
      },
      marginDebt,
    };
  }

  private unary(path: string, message: Buffer): Promise<Decoded> {
    return this.request(path, message).then((body) => decode(body));
  }

  private stream(path: string, message: Buffer): Promise<Decoded[]> {
    return this.request(path, message, true).then((body) => {
      const rows: Decoded[] = [];
      let pending = body;
      while (pending.length >= 5) {
        const length = pending.readUInt32BE(1);
        if (pending.length < length + 5 || pending[0] !== 0) throw new ApiError(50201, '账户查询返回了无效 gRPC 流', 502);
        rows.push(decode(pending.subarray(5, length + 5)));
        pending = pending.subarray(length + 5);
      }
      if (pending.length !== 0) throw new ApiError(50201, '账户查询 gRPC 流不完整', 502);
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
        reject(new ApiError(50400, '交易账户查询 gRPC 请求超时', 504));
      }, 5_000);
      const request = session.request({
        ':method': 'POST', ':path': path, 'content-type': 'application/grpc',
        te: 'trailers', 'grpc-encoding': 'identity',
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
        if (Number(value[':status'] ?? 0) !== 200) fail(new ApiError(50200, '交易账户查询 HTTP 状态异常', 502));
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
          reject(new ApiError(numeric === 5 ? 40400 : 50200, grpcMessage || `交易账户查询 gRPC 错误 ${status}`, numeric === 5 ? 404 : 502));
          return;
        }
        const data = Buffer.concat(chunks);
        if (streaming) {
          resolve(data);
          return;
        }
        if (data.length < 5 || data[0] !== 0) {
          reject(new ApiError(50201, '交易账户查询返回了无效 gRPC 响应', 502));
          return;
        }
        const length = data.readUInt32BE(1);
        if (data.length < length + 5) {
          reject(new ApiError(50201, '交易账户查询响应不完整', 502));
          return;
        }
        resolve(data.subarray(5, length + 5));
      });
      request.end(frame(message));
    });
  }
}
