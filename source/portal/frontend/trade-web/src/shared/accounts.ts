import type { Account, BizType } from './types';

/** The selected funding account is the source of truth for the order mode. */
export function accountBizType(account: Pick<Account, 'type' | 'bizType'> | null | undefined): BizType {
  if (account?.bizType) {
    return account.bizType;
  }
  if (account?.type === 'future') {
    return 'future';
  }
  return account?.type === 'margin' ? 'margin' : 'spot';
}
