import http2 from 'node:http2';
import {
  ApiError,
  type CreateParentRequest,
  type Order,
  type ParentAction,
  type PlaceOrderRequest,
  type ParentOrder,
} from '../domain/types.js';
import { codeName } from '../domain/seed.js';

export interface TradeGatewayClient {
  placeOrder(input: PlaceOrderRequest, idempotencyKey: string, actor: string): Promise<Order>;
  cancelOrder(orderId: string, idempotencyKey: string, actor: string): Promise<void>;
  cancelBatch(orderIds: string[], idempotencyKey: string, actor: string): Promise<{ cancelled: number }>;
  createParent?(input: CreateParentRequest, idempotencyKey: string, actor: string): Promise<Pick<ParentOrder, 'parentId'>>;
  parentAction?(
    parentId: string,
    action: ParentAction,
    params: Record<string, unknown> | undefined,
    idempotencyKey: string,
    actor: string,
  ): Promise<void>;
}

type Decoded = Map<number, bigint | string | boolean | bigint[]>;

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

function stringField(number: number, value: string): Buffer {
  const body = Buffer.from(value, 'utf8');
  return Buffer.concat([fieldTag(number, 2), varint(BigInt(body.length)), body]);
}

function intField(number: number, value: bigint): Buffer {
  return Buffer.concat([fieldTag(number, 0), varint(value)]);
}

