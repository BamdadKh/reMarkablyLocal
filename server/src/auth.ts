// Pairing and tokens. The server is reachable from the internet, so nothing here trusts a client:
// new devices need a code made or approved on the server machine, and every token is signed and revocable.
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import type { DatabaseSync } from 'node:sqlite';
import type { Config } from './config.ts';

const CODE_TTL = 10 * 60;
const USER_TTL = 3 * 3600;
const LETTERS = 'abcdefghijklmnopqrstuvwxyz';

const now = () => Math.floor(Date.now() / 1000);
const b64 = (data: Buffer | string) => Buffer.from(data).toString('base64url');
const digest = (s: string) => crypto.createHash('sha256').update(s).digest('hex');
const randomCode = () => Array.from({ length: 8 }, () => LETTERS[crypto.randomInt(LETTERS.length)]).join('');
const normalise = (code: string) => code.toLowerCase().replace(/[^a-z]/g, '');

export interface Claims { typ: 'device' | 'user'; 'device-id': string; exp?: number; [key: string]: unknown }

export class Auth {
  private db: DatabaseSync;
  private config: Config;
  private secret: Buffer;

  constructor(db: DatabaseSync, config: Config) {
    this.db = db;
    this.config = config;
    const file = path.join(config.dataDir, 'secret');
    if (!fs.existsSync(file)) fs.writeFileSync(file, crypto.randomBytes(32), { mode: 0o600 });
    this.secret = fs.readFileSync(file);
    db.exec(`
      CREATE TABLE IF NOT EXISTS devices (id TEXT PRIMARY KEY, description TEXT, paired TEXT, revoked INTEGER DEFAULT 0);
      CREATE TABLE IF NOT EXISTS codes (code TEXT PRIMARY KEY, expires INTEGER);
      CREATE TABLE IF NOT EXISTS oauth (device_code TEXT PRIMARY KEY, user_code TEXT UNIQUE, device_id TEXT,
        expires INTEGER, approved INTEGER DEFAULT 0);
      CREATE TABLE IF NOT EXISTS refresh (token TEXT PRIMARY KEY, device_id TEXT);
    `);
  }

  private hmac(text: string) { return crypto.createHmac('sha256', this.secret).update(text).digest(); }

  private sign(payload: object) {
    const body = `${b64(JSON.stringify({ alg: 'HS256', typ: 'JWT' }))}.${b64(JSON.stringify(payload))}`;
    return `${body}.${b64(this.hmac(body))}`;
  }

  /** Claims of a token this server signed, that has not expired and whose device is still paired. */
  verify(token: string, typ: Claims['typ']): Claims | null {
    const parts = token.split('.');
    if (parts.length !== 3) return null;
    const expected = this.hmac(`${parts[0]}.${parts[1]}`);
    const given = Buffer.from(parts[2], 'base64url');
    if (given.length !== expected.length || !crypto.timingSafeEqual(given, expected)) return null;
    const claims: Claims = JSON.parse(Buffer.from(parts[1], 'base64url').toString('utf8'));
    if (claims.typ !== typ || (claims.exp !== undefined && claims.exp < now())) return null;
    return this.active(claims['device-id']) ? claims : null;
  }

  private active(deviceId: string) {
    const row = this.db.prepare('SELECT revoked FROM devices WHERE id = ?').get(deviceId);
    return !!row && !row.revoked;
  }

  private register(deviceId: string, description: string) {
    this.db.prepare(`INSERT INTO devices (id, description, paired, revoked) VALUES (?, ?, ?, 0)
      ON CONFLICT(id) DO UPDATE SET description = excluded.description, paired = excluded.paired, revoked = 0`)
      .run(deviceId, description, new Date().toISOString());
  }

  devices() { return this.db.prepare('SELECT id, description, paired, revoked FROM devices').all(); }

  revoke(deviceId: string) {
    this.db.prepare('DELETE FROM refresh WHERE device_id = ?').run(deviceId);
    return Number(this.db.prepare('UPDATE devices SET revoked = 1 WHERE id = ?').run(deviceId).changes) > 0;
  }

  // ---- one-time codes (desktop app) ----

  newCode() {
    const code = randomCode();
    this.db.prepare('INSERT INTO codes (code, expires) VALUES (?, ?)').run(code, now() + CODE_TTL);
    return code;
  }

