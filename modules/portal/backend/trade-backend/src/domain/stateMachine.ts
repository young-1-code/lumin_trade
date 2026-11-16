import type { ParentAction, ParentStatus, T0Action, T0Status } from './types.js';

/** 与 trade-web `features/parent-order/stateMachine.ts` 同一张矩阵。 */
const PARENT_ACTIONS: Record<ParentStatus, ParentAction[]> = {
  PENDING: ['start', 'stop'],
  RUNNING: ['pause', 'stop', 'amend'],
  PAUSED: ['resume', 'stop', 'amend'],
  FINISHED: [],
};

export function canTransition(status: ParentStatus, action: ParentAction): boolean {
  return PARENT_ACTIONS[status].includes(action);
}

export function nextParentStatus(status: ParentStatus, action: ParentAction): ParentStatus {
  switch (action) {
    case 'start':
    case 'resume':
      return 'RUNNING';
    case 'pause':
      return 'PAUSED';
    case 'stop':
      return 'FINISHED';
    case 'amend':
      return status;
  }
}

const T0_ACTIONS: Record<T0Status, T0Action[]> = {
  LOADED: ['start', 'stop'],
  RUNNING: ['pause', 'stop'],
  PAUSED: ['resume', 'stop'],
  FINISHED: [],
};

export function canTransitionT0(status: T0Status, action: T0Action): boolean {
  return T0_ACTIONS[status].includes(action);
}

export function nextT0Status(_status: T0Status, action: T0Action): T0Status {
  switch (action) {
    case 'start':
    case 'resume':
      return 'RUNNING';
    case 'pause':
      return 'PAUSED';
    case 'stop':
      return 'FINISHED';
  }
}

/** 只有已报、部成还能撤；已成、已撤、废单都拒绝。 */
export function isCancellable(status: string): boolean {
  return status === 'submitted' || status === 'partial';
}