function boolField(number: number, value: boolean): Buffer {
  return intField(number, value ? 1n : 0n);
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

function decodeMessage(buffer: Buffer): Decoded {
  const fields: Decoded = new Map();
  let offset = 0;
  while (offset < buffer.length) {
    const tag = readVarint(buffer, offset);
    offset = tag.next;
    const number = Number(tag.value >> 3n);
    const wireType = Number(tag.value & 7n);
    if (wireType === 0) {
      const value = readVarint(buffer, offset);
      offset = value.next;
      const previous = fields.get(number);
      if (previous === undefined) fields.set(number, value.value);
      else if (Array.isArray(previous)) fields.set(number, [...previous, value.value]);
      else fields.set(number, [BigInt(previous as bigint), value.value]);
    } else if (wireType === 2) {
      const length = readVarint(buffer, offset);
      offset = length.next;
      const end = offset + Number(length.value);
      if (end > buffer.length) throw new Error('invalid protobuf length');
      fields.set(number, buffer.subarray(offset, end).toString('utf8'));
      offset = end;
    } else {
      throw new Error(`unsupported protobuf wire type ${wireType}`);
    }
  }
  return fields;
}

function fieldBigInt(fields: Decoded, number: number, fallback = 0n): bigint {
  const value = fields.get(number);
  return typeof value === 'bigint' ? value : fallback;
}

function fieldString(fields: Decoded, number: number, fallback = ''): string {
  const value = fields.get(number);
  return typeof value === 'string' ? value : fallback;
}

function fieldBool(fields: Decoded, number: number): boolean {
  return fieldBigInt(fields, number) !== 0n;
}

function accountNumber(acctId: string): bigint {
  const digits = acctId.replace(/\D/g, '');
  if (!digits) throw new ApiError(10004, '账户编号无法映射到交易网关');
  return BigInt(digits);
}

function orderIdNumber(orderId: string): bigint {
  const match = orderId.match(/(?:GW-|ORD-)?(\d+)$/);
  if (!match) throw new ApiError(20002, '网关订单号格式无效');
  return BigInt(match[1]);
}

function parentIdNumber(parentId: string): bigint {
  const match = parentId.match(/(?:P-|parent-)?(\d+)$/i);
  if (!match) throw new ApiError(20002, '母单号格式无效');
  return BigInt(match[1]);
}

function clockNs(value: string): bigint {
  const match = /^(\d{2}):(\d{2})(?::(\d{2}))?$/.exec(value.trim());
  if (!match) throw new ApiError(10001, '时间必须为 HH:MM 或 HH:MM:SS');
  const hours = Number(match[1]);
  const minutes = Number(match[2]);
  const seconds = Number(match[3] ?? 0);
  if (hours > 23 || minutes > 59 || seconds > 59) throw new ApiError(10001, '时间格式无效');
  const date = new Date();
  date.setHours(hours, minutes, seconds, 0);
  return BigInt(date.getTime()) * 1_000_000n;
}

function priceE4(value: string): bigint {
  const text = value.trim();
  if (!text || !/^\d+(?:\.\d{1,4})?$/.test(text)) return 0n;
  const [whole, fraction = ''] = text.split('.');
  return BigInt(whole) * 10_000n + BigInt(fraction.padEnd(4, '0') || '0');
}

function statusOf(value: string): Order['status'] {
  if (value === 'filled') return 'filled';
  if (value === 'partial') return 'partial';
  if (value === 'rejected') return 'rejected';
  if (value === 'cancelled') return 'cancelled';
  return 'submitted';
}

/**
 * Dependency-free plaintext gRPC unary client for the MVP write path.
 * It uses Node's built-in HTTP/2 and the checked-in trading.proto wire numbers,
 * so the BFF does not need a generated JS runtime just to place an order.
 */
export class TradeGatewayGrpcClient implements TradeGatewayClient {
  private readonly origin: string;

  constructor(address: string) {
    const normalized = address.includes('://') ? address : `http://${address}`;
    const url = new URL(normalized);
    if (url.protocol !== 'http:') throw new Error('TRADE_GATEWAY_GRPC_ADDR must use plaintext http:// for MVP');
    this.origin = url.origin;
  }

  protected unary(path: string, message: Buffer, metadata: Record<string, string>): Promise<Buffer> {
    return new Promise((resolve, reject) => {
      const session = http2.connect(this.origin);
      const chunks: Buffer[] = [];
      let grpcStatus = '0';
      let grpcMessage = '';
      const timer = setTimeout(() => {
        session.close();
        reject(new ApiError(50400, '交易网关 gRPC 请求超时', 504));
      }, 5_000);
      const request = session.request({
        ':method': 'POST',
        ':path': path,
        'content-type': 'application/grpc',
        te: 'trailers',
        'grpc-encoding': 'identity',
        ...metadata,
      });
      request.on('response', (headers) => {
        if (Number(headers[':status'] ?? 0) !== 200) {
          clearTimeout(timer);
          session.close();
          reject(new ApiError(50200, `交易网关 HTTP 状态异常: ${String(headers[':status'])}`, 502));
        }
      });
      request.on('trailers', (headers) => {
        grpcStatus = String(headers['grpc-status'] ?? '0');
        grpcMessage = String(headers['grpc-message'] ?? '');
      });
      request.on('data', (chunk: Buffer) => chunks.push(Buffer.from(chunk)));
      request.on('error', (error) => {
        clearTimeout(timer);
        session.close();
        reject(new ApiError(50200, `交易网关 gRPC 连接失败: ${error.message}`, 502));
      });
      request.on('end', () => {
        clearTimeout(timer);
        session.close();
        if (grpcStatus !== '0') {
          reject(new ApiError(50200, grpcMessage || `交易网关 gRPC 错误 ${grpcStatus}`, 502));
          return;
        }
        const data = Buffer.concat(chunks);
        if (data.length < 5) {
          reject(new ApiError(50200, '交易网关返回了空 gRPC 响应', 502));
          return;
        }
        const length = data.readUInt32BE(1);
        if (data[0] !== 0 || data.length < length + 5) {
          reject(new ApiError(50200, '交易网关返回了无效 gRPC 帧', 502));
          return;
        }
        resolve(data.subarray(5, length + 5));
      });
      request.end(frame(message));
    });
  }

  async placeOrder(input: PlaceOrderRequest, idempotencyKey: string, actor: string): Promise<Order> {
    if (input.price === null || !/^\d+$/.test(input.price) || input.price === '0') {
      throw new ApiError(10001, '交易网关 MVP 只支持带价格的限价单');
    }
    const message = Buffer.concat([
      stringField(1, String(Date.now())),
      stringField(2, idempotencyKey),
      intField(3, accountNumber(input.acctId)),
      stringField(4, input.code),
      intField(5, input.side === 'sell' ? 2n : 1n),
      intField(6, BigInt(input.price)),
      intField(7, BigInt(input.quantity)),
      stringField(8, input.orderType),
      stringField(9, input.bizType),
      stringField(10, actor),
    ]);
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.OrderService/PlaceOrder',
      message,
      { 'idempotency-key': idempotencyKey },
    ));
    const clOrdId = fieldBigInt(fields, 2);
    const status = statusOf(fieldString(fields, 3));
    if (!fieldBool(fields, 1) && status === 'rejected') {
      throw new ApiError(Number(fieldBigInt(fields, 4, 10001n)), fieldString(fields, 5, '交易网关拒绝委托'));
    }
    const createdAt = Number(fieldBigInt(fields, 6, BigInt(Date.now())));
    return {
      orderId: `GW-${clOrdId.toString()}`,
      clientOrderId: input.clientOrderId ?? `GW-${clOrdId.toString()}`,
      acctId: input.acctId,
      bizType: input.bizType,
      code: input.code,
      codeName: codeName(input.code),
      side: input.side,
      orderType: input.orderType,
      price: input.price,
      quantity: input.quantity,
      filledQty: Number(fieldBigInt(fields, 7)),
      avgPrice: fieldBigInt(fields, 8) > 0n ? fieldBigInt(fields, 8).toString() : null,
      status,
      createdAt,
      updatedAt: createdAt,
    };
  }

  async cancelOrder(orderId: string, idempotencyKey: string, actor: string): Promise<void> {
    const message = Buffer.concat([
      intField(1, orderIdNumber(orderId)),
      stringField(2, idempotencyKey),
      stringField(3, actor),
    ]);
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.OrderService/CancelOrder',
      message,
      { 'idempotency-key': idempotencyKey },
    ));
    if (!fieldBool(fields, 1)) throw new ApiError(Number(fieldBigInt(fields, 3, 20002n)), fieldString(fields, 4, '交易网关拒绝撤单'));
  }

  async cancelBatch(orderIds: string[], idempotencyKey: string, actor: string): Promise<{ cancelled: number }> {
    const fields: Buffer[] = [stringField(2, idempotencyKey), stringField(3, actor)];
    for (const orderId of orderIds) fields.push(intField(1, orderIdNumber(orderId)));
    const response = decodeMessage(await this.unary(
      '/lumin.trading.v1.OrderService/CancelBatch',
      Buffer.concat(fields),
      { 'idempotency-key': idempotencyKey },
    ));
    return { cancelled: Number(fieldBigInt(response, 2)) };
  }

  async createParent(input: CreateParentRequest, idempotencyKey: string, actor: string): Promise<Pick<ParentOrder, 'parentId'>> {
    const startNs = clockNs(input.startTime);
    const endNs = clockNs(input.endTime);
    if (endNs <= startNs) {
      throw new ApiError(10001, '母单结束时间必须晚于开始时间');
    }
    const message = Buffer.concat([
      stringField(1, String(Date.now())),
      stringField(2, idempotencyKey),
      intField(3, accountNumber(input.acctId)),
      stringField(4, input.code),
      intField(5, input.side === 'sell' ? 2n : 1n),
      intField(6, BigInt(input.targetQty)),
      // The gateway MVP accepts TWAP/POV; map the UI's VWAP choice to POV
      // until a dedicated VWAP executor is available in strategy_engine.
      stringField(7, input.benchmark === 'VWAP' ? 'pov' : 'twap'),
      intField(8, startNs),
      intField(9, endNs),
      intField(10, priceE4(input.priceLimit)),
      stringField(11, actor),
    ]);
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.ParentOrderService/CreateParent',
      message,
      { 'idempotency-key': idempotencyKey },
    ));
    if (!fieldBool(fields, 1)) {
      throw new ApiError(Number(fieldBigInt(fields, 3, 10001n)), fieldString(fields, 4, '交易网关拒绝母单'));
    }
    const parentId = fieldBigInt(fields, 2);
    if (parentId <= 0n) throw new ApiError(50200, '交易网关返回了无效母单号', 502);
    return { parentId: `P-${parentId.toString()}` };
  }

  async parentAction(
    parentId: string,
    action: ParentAction,
    params: Record<string, unknown> | undefined,
    idempotencyKey: string,
    actor: string,
  ): Promise<void> {
    const actionName = action;
    const message = Buffer.concat([
      intField(1, parentIdNumber(parentId)),
      stringField(2, actionName),
      ...(action === 'amend' ? [
        intField(3, BigInt(Number(params?.remainingQty ?? 0))),
        intField(4, priceE4(String(params?.priceLimit ?? ''))),
      ] : []),
      stringField(5, idempotencyKey),
      stringField(6, actor),
      intField(7, accountNumber(String(params?.acctId ?? ''))),
    ]);
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.ParentOrderService/Action',
      message,
      { 'idempotency-key': idempotencyKey },
    ));
    if (!fieldBool(fields, 1)) {
      throw new ApiError(Number(fieldBigInt(fields, 2, 40003n)), fieldString(fields, 3, '交易网关拒绝母单动作'));
    }
  }
}

