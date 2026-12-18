import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { createServer } from '../src/server.ts';
import { publish, signingKey, tabletKey } from '../src/updates.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-up-'));
const source = path.join(dir, 'build');
const app = createServer(loadConfig(dir));
let base = '';

before(async () => {
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
});
after(async () => {
  await app.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const get = (url: string, headers: Record<string, string> = {}) => fetch(base + url, { headers });
const build = (text: string, version: number) => {
  fs.rmSync(source, { recursive: true, force: true });
  fs.mkdirSync(path.join(source, 'sub'), { recursive: true });
  fs.writeFileSync(path.join(source, 'sub', 'program'), text);
  return publish(dir, 'tablet', source, version);
};

test('a tablet with the key gets a signed manifest and its files', async () => {
  const [file] = build('one', 7).files;
  const key = { 'x-update-key': tabletKey(dir) };
  const text = await (await get('/update/v1/tablet/manifest', key)).text();
  const at = text.lastIndexOf('signature ');
  const publicKey = crypto.createPublicKey({ format: 'jwk',
    key: { kty: 'OKP', crv: 'Ed25519', x: Buffer.from(signingKey(dir).publicKey, 'hex').toString('base64url') } });
  assert.ok(crypto.verify(null, Buffer.from(text.slice(0, at)), publicKey, Buffer.from(text.slice(at + 10).trim(), 'hex')));
  assert.match(text, /^kind tablet\nversion 7\nfile [0-9a-f]{64} 3 sub\/program\n/);
  assert.equal(await (await get(`/update/v1/tablet/${file.sha256}`, key)).text(), 'one');
});

test('nobody else gets builds, and only listed files', async () => {
  const [old] = build('two', 8).files;
  build('three', 9);
  const key = { 'x-update-key': tabletKey(dir) };
  assert.equal((await get('/update/v1/tablet/manifest')).status, 401);
  assert.equal((await get('/update/v1/tablet/manifest', { 'x-update-key': 'wrong' })).status, 401);
  assert.equal((await get('/update/v1/app/manifest', key)).status, 401); // the key is for the tablet only
  assert.equal((await get(`/update/v1/tablet/${old.sha256}`, key)).status, 404);
});
