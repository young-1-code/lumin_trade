import { beforeEach, describe, expect, test } from 'vitest';
import type { LoginResult } from '../shared/types';
import { useSessionStore } from './session';

const loginResult: LoginResult = {
  user: { userId: 'U1', name: 'trader01', roles: ['trader'] },
  token: 'token-1',
  wsToken: 'ws-1',
  accounts: [
    { acctId: 'A1001', name: '自营现货账户', type: 'cash' },
    { acctId: 'A1002', name: '两融信用账户', type: 'margin' },
    { acctId: 'A1003', name: '期货账户', type: 'future', bizType: 'future' },
  ],
};

describe('session store', () => {
  beforeEach(() => {
    sessionStorage.clear();
    useSessionStore.getState().logout();
    sessionStorage.clear();
  });

  test('login stores user, token and the first account', () => {
    useSessionStore.getState().login(loginResult);

    const state = useSessionStore.getState();
    expect(state.user?.name).toBe('trader01');
    expect(state.token).toBe('token-1');
    expect(state.acctId).toBe('A1001');
    expect(state.bizType).toBe('spot');
    expect(sessionStorage.getItem('lumin.session')).toContain('token-1');
  });

  test('logout clears state and the storage key', () => {
    useSessionStore.getState().login(loginResult);
    useSessionStore.getState().logout();

    const state = useSessionStore.getState();
    expect(state.token).toBeNull();
    expect(state.user).toBeNull();
    expect(state.acctId).toBeNull();
    expect(sessionStorage.getItem('lumin.session')).toBeNull();
  });

  test('setAcct and setBiz update the current selection', () => {
    useSessionStore.getState().login(loginResult);
    useSessionStore.getState().setAcct('A1002');
    useSessionStore.getState().setBiz('margin');

    expect(useSessionStore.getState().acctId).toBe('A1002');
    expect(useSessionStore.getState().bizType).toBe('margin');
  });

  test('selecting futures switches to the separate futures account', () => {
    useSessionStore.getState().login(loginResult);
    useSessionStore.getState().setBiz('future');

    expect(useSessionStore.getState().acctId).toBe('A1003');
    expect(useSessionStore.getState().bizType).toBe('future');
  });

  test('syncAccounts restores a newer account into a persisted session', () => {
    useSessionStore.getState().login({
      ...loginResult,
      accounts: [loginResult.accounts[0]],
    });
    useSessionStore.getState().syncAccounts([
      { acctId: 'A1003', name: '期货账户', type: 'future', bizType: 'future' },
    ]);
    useSessionStore.getState().setBiz('future');

    expect(useSessionStore.getState().acctId).toBe('A1003');
    expect(useSessionStore.getState().accounts).toHaveLength(2);
  });
});