/**
 * Northbound trade-manager client.  It shares the dependency-free HTTP/2 and
 * protobuf framing implementation with the legacy gateway client, but uses
 * TradeCommandService's durable command contract and acknowledgement fields.
 */
export class TradeManagerGrpcClient extends TradeGatewayGrpcClient {
  private static managerState(fields: Decoded): string {
    return fieldString(fields, 6, 'REJECTED');
  }

  private static ensureAccepted(fields: Decoded, fallback: string): void {
    if (TradeManagerGrpcClient.managerState(fields) === 'REJECTED' || fieldBigInt(fields, 8) !== 0n) {
      throw new ApiError(Number(fieldBigInt(fields, 8, 40003n)), fallback, 502);
    }
  }

  async placeOrder(input: PlaceOrderRequest, idempotencyKey: string, actor: string): Promise<Order> {
    if (input.price === null || !/^\d+$/.test(input.price) || input.price === '0') {
      throw new ApiError(10001, '交易管理器 MVP 只支持带价格的限价单');
    }
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.TradeCommandService/PlaceOrder',
      Buffer.concat([
        stringField(1, String(Date.now())), stringField(2, idempotencyKey),
        intField(3, accountNumber(input.acctId)), intField(4, 0n), stringField(5, input.code),
        intField(6, input.side === 'sell' ? 2n : 1n), intField(7, BigInt(input.price)),
        intField(8, BigInt(input.quantity)), stringField(9, input.orderType),
        stringField(10, input.bizType), intField(11, 1n),
      ]),
      { 'idempotency-key': idempotencyKey },
    ));
    TradeManagerGrpcClient.ensureAccepted(fields, '交易管理器拒绝委托');
    const orderId = fieldBigInt(fields, 2);
    if (orderId <= 0n) throw new ApiError(50200, '交易管理器返回了无效订单号', 502);
    const createdAt = Number(fieldBigInt(fields, 9, BigInt(Date.now() * 1_000_000)) / 1_000_000n);
    return {
      orderId: `GW-${orderId.toString()}`,
      clientOrderId: input.clientOrderId ?? `GW-${orderId.toString()}`,
      acctId: input.acctId, bizType: input.bizType, code: input.code, codeName: codeName(input.code),
      side: input.side, orderType: input.orderType, price: input.price, quantity: input.quantity,
      filledQty: 0, avgPrice: null, status: 'submitted', createdAt, updatedAt: createdAt,
    };
  }

  async cancelOrder(orderId: string, idempotencyKey: string, actor: string): Promise<void> {
    const numeric = orderIdNumber(orderId);
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.TradeCommandService/CancelOrder',
      Buffer.concat([
        stringField(1, String(Date.now())), stringField(2, idempotencyKey),
        intField(3, numeric), intField(4, numeric), intField(5, numeric), intField(6, 1n),
      ]),
      { 'idempotency-key': idempotencyKey },
    ));
    TradeManagerGrpcClient.ensureAccepted(fields, '交易管理器拒绝撤单');
  }

  async cancelBatch(orderIds: string[], idempotencyKey: string, actor: string): Promise<{ cancelled: number }> {
    let cancelled = 0;
    for (const orderId of orderIds) {
      await this.cancelOrder(orderId, `${idempotencyKey}:${orderId}`, actor);
      cancelled += 1;
    }
    return { cancelled };
  }

  async createParent(input: CreateParentRequest, idempotencyKey: string, actor: string): Promise<Pick<ParentOrder, 'parentId'>> {
    const startNs = clockNs(input.startTime);
    const endNs = clockNs(input.endTime);
    if (endNs <= startNs) throw new ApiError(10001, '母单结束时间必须晚于开始时间');
    const algo = input.benchmark === 'VWAP' ? 2n : 1n;
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.TradeCommandService/CreateParent',
      Buffer.concat([
        stringField(1, String(Date.now())), stringField(2, idempotencyKey),
        intField(3, accountNumber(input.acctId)), intField(4, 0n), stringField(5, input.code),
        intField(6, input.side === 'sell' ? 2n : 1n), intField(7, BigInt(input.targetQty)),
        intField(8, algo), intField(9, startNs), intField(10, endNs), intField(11, priceE4(input.priceLimit)),
      ]),
      { 'idempotency-key': idempotencyKey },
    ));
    TradeManagerGrpcClient.ensureAccepted(fields, '交易管理器拒绝母单');
    const parentId = fieldBigInt(fields, 3);
    if (parentId <= 0n) throw new ApiError(50200, '交易管理器返回了无效母单号', 502);
    return { parentId: `P-${parentId.toString()}` };
  }

  async parentAction(parentId: string, action: ParentAction, params: Record<string, unknown> | undefined,
    idempotencyKey: string, actor: string): Promise<void> {
    const actionCode: Record<ParentAction, bigint> = { start: 2n, pause: 3n, resume: 4n, stop: 5n, amend: 6n };
    const fields = decodeMessage(await this.unary(
      '/lumin.trading.v1.TradeCommandService/ParentAction',
      Buffer.concat([
        stringField(1, String(Date.now())), stringField(2, idempotencyKey), intField(3, parentIdNumber(parentId)),
        intField(4, actionCode[action]), intField(5, BigInt(Number(params?.remainingQty ?? 0))),
        intField(6, priceE4(String(params?.priceLimit ?? ''))),
      ]),
      { 'idempotency-key': idempotencyKey },
    ));
    TradeManagerGrpcClient.ensureAccepted(fields, '交易管理器拒绝母单动作');
  }
}
