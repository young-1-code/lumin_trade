import http2 from 'node:http2';
import { readFileSync } from 'node:fs';

export interface GrpcTlsOptions {
  caFile?: string;
  certFile?: string;
  keyFile?: string;
}

/** Transport credentials are loaded once and never disable peer verification. */
export class GrpcTransport {
  readonly origin: string;
  private readonly tls: http2.SecureClientSessionOptions;

  constructor(address: string, tls: GrpcTlsOptions = {}) {
    const url = new URL(address.includes('://') ? address : `http://${address}`);
    if (url.protocol !== 'http:' && url.protocol !== 'https:') throw new Error('gRPC address must use http:// or https://');
    if (url.username || url.password || url.pathname !== '/' || url.search || url.hash) {
      throw new Error('gRPC address must contain only a host and port');
    }
    const host = url.hostname.replace(/^\[|\]$/g, '');
    if (url.protocol === 'http:' && !['localhost', '127.0.0.1', '::1'].includes(host)) {
      throw new Error('non-loopback gRPC requires https://; a service token alone does not encrypt traffic');
    }
    if (Boolean(tls.certFile) !== Boolean(tls.keyFile)) throw new Error('gRPC mTLS requires both certFile and keyFile');
    if (url.protocol !== 'https:' && (tls.caFile || tls.certFile || tls.keyFile)) {
      throw new Error('gRPC TLS credentials require an https:// address');
    }
    this.origin = url.origin;
    this.tls = {
      rejectUnauthorized: true,
      ...(tls.caFile ? { ca: readFileSync(tls.caFile) } : {}),
      ...(tls.certFile ? { cert: readFileSync(tls.certFile) } : {}),
      ...(tls.keyFile ? { key: readFileSync(tls.keyFile) } : {}),
    };
  }

  connect(): http2.ClientHttp2Session {
    return http2.connect(this.origin, this.tls);
  }
}
