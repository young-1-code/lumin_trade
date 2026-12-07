import type http2 from 'node:http2';
import { GrpcTransport, type GrpcTlsOptions } from './grpcTransport.js';
import type { Fill, Order, ParentOrder, Side } from '../domain/types.js';
import { codeName } from '../domain/seed.js';

type Decoded = Map<number, bigint | string>;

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

function tag(number: number): Buffer { return varint(BigInt(number << 3)); }
function field(number: number, value: bigint): Buffer { return Buffer.concat([tag(number), varint(value)]); }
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
      result.set(number, buffer.subarray(offset, end).toString('utf8'));
      offset = end;
    } else {
      throw new Error(`unsupported protobuf wire type ${wireType}`);
    }
  }
  return result;
}
function bigint(fields: Decoded, number: number): bigint {
  const value = fields.get(number);
  return typeof value === 'bigint' ? value : 0n;
}
function signed(fields: Decoded, number: number): bigint {
  const value = bigint(fields, number);
  return value >= (1n << 63n) ? value - (1n << 64n) : value;
}
function string(fields: Decoded, number: number): string {
  const value = fields.get(number);
  return typeof value === 'string' ? value : '';
}
function accountNumber(accountId: string): bigint {
  const digits = accountId.replace(/\D/g, '');
  if (!digits) throw new Error(`account id cannot be mapped to trade-manager: ${accountId}`);
  return BigInt(digits);
}
function id(value: bigint): string { return value === 0n ? '' : value.toString(); }
function nsToMs(value: bigint): number {
  if (value <= 0n) return Date.now();
  return Number(value / 1_000_000n);
}
function status(value: bigint): Order['status'] {
  switch (Number(value)) {
    case 3: return 'partial';
    case 4: return 'filled';
    case 5: return 'cancelled';
    case 6:
    case 7: return 'rejected';
    case 2: return 'submitted';
    default: return 'pending';
  }
}
function side(value: bigint): Side { return Number(value) === 2 ? 'sell' : 'buy'; }
function orderType(value: bigint): Order['orderType'] {
  switch (Number(value)) {
    case 2: return 'counterparty';
    case 3: return 'queue';
    default: return 'limit';
  }
}
function bizType(value: bigint): Order['bizType'] {
  return Number(value) === 8 ? 'future' : Number(value) === 2 ? 'margin' : 'spot';
}

export interface TradeHistorySnapshot {
  orders: Order[];
  fills: Fill[];
  parents: ParentOrder[];
}

export interface TradeHistorySource {
  snapshot(accountIds: readonly string[]): Promise<TradeHistorySnapshot>;
}

/** Streaming TradeHistoryService client used to rebuild the BFF projection after restart. */
export class TradeHistoryGrpcClient implements TradeHistorySource {
  private readonly transport: GrpcTransport;
  private readonly token: string;

  constructor(address: string, token = '', tls: GrpcTlsOptions = {}) {
    this.transport = new GrpcTransport(address, tls);
    this.token = token.trim();
  }

  async snapshot(accountIds: readonly string[]): Promise<TradeHistorySnapshot> {
    const accountNames = new Map(accountIds.map((accountId) => [accountNumber(accountId).toString(), accountId]));
    const orders: Order[] = [];
    const parents: ParentOrder[] = [];
    for (const accountId of accountIds) {
      const rows = await this.stream('/lumin.trading.v1.TradeHistoryService/GetOrders', Buffer.concat([field(1, accountNumber(accountId)), field(3, 1000n)]));
      for (const row of rows) {
        orders.push(this.order(row, accountNames));
        const parent = this.parent(row, accountNames);
        if (parent) parents.push(parent);
      }
    }
    const byOrder = new Map(orders.map((order) => [order.orderId, order]));
    const fills: Fill[] = [];
    for (const accountId of accountIds) {
      const rows = await this.stream('/lumin.trading.v1.TradeHistoryService/GetFills', Buffer.concat([field(1, accountNumber(accountId)), field(3, 1000n)]));
      for (const row of rows) fills.push(this.fill(row, byOrder, accountNames));
    }
    return { orders, fills, parents };
  }

  private order(fields: Decoded, accountNames: Map<string, string>): Order {
    const orderId = id(bigint(fields, 1));
    const parentId = id(bigint(fields, 2));
    const updatedAt = nsToMs(signed(fields, 14));
    return {
      orderId: `GW-${orderId}`,
      clientOrderId: `GW-${id(bigint(fields, 3)) || orderId}`,
      // BFF parent identifiers use the same P-<numeric> shape returned by
      // the command client. Gateway events remain numeric on the wire and
      // are normalized by Ledger's parentIdKey matcher.
      ...(parentId ? { parentId: `P-${parentId}` } : {}),
      acctId: accountNames.get(id(bigint(fields, 5))) ?? id(bigint(fields, 5)),
      bizType: bizType(bigint(fields, 16)),
      code: string(fields, 6),
      codeName: codeName(string(fields, 6)),
      side: side(bigint(fields, 15)),
      orderType: orderType(bigint(fields, 17)),
      price: id(signed(fields, 9)) || null,
      quantity: Number(signed(fields, 10)),
      filledQty: Number(signed(fields, 11)),
      avgPrice: id(signed(fields, 12)) || null,
      status: status(bigint(fields, 8)),
      createdAt: updatedAt,
      updatedAt,
    };
  }

