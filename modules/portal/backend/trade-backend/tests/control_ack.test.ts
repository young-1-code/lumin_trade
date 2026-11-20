import { describe, expect, test } from 'vitest';
import { Ledger } from '../src/domain/ledger.js';
import { decodeGatewayReport } from '../src/gateway/tradeGatewayReports.js';
import type { GatewayControlAck, GatewayParentState } from '../src/domain/types.js';

const parentInput = {
  name: 'CtrlAck 测试母单',
  acctId: 'A1001' as const,
  bizType: 'spot' as const,
  code: '600519',
  side: 'buy' as const,
  targetQty: 1_000,
  benchmark: 'TWAP' as const,
  startTime: '09:30',
  endTime: '14:30',
  priceLimit: '1700.00',
};

function varint(value: bigint): Buffer {
  let current = value;
  const bytes: number[] = [];
  do {
    let next = Number(current & 0x7fn);
    current >>= 7n;
    if (current !== 0n) next |= 0x80;
    bytes.push(next);
  } while (current !== 0n);
  return Buffer.from(bytes);
}

function field(number: number, value: bigint): Buffer {
  return Buffer.concat([varint(BigInt(number << 3)), varint(value)]);
}

describe('parent control acknowledgement projection', () => {
  test('decodes the T0 direction field from ReportEvent', () => {
    const message = Buffer.concat([
      field(4, 77n),
      field(18, 5n),
      field(32, 2n),
      field(46, (1n << 64n) - 1n),
    ]);
    expect(decodeGatewayReport(message)).toMatchObject({
      eventKind: 't0_event', parentId: '77', event: 2, direction: -1,
    });
  });

  test('decodes ReportEvent event_kind=4 with control fields', () => {
    const message = Buffer.concat([
      field(4, 77n),
      field(18, 4n),
      field(29, 123n),
      field(30, 0n),
      field(31, 40003n),
    ]);
    expect(decodeGatewayReport(message)).toEqual({
      eventKind: 'control_ack',
      parentId: '77',
      ctrlId: '123',
      accepted: false,
      errorCode: 40003,
    });
  });

  test('rolls back a rejected action and ignores a duplicate acknowledgement', () => {
    const events: unknown[] = [];
    const ledger = new Ledger((event) => events.push(event));
    const parent = ledger.createParent(parentInput, 'trader01', 'P-77');
    expect(ledger.parentAction(parent.parentId, 'start', undefined, 'trader01')).toMatchObject({
      status: 'RUNNING',
      controlPending: true,
    });
    const rejected: GatewayControlAck = {
      eventKind: 'control_ack', parentId: '77', ctrlId: '9', accepted: false, errorCode: 40003,
    };
    expect(ledger.ingestGatewayReport(rejected)).toMatchObject({
      status: 'PENDING', controlPending: false, controlErrorCode: 40003,
    });
    const eventCount = events.length;
    expect(ledger.ingestGatewayReport(rejected)).toMatchObject({
      status: 'PENDING', controlPending: false, controlErrorCode: 40003,
    });
    expect(events).toHaveLength(eventCount);
  });

  test('drops an older CtrlAck that arrives after a newer acknowledgement', () => {
    const ledger = new Ledger();
    const parent = ledger.createParent(parentInput, 'trader01', 'P-101');
    ledger.parentAction(parent.parentId, 'start', undefined, 'trader01');
    expect(ledger.ingestGatewayReport({
      eventKind: 'control_ack', parentId: '101', ctrlId: '2', accepted: true,
    })).toMatchObject({ status: 'RUNNING', controlPending: false });

    // A newer pause request is pending. A delayed rejection for ctrl_id=1
    // must not clear that pending state or overwrite the current status.
    ledger.parentAction(parent.parentId, 'pause', undefined, 'trader01');
    expect(ledger.ingestGatewayReport({
      eventKind: 'control_ack', parentId: '101', ctrlId: '1', accepted: false, errorCode: 40003,
    })).toMatchObject({ status: 'PAUSED', controlPending: true });
    expect(ledger.ingestGatewayReport({
      eventKind: 'control_ack', parentId: '101', ctrlId: '3', accepted: false, errorCode: 40003,
    })).toMatchObject({ status: 'RUNNING', controlPending: false, controlErrorCode: 40003 });
  });

  test('replays a create CtrlAck that arrived before the local parent row', () => {
    const ledger = new Ledger();
    const accepted: GatewayControlAck = {
      eventKind: 'control_ack', parentId: '99', ctrlId: '10', accepted: true,
    };
    expect(ledger.ingestGatewayReport(accepted)).toBeNull();
    const created = ledger.createParent(parentInput, 'trader01', 'P-99');
    expect(ledger.markParentControlPending(created.parentId)).toMatchObject({
      parentId: 'P-99', status: 'PENDING', controlPending: false,
    });
  });

  test('restores amend fields when the gateway RPC fails before CtrlAck', () => {
    const ledger = new Ledger();
    const created = ledger.createParent(parentInput, 'trader01', 'P-100');
    ledger.parentAction(created.parentId, 'start', undefined, 'trader01');
    const beforeAmend = ledger.getParent(created.parentId).parent;
    ledger.parentAction(created.parentId, 'amend', { remainingQty: 200, priceLimit: '18000000' }, 'trader01');
    expect(ledger.getParent(created.parentId).parent).toMatchObject({ targetQty: 200, controlPending: true });
    expect(ledger.rollbackParentControl(created.parentId)).toMatchObject({
      status: beforeAmend.status,
      targetQty: beforeAmend.targetQty,
      signalParams: beforeAmend.signalParams,
      controlPending: false,
    });
  });

  test('does not let an older parent state regress a newer projection', () => {
    const ledger = new Ledger();
    const parent = ledger.createParent(parentInput, 'trader01', 'P-88');
    const newer: GatewayParentState = {
      eventKind: 'parent_state', parentId: '88', state: 1, filledQty: 0, tsNs: '2000000000',
    };
    const older: GatewayParentState = {
      eventKind: 'parent_state', parentId: '88', state: 0, filledQty: 0, tsNs: '1000000000',
    };
    expect(ledger.ingestGatewayReport(newer)).toMatchObject({ parentId: parent.parentId, status: 'RUNNING' });
    expect(ledger.ingestGatewayReport(older)).toMatchObject({ parentId: parent.parentId, status: 'RUNNING' });
  });
});
