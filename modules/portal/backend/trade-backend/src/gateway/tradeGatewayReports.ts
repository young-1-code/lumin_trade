import http2 from 'node:http2';
import { GrpcTransport, type GrpcTlsOptions } from './grpcTransport.js';
import type {
  GatewayParentProgress,
  GatewayParentState,
  GatewayControlAck,
  GatewayReportEvent,
  GatewayReportType,
  GatewayT0Event,
  GatewayReservationEvent,
} from '../domain/types.js';

export interface GatewayReportSource {
  start(onReport: (report: GatewayReportEvent) => void): void;
  stop(): void;
}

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

function fieldTag(number: number, wireType: number): Buffer {
  return varint(BigInt((number << 3) | wireType));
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
      fields.set(number, value.value);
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

function bigintField(fields: Decoded, number: number): bigint {
  const value = fields.get(number);
  return typeof value === 'bigint' ? value : 0n;
}

// Protobuf `int64` uses a two's-complement varint. `readVarint` returns the
// unsigned wire value, so normalize signed fields before exposing them to the
// domain layer (prices and timestamps are normally positive, but rejects and
// test fixtures may exercise the full contract).
function signedBigintField(fields: Decoded, number: number): bigint {
  const value = bigintField(fields, number);
  return value >= (1n << 63n) ? value - (1n << 64n) : value;
}

function stringField(fields: Decoded, number: number): string {
  const value = fields.get(number);
  return typeof value === 'string' ? value : '';
}

function reportType(value: bigint): GatewayReportType {
  switch (Number(value)) {
    case 1: return 'ack';
    case 2: return 'fill';
    case 3: return 'cancelled';
    case 4: return 'cancel_rejected';
    case 5:
    case 6: return 'rejected';
    default: return 'rejected';
  }
}

function fixed(value: bigint): string | undefined {
  return value === 0n ? undefined : value.toString();
}

/** Decode ReportEvent fields 1..31 from trading.proto. */
export function decodeGatewayReport(message: Buffer): GatewayReportEvent {
  const fields = decodeMessage(message);
  const eventKind = Number(bigintField(fields, 18));
  const parentId = bigintField(fields, 4);
  if (eventKind === 2 && parentId !== 0n) {
    const event: GatewayParentState = {
      eventKind: 'parent_state',
      parentId: parentId.toString(),
      state: Number(bigintField(fields, 19)),
      termReason: Number(bigintField(fields, 20)),
      filledQty: Number(signedBigintField(fields, 21)),
      avgFillPrice: fixed(signedBigintField(fields, 22)),
      tsNs: fixed(signedBigintField(fields, 23)),
    };
    return event;
  }
  if (eventKind === 3 && parentId !== 0n) {
    const event: GatewayParentProgress = {
      eventKind: 'parent_progress',
      parentId: parentId.toString(),
      targetQty: Number(signedBigintField(fields, 24)),
      filledQty: Number(signedBigintField(fields, 25)),
      avgFillPrice: fixed(signedBigintField(fields, 26)),
      progressPpm: Number(bigintField(fields, 27)),
      tsNs: fixed(signedBigintField(fields, 28)),
    };
    return event;
  }
  if (eventKind === 4 && parentId !== 0n) {
    const errorCode = Number(bigintField(fields, 31));
    const event: GatewayControlAck = {
      eventKind: 'control_ack',
      parentId: parentId.toString(),
      ctrlId: bigintField(fields, 29).toString(),
      accepted: bigintField(fields, 30) !== 0n,
      tsNs: fixed(signedBigintField(fields, 23)),
    };
    if (errorCode > 0) event.errorCode = errorCode;
    return event;
  }
  if (eventKind === 5 && parentId !== 0n) {
    const event: GatewayT0Event = {
      eventKind: 't0_event',
      parentId: parentId.toString(),
      event: Number(bigintField(fields, 32)),
      signalId: stringField(fields, 33) || undefined,
      direction: Number(signedBigintField(fields, 46)),
      deviationQty: Number(signedBigintField(fields, 34)),
      carryQty: Number(signedBigintField(fields, 35)),
      confidencePpm: Number(bigintField(fields, 36)),
      armedMask: Number(bigintField(fields, 37)),
      tsNs: fixed(signedBigintField(fields, 38)),
    };
    const symbol = stringField(fields, 5);
    if (symbol) event.symbol = symbol;
    return event;
  }
  if (eventKind === 6 && parentId !== 0n) {
    const errorCode = Number(bigintField(fields, 43));
    const event: GatewayReservationEvent = {
      eventKind: 'reservation',
      parentId: parentId.toString(),
      kind: Number(bigintField(fields, 39)),
      event: Number(bigintField(fields, 40)),
      delta: Number(signedBigintField(fields, 41)),
      balance: Number(signedBigintField(fields, 42)),
      requestId: bigintField(fields, 44).toString(),
      tsNs: fixed(signedBigintField(fields, 45)),
    };
    if (errorCode > 0) event.errorCode = errorCode;
    return event;
  }
  const account = bigintField(fields, 6);
  const fillNo = bigintField(fields, 16);
  const price = signedBigintField(fields, 12);
  const quantity = signedBigintField(fields, 13);
  const filledQty = signedBigintField(fields, 14);
  const avgFillPrice = signedBigintField(fields, 15);
  const tsNs = signedBigintField(fields, 17);
  return {
    reportSeq: bigintField(fields, 1).toString(),
    clientOrderId: bigintField(fields, 2).toString(),
    clOrdId: bigintField(fields, 3).toString(),
    parentId: parentId === 0n ? undefined : parentId.toString(),
    reportType: reportType(bigintField(fields, 8)),
    symbol: stringField(fields, 5),
    acctId: account === 0n ? undefined : `A${account.toString()}`,
    side: bigintField(fields, 10) === 2n ? 'sell' : 'buy',
    errorCode: Number(bigintField(fields, 11)),
    price: fixed(price),
    qty: Number(quantity),
    filledQty: Number(filledQty),
    avgFillPrice: fixed(avgFillPrice),
    fillNo: fillNo === 0n ? undefined : fillNo.toString(),
    tsNs: tsNs === 0n ? undefined : tsNs.toString(),
  };
}

class GrpcFrameDecoder {
  private pending = Buffer.alloc(0);

  push(chunk: Buffer, onMessage: (message: Buffer) => void): void {
    this.pending = Buffer.concat([this.pending, chunk]);
    while (this.pending.length >= 5) {
      if (this.pending[0] !== 0) throw new Error('compressed gRPC reports are unsupported');
      const length = this.pending.readUInt32BE(1);
      if (this.pending.length < length + 5) return;
      onMessage(this.pending.subarray(5, length + 5));
      this.pending = this.pending.subarray(length + 5);
    }
  }
}

/** Dependency-free gRPC server-streaming client for query_gateway. */
export class TradeGatewayReportStream implements GatewayReportSource {
  private readonly transport: GrpcTransport;
  private readonly serviceToken: string;
  private stopped = true;
  private reconnectTimer: NodeJS.Timeout | undefined;
  private session: http2.ClientHttp2Session | undefined;
  private request: http2.ClientHttp2Stream | undefined;
  private onReport: ((report: GatewayReportEvent) => void) | undefined;

  private reconnectAttempts = 0;
  private lastFailure: string | undefined;

  constructor(address: string, private readonly reconnectMs = 500, serviceToken = '', tls: GrpcTlsOptions = {},
    private readonly onError: (message: string) => void = (message) => console.error(message)) {
    this.transport = new GrpcTransport(address, tls);
    this.serviceToken = serviceToken.trim();
  }

  start(onReport: (report: GatewayReportEvent) => void): void {
    this.onReport = onReport;
    this.stopped = false;
    this.reconnectAttempts = 0;
    this.connect();
  }

  stop(): void {
    this.stopped = true;
    if (this.reconnectTimer) clearTimeout(this.reconnectTimer);
    this.reconnectTimer = undefined;
    this.request?.close();
    this.session?.close();
    this.request = undefined;
    this.session = undefined;
  }

  private scheduleReconnect(): void {
    if (this.stopped || this.reconnectTimer) return;
    const delay = Math.min(30_000, Math.max(1, this.reconnectMs) * 2 ** Math.min(this.reconnectAttempts++, 10));
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = undefined;
      this.connect();
    }, delay);
    this.reconnectTimer.unref();
  }

  private connect(): void {
    if (this.stopped || this.session) return;
    const session = this.transport.connect();
    this.session = session;
    const request = session.request({
      ':method': 'POST',
      ':path': '/lumin.trading.v1.ReportStream/Subscribe',
      'content-type': 'application/grpc',
      te: 'trailers',
      'grpc-encoding': 'identity',
      ...(this.serviceToken ? { 'x-lumin-service-token': this.serviceToken } : {}),
    });
    this.request = request;
    const decoder = new GrpcFrameDecoder();
    let completed = false;
    let grpcStatus: string | undefined;
    let grpcMessage = '';
    const recordStatus = (headers: http2.IncomingHttpHeaders) => {
      if (headers['grpc-status'] !== undefined) grpcStatus = String(headers['grpc-status']);
      if (headers['grpc-message'] !== undefined) {
        const value = String(headers['grpc-message']);
        try { grpcMessage = decodeURIComponent(value); } catch { grpcMessage = value; }
      }
    };
    const closeAndRetry = (reason = 'query_gateway report stream closed') => {
      if (completed) return;
      completed = true;
      if (!this.stopped && reason !== this.lastFailure) {
        this.lastFailure = reason;
        this.onError(reason);
      }
      if (this.request === request) this.request = undefined;
      if (this.session === session) this.session = undefined;
      request.close();
      session.close();
      this.scheduleReconnect();
    };
    session.on('error', (error) => closeAndRetry(`query_gateway gRPC connection failed: ${error.message}`));
    session.on('close', () => closeAndRetry());
    request.on('response', (headers) => {
      recordStatus(headers);
      if (Number(headers[':status'] ?? 0) !== 200) closeAndRetry(`query_gateway HTTP status ${String(headers[':status'])}`);
    });
    request.on('trailers', recordStatus);
    request.on('data', (chunk: Buffer) => {
      try {
        decoder.push(Buffer.from(chunk), (message) => {
          const report = decodeGatewayReport(message);
          this.reconnectAttempts = 0;
          this.lastFailure = undefined;
          this.onReport?.(report);
        });
      } catch (error) {
        closeAndRetry(`query_gateway report decoding failed: ${String(error)}`);
      }
    });
    request.on('error', (error) => closeAndRetry(`query_gateway gRPC stream failed: ${error.message}`));
    request.on('end', () => closeAndRetry(
      grpcStatus !== undefined && grpcStatus !== '0'
        ? `query_gateway gRPC status ${grpcStatus}: ${grpcMessage || 'request rejected'}`
        : 'query_gateway report stream ended',
    ));
    const requestBody = Buffer.concat([fieldTag(1, 0), varint(0n)]);
    request.end(frame(requestBody));
  }
}