  private parent(fields: Decoded, accountNames: Map<string, string>): ParentOrder | null {
    if (Number(bigint(fields, 7)) !== 2) return null;
    const numericId = id(bigint(fields, 1));
    if (!numericId) return null;
    const stamp = nsToMs(signed(fields, 14));
    const quantity = Number(signed(fields, 10));
    const filledQty = Number(signed(fields, 11));
    const price = id(signed(fields, 9)) || '0';
    return {
      parentId: `P-${numericId}`,
      name: `历史母单 ${string(fields, 6)}`,
      acctId: accountNames.get(id(bigint(fields, 5))) ?? id(bigint(fields, 5)),
      bizType: bizType(bigint(fields, 16)),
      code: string(fields, 6),
      codeName: codeName(string(fields, 6)),
      side: side(bigint(fields, 15)),
      targetQty: quantity,
      filledQty,
      progressPpm: quantity > 0 ? Math.min(1_000_000, Math.round((filledQty / quantity) * 1_000_000)) : 0,
      status: statusToParent(bigint(fields, 8)),
      benchmarkPrice: price,
      avgPrice: id(signed(fields, 12)) || '0',
      slippagePpm: 0,
      createdAt: stamp,
      updatedAt: stamp,
      signalParams: { 来源: 'trade-manager history' },
    };
  }

  private fill(fields: Decoded, orders: Map<string, Order>, accountNames: Map<string, string>): Fill {
    const orderId = id(bigint(fields, 3));
    const order = orders.get(`GW-${orderId}`);
    const quantity = Number(signed(fields, 9));
    const price = id(signed(fields, 8));
    return {
      fillId: `TM-FILL-${id(bigint(fields, 1))}`,
      orderId: `GW-${orderId}`,
      acctId: accountNames.get(id(bigint(fields, 6))) ?? id(bigint(fields, 6)),
      code: string(fields, 7),
      codeName: codeName(string(fields, 7)),
      side: order?.side ?? 'buy',
      price,
      quantity,
      amount: (BigInt(price || '0') * BigInt(quantity)).toString(),
      tradedAt: nsToMs(signed(fields, 11)),
    };
  }

  private stream(path: string, message: Buffer): Promise<Decoded[]> {
    return new Promise((resolve, reject) => {
      const session = this.transport.connect();
      const rows: Decoded[] = [];
      let pending = Buffer.alloc(0);
      let grpcStatus = '0';
      let grpcMessage = '';
      const timer = setTimeout(() => {
        session.close();
        reject(new Error('trade-manager history gRPC request timed out'));
      }, 5_000);
      const request = session.request({
        ':method': 'POST', ':path': path, 'content-type': 'application/grpc',
        te: 'trailers', 'grpc-encoding': 'identity',
        ...(this.token ? { 'x-lumin-service-token': this.token } : {}),
      });
      const recordStatus = (headers: http2.IncomingHttpHeaders) => {
        if (headers['grpc-status'] !== undefined) grpcStatus = String(headers['grpc-status']);
        if (headers['grpc-message'] !== undefined) {
          const value = String(headers['grpc-message']);
          try { grpcMessage = decodeURIComponent(value); } catch { grpcMessage = value; }
        }
      };
      const fail = (error: unknown) => { clearTimeout(timer); session.close(); reject(error); };
      request.on('response', (headers) => {
        recordStatus(headers);
        if (Number(headers[':status'] ?? 0) !== 200) fail(new Error(`history HTTP status ${String(headers[':status'])}`));
      });
      request.on('trailers', (headers) => {
        recordStatus(headers);
      });
      request.on('data', (chunk: Buffer) => {
        pending = Buffer.concat([pending, Buffer.from(chunk)]);
        while (pending.length >= 5) {
          const length = pending.readUInt32BE(1);
          if (pending.length < length + 5) break;
          if (pending[0] !== 0) return fail(new Error('compressed history gRPC response is unsupported'));
          rows.push(decode(pending.subarray(5, length + 5)));
          pending = pending.subarray(length + 5);
        }
      });
      session.on('error', fail);
      request.on('error', fail);
      request.on('end', () => {
        clearTimeout(timer); session.close();
        if (grpcStatus !== '0') reject(new Error(grpcMessage || `history gRPC status ${grpcStatus}`));
        else if (pending.length !== 0) reject(new Error('truncated history gRPC response'));
        else resolve(rows);
      });
      request.end(frame(message));
    });
  }
}

function statusToParent(value: bigint): ParentOrder['status'] {
  switch (Number(value)) {
    case 1: return 'PENDING';
    case 2:
    case 3: return 'RUNNING';
    case 4:
    case 5:
    case 6:
    case 7: return 'FINISHED';
    default: return 'PENDING';
  }
}
