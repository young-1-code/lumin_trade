/** 变更请求的幂等缓存。同一个 Idempotency-Key 在有效期内返回第一次的结果。 */
export class IdempotencyStore {
  private readonly seen = new Map<string, { at: number; body: unknown }>();

  constructor(private readonly ttlMs = 10 * 60 * 1000) {}

  /** 命中返回缓存的响应体，否则返回 null。 */
  get(key: string | undefined): unknown | null {
    if (!key) {
      return null;
    }
    const found = this.seen.get(key);
    if (!found) {
      return null;
    }
    if (Date.now() - found.at > this.ttlMs) {
      this.seen.delete(key);
      return null;
    }
    return found.body;
  }

  put(key: string | undefined, body: unknown): void {
    if (!key) {
      return;
    }
    this.seen.set(key, { at: Date.now(), body });
  }
}