  pair(code: string, deviceId: string, description: string): string | null {
    this.db.prepare('DELETE FROM codes WHERE expires < ?').run(now());
    if (Number(this.db.prepare('DELETE FROM codes WHERE code = ?').run(normalise(code)).changes) !== 1) return null;
    this.register(deviceId, description);
    return this.sign({ typ: 'device', 'device-id': deviceId, 'device-desc': description, iat: now() });
  }

  userToken(deviceId: string) {
    const { account, tectonic } = this.config;
    const created = '2020-01-01T00:00:00Z';
    return this.sign({
      typ: 'user',
      sub: account.id,
      'device-id': deviceId,
      tectonic,
      level: 'connect',
      scopes: 'sync:tortoise screenshare hwcmail',
      'auth0-profile': {
        UserID: account.id, Email: account.email, Name: account.name, Nickname: account.name,
        EmailVerified: true, CreatedAt: created,
      },
      email: account.email,
      email_verified: true,
      name: account.name,
      'https://auth.remarkable.com/tectonic': tectonic,
      'https://auth.remarkable.com/subscription': 'connect',
      'https://auth.remarkable.com/created_at': created,
      iat: now(),
      exp: now() + USER_TTL,
    });
  }

  // ---- OAuth device authorization grant (tablet) ----

  startDeviceFlow(deviceId: string) {
    this.db.prepare('DELETE FROM oauth WHERE expires < ?').run(now());
    // bounded, because this call needs no credentials
    if (Number(this.db.prepare('SELECT COUNT(*) AS n FROM oauth').get()!.n) >= 20) return null;
    const deviceCode = crypto.randomBytes(32).toString('base64url');
    const userCode = randomCode();
    this.db.prepare('INSERT INTO oauth (device_code, user_code, device_id, expires) VALUES (?, ?, ?, ?)')
      .run(deviceCode, userCode, deviceId, now() + CODE_TTL);
    const uri = `https://${this.config.publicHost}/pair`;
    return {
      device_code: deviceCode, user_code: userCode.toUpperCase(), verification_uri: uri,
      verification_uri_complete: `${uri}?code=${userCode.toUpperCase()}`, expires_in: CODE_TTL, interval: 5,
    };
  }

  /** Run on the server machine only: lets in the device that shows this code. */
  approve(userCode: string) {
    return Number(this.db.prepare('UPDATE oauth SET approved = 1 WHERE user_code = ? AND expires >= ?')
      .run(normalise(userCode), now()).changes) === 1;
  }

  private tokenSet(deviceId: string, refreshToken: string) {
    const access = this.userToken(deviceId);
    return {
      access_token: access, id_token: access, refresh_token: refreshToken, token_type: 'Bearer',
      expires_in: USER_TTL, scope: 'openid profile email offline_access',
    };
  }

  exchangeDeviceCode(deviceCode: string) {
    const row = this.db.prepare('SELECT device_id, expires, approved FROM oauth WHERE device_code = ?').get(deviceCode);
    if (!row || Number(row.expires) < now()) return { error: 'expired_token' };
    if (!row.approved) return { error: 'authorization_pending' };
    this.db.prepare('DELETE FROM oauth WHERE device_code = ?').run(deviceCode);
    const deviceId = String(row.device_id);
    this.register(deviceId, 'tablet');
    const refreshToken = crypto.randomBytes(32).toString('base64url');
    this.db.prepare('INSERT INTO refresh (token, device_id) VALUES (?, ?)').run(digest(refreshToken), deviceId);
    return this.tokenSet(deviceId, refreshToken);
  }

  refresh(refreshToken: string) {
    const row = this.db.prepare('SELECT device_id FROM refresh WHERE token = ?').get(digest(refreshToken));
    if (!row || !this.active(String(row.device_id))) return { error: 'invalid_grant' };
    return this.tokenSet(String(row.device_id), refreshToken);
  }

  revokeRefresh(refreshToken: string) {
    this.db.prepare('DELETE FROM refresh WHERE token = ?').run(digest(refreshToken));
  }
}

/** Slows guessing: at most `limit` failures per key in a ten minute window. */
export class FailureLimit {
  private failures = new Map<string, number[]>();
  private limit: number;
  constructor(limit: number) { this.limit = limit; }
  private recent(key: string) {
    const list = (this.failures.get(key) ?? []).filter((t) => t > now() - 600);
    this.failures.set(key, list);
    return list;
  }
  blocked(key: string) { return this.recent(key).length >= this.limit; }
  fail(key: string) { this.recent(key).push(now()); }
}
