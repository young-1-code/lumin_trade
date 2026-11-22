import http2 from 'node:http2';
import { readFileSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { once } from 'node:events';
import { afterEach, describe, expect, test, vi } from 'vitest';
import { GrpcTransport } from '../src/gateway/grpcTransport.js';
import { TradeManagerGrpcClient } from '../src/gateway/tradeManagerGrpc.js';
import { TradeHistoryGrpcClient } from '../src/gateway/tradeHistoryGrpc.js';
import { TradeGatewayReportStream } from '../src/gateway/tradeGatewayReports.js';

const certFile = fileURLToPath(new URL('../../../../comm_base/tomlplusplus/tests/fixtures/tls/test-cert.pem', import.meta.url));
const keyFile = fileURLToPath(new URL('../../../../comm_base/tomlplusplus/tests/fixtures/tls/test-key.pem', import.meta.url));
const cert = readFileSync(certFile);
const key = readFileSync(keyFile);

function grpcFrame(payload: number[]): Buffer {
  const header = Buffer.alloc(5);
  header.writeUInt32BE(payload.length, 1);
  return Buffer.concat([header, Buffer.from(payload)]);
}

describe('gRPC transport security', () => {
  afterEach(() => vi.useRealTimers());

  test('rejects remote plaintext, incomplete mTLS and ignored TLS credentials', () => {
    expect(() => new GrpcTransport('http://trades.example:5000')).toThrow('requires https://');
    expect(() => new GrpcTransport('https://localhost:5000', { certFile })).toThrow('requires both');
    expect(() => new GrpcTransport('localhost:5000', { caFile: certFile })).toThrow('require an https://');
    expect(() => new GrpcTransport('https://localhost:5000/path')).toThrow('only a host and port');
    expect(() => new GrpcTransport('https://user:pass@localhost:5000')).toThrow('only a host and port');
    expect(new GrpcTransport('[::1]:5000').origin).toBe('http://[::1]:5000');
  });

  test('uses verified mTLS for commands, history and the report stream', async () => {
    const server = http2.createSecureServer({ cert, key, ca: cert, requestCert: true, rejectUnauthorized: true });
    const sessions = new Set<http2.ServerHttp2Session>();
    server.on('session', (session) => { sessions.add(session); session.on('close', () => sessions.delete(session)); });
    const seen: string[] = [];
    server.on('stream', (stream, headers) => {
      seen.push(String(headers[':path']));
      expect(headers['x-lumin-service-token']).toBe('test-service');
      stream.respond({ ':status': 200, 'content-type': 'application/grpc' }, { waitForTrailers: true });
      stream.on('wantTrailers', () => stream.sendTrailers({ 'grpc-status': '0' }));
      if (String(headers[':path']).endsWith('/PlaceOrder')) {
        // ack.order_id=42, ack.state=PERSISTED
        stream.end(grpcFrame([16, 42, 50, 9, ...Buffer.from('PERSISTED')]));
      } else if (String(headers[':path']).endsWith('/Subscribe')) {
        // Execution report with report_seq=1, client_order_id=42, cl_ord_id=42.
        stream.end(grpcFrame([8, 1, 16, 42, 24, 42, 64, 1]));
      } else stream.end();
    });
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const address = server.address();
    if (!address || typeof address === 'string') throw new Error('missing server port');
    const origin = `https://localhost:${address.port}`;
    const credentials = { caFile: certFile, certFile, keyFile };
    const reports = new TradeGatewayReportStream(origin, 1000, 'test-service', credentials, () => {});
    try {
      const command = new TradeManagerGrpcClient(origin, 'test-service', credentials);
      const order = await command.placeOrder({
        acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit', price: '10000', quantity: 100,
      }, 'test', 'trader');
      expect(order.orderId).toBe('GW-42');
      const history = new TradeHistoryGrpcClient(origin, 'test-service', credentials);
      expect(await history.snapshot(['A1001'])).toEqual({ orders: [], fills: [], parents: [] });
      await new Promise<void>((resolve, reject) => {
        const timeout = setTimeout(() => reject(new Error('report did not arrive')), 2000);
        reports.start((report) => {
          expect('reportSeq' in report && report.reportSeq).toBe('1');
          clearTimeout(timeout);
          reports.stop();
          resolve();
        });
      });
      expect(seen).toHaveLength(4);
      const untrusted = new TradeHistoryGrpcClient(origin);
      await expect(untrusted.snapshot(['A1001'])).rejects.toThrow();
    } finally {
      reports.stop();
      for (const session of sessions) session.destroy();
      await new Promise<void>((resolve) => server.close(() => resolve()));
    }
  });

  test('reports gRPC auth trailers and backs off reconnect attempts', async () => {
    const server = http2.createServer();
    const sessions = new Set<http2.ServerHttp2Session>();
    server.on('session', (session) => { sessions.add(session); session.on('close', () => sessions.delete(session)); });
    let attempts = 0;
    server.on('stream', (stream) => {
      ++attempts;
      stream.respond({ ':status': 200, 'content-type': 'application/grpc', 'grpc-status': '16', 'grpc-message': 'service%20token%20required' });
      stream.end();
    });
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const address = server.address();
    if (!address || typeof address === 'string') throw new Error('missing server port');
    const errors: string[] = [];
    const reports = new TradeGatewayReportStream(`127.0.0.1:${address.port}`, 20, '', {}, (message) => errors.push(message));
    try {
      reports.start(() => {});
      await vi.waitFor(() => expect(attempts).toBeGreaterThanOrEqual(3), { interval: 5, timeout: 1000 });
      expect(errors).toEqual(['query_gateway gRPC status 16: service token required']);
      // Delays after three refusals are 20, 40 and 80ms. A fixed 20ms loop
      // would already have made another connection in this window.
      const current = attempts;
      await new Promise((resolve) => setTimeout(resolve, 40));
      expect(attempts).toBe(current);
    } finally {
      reports.stop();
      for (const session of sessions) session.destroy();
      await new Promise<void>((resolve) => server.close(() => resolve()));
    }
  });

  test('surfaces status16 returned in initial gRPC headers', async () => {
    const server = http2.createServer();
    server.on('stream', (stream) => {
      stream.respond({ ':status': 200, 'content-type': 'application/grpc', 'grpc-status': '16', 'grpc-message': 'service%20token%20required' });
      stream.end();
    });
    server.listen(0, '127.0.0.1');
    await once(server, 'listening');
    const address = server.address();
    if (!address || typeof address === 'string') throw new Error('missing server port');
    try {
      const client = new TradeManagerGrpcClient(`127.0.0.1:${address.port}`);
      await expect(client.placeOrder({
        acctId: 'A1001', bizType: 'spot', code: '600519', side: 'buy', orderType: 'limit', price: '10000', quantity: 1,
      }, 'unauthorized', 'trader')).rejects.toThrow('service token required');
      const history = new TradeHistoryGrpcClient(`127.0.0.1:${address.port}`);
      await expect(history.snapshot(['A1001'])).rejects.toThrow('service token required');
    } finally {
      await new Promise<void>((resolve) => server.close(() => resolve()));
    }
  });
});
