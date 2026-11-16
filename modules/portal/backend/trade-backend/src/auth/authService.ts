import { randomBytes } from 'node:crypto';
import { ACCOUNTS } from '../domain/seed.js';
import { ApiError, type Account } from '../domain/types.js';

export interface Session {
  userId: string;
  name: string;
  roles: string[];
  accounts: Account[];
}

interface Issued {
  session: Session;
  /** WS token 短时效，且一个连接用完即失效。 */
  wsExpiresAt: number;
}

const SESSION_TTL_MS = 8 * 60 * 60 * 1000;
const WS_TTL_MS = 10 * 60 * 1000;

/** 演示账号。密码与 6 位动态码都校验，生产环境换成密码哈希与 TOTP 校验。 */
const DEMO_USER = { username: 'trader01', password: 'lumin-trade' };

export class AuthService {
  private readonly sessions = new Map<string, { session: Session; expiresAt: number }>();
  private readonly wsTokens = new Map<string, Issued>();

  login(input: { username?: string; password?: string; totp?: string }): {
    token: string;
    wsToken: string;
    user: { userId: string; name: string; roles: string[] };
    accounts: Account[];
  } {
    if (!input.username || !input.password) {
      throw new ApiError(10001, '账号或密码不能为空');
    }
    if (!/^\d{6}$/.test(input.totp ?? '')) {
      throw new ApiError(10001, '动态验证码应为 6 位数字');
    }
    if (input.username !== DEMO_USER.username || input.password !== DEMO_USER.password) {
      throw new ApiError(40001, '账号或密码错误', 401);
    }
    const session: Session = {
      userId: 'U-TRADER',
      name: input.username,
      roles: ['trader'],
      accounts: ACCOUNTS.map((item) => ({ ...item })),
    };
    const token = randomBytes(24).toString('hex');
    this.sessions.set(token, { session, expiresAt: Date.now() + SESSION_TTL_MS });
    return { token, wsToken: this.issueWsToken(session), user: session, accounts: session.accounts };
  }

  /** 重连时换发新的 WS token，旧的立即失效。 */
  refreshWsToken(token: string): string {
    return this.issueWsToken(this.require(token));
  }

  logout(token: string | null): void {
    if (token) {
      this.sessions.delete(token);
    }
  }

  require(token: string | null): Session {
    if (!token) {
      throw new ApiError(40002, '未登录', 401);
    }
    const found = this.sessions.get(token);
    if (!found || found.expiresAt < Date.now()) {
      this.sessions.delete(token ?? '');
      throw new ApiError(40002, '会话已失效', 401);
    }
    return found.session;
  }

  /**
   * 消费一个 WS token：校验时效后立即删除，保证单连接有效。
   * 返回其所属会话，供订阅鉴权使用。
   */
  consumeWsToken(wsToken: string): Session {
    const found = this.wsTokens.get(wsToken);
    this.wsTokens.delete(wsToken);
    if (!found || found.wsExpiresAt < Date.now()) {
      throw new ApiError(40002, 'WS token 无效或已过期', 401);
    }
    return found.session;
  }

  private issueWsToken(session: Session): string {
    const wsToken = randomBytes(24).toString('hex');
    this.wsTokens.set(wsToken, { session, wsExpiresAt: Date.now() + WS_TTL_MS });
    return wsToken;
  }
}

/** 从 `Authorization: Bearer <token>` 取出会话 token。 */
export function bearerToken(header: string | undefined): string | null {
  if (!header) {
    return null;
  }
  const match = /^Bearer\s+(\S+)$/.exec(header);
  return match ? match[1] : null;
}
