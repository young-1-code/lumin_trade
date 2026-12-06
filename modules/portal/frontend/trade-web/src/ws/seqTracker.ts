import type { Envelope } from '../shared/types';

export type AcceptResult = 'ok' | 'duplicate' | 'gap';

/**
 * 按 topic 维护连接内序号：
 * - seq <= lastSeq：回放交叠，丢弃；
 * - seq === lastSeq + 1：正常推进；
 * - seq > lastSeq + 1：空洞，不推进 lastSeq，由调用方触发 resync；
 * - snapshot：服务端全量快照，无条件重置该 topic 的游标。
 */
export class SeqTracker {
  private readonly lastSeqByTopic = new Map<string, number>();

  accept(envelope: Envelope): AcceptResult {
    // K-line reconnect/resync supplies an authoritative snapshot, including
    // after BFF restart when the transport sequence may start over.
    if (envelope.type === 'bar.snapshot' && envelope.topic.startsWith('kline:')) {
      this.lastSeqByTopic.set(envelope.topic, envelope.seq);
      return 'ok';
    }
    const last = this.lastSeqByTopic.get(envelope.topic) ?? 0;
    if (envelope.seq <= last) {
      return 'duplicate';
    }
    if (envelope.type === 'snapshot') {
      this.lastSeqByTopic.set(envelope.topic, envelope.seq);
      return 'ok';
    }
    if (last !== 0 && envelope.seq !== last + 1) {
      return 'gap';
    }
    this.lastSeqByTopic.set(envelope.topic, envelope.seq);
    return 'ok';
  }

  lastSeq(topic: string): number {
    return this.lastSeqByTopic.get(topic) ?? 0;
  }

  reset(topic?: string, seq = 0): void {
    if (topic === undefined) {
      this.lastSeqByTopic.clear();
      return;
    }
    this.lastSeqByTopic.set(topic, seq);
  }
}
