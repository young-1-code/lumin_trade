import type { ParentAction, ParentStatus, T0Action, T0Status } from '../../shared/types';

const PARENT_ACTIONS: Record<ParentStatus, ParentAction[]> = {
  PENDING: ['start', 'stop'],
  RUNNING: ['pause', 'stop', 'amend'],
  PAUSED: ['resume', 'stop', 'amend'],
  FINISHED: [],
};

export function allowedActions(status: ParentStatus): ParentAction[] {
  return PARENT_ACTIONS[status] ?? [];
}

export function canTransition(status: ParentStatus, action: ParentAction): boolean {
  return allowedActions(status).includes(action);
}

export function nextParentStatus(status: ParentStatus, action: ParentAction): ParentStatus {
  switch (action) {
    case 'start':
      return 'RUNNING';
    case 'pause':
      return 'PAUSED';
    case 'resume':
      return 'RUNNING';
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

export function allowedT0Actions(status: T0Status): T0Action[] {
  return T0_ACTIONS[status] ?? [];
}

export function canTransitionT0(status: T0Status, action: T0Action): boolean {
  return allowedT0Actions(status).includes(action);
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
