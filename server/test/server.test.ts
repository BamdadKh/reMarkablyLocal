import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { crc32c, createServer } from '../src/server.ts';
import { buildIndex, sha256 } from '../src/storage.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-test-'));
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

const call = (method: string, url: string, token = '', body?: string | Buffer, headers = {}) =>
  fetch(base + url, {
    method, body: body as BodyInit | undefined,
    headers: { ...(token && { Authorization: `Bearer ${token}` }), ...headers },
  });

async function pairDesktop(id = 'desktop-1') {
  const code = app.auth.newCode();
  const device = await (await call('POST', '/token/json/2/device/new', '',
    JSON.stringify({ code, deviceID: id, deviceDesc: 'desktop-windows' }))).text();
  const user = await (await call('POST', '/token/json/2/user/new', device)).text();
  return { code, device, user };
}

describe('pairing', () => {
  test('a code works once, and tokens are not interchangeable', async () => {
    const { code, device, user } = await pairDesktop();
    const again = await call('POST', '/token/json/2/device/new', '',
      JSON.stringify({ code, deviceID: 'other', deviceDesc: 'x' }), { 'cf-connecting-ip': '1.1.1.1' });
    assert.equal(again.status, 400);
    assert.match(await again.text(), /one-time-code/i);
    assert.equal((await call('GET', '/sync/v4/root', device)).status, 401);
    assert.equal((await call('POST', '/token/json/2/user/new', user)).status, 401);
  });

  test('no token, or a tampered one, gets nothing', async () => {
    const { user } = await pairDesktop('desktop-2');
    const [header, payload, signature] = user.split('.');
    const claims = JSON.parse(Buffer.from(payload, 'base64url').toString());
    const forged = [header, Buffer.from(JSON.stringify({ ...claims, exp: claims.exp + 1 })).toString('base64url'), signature];
    for (const token of ['', 'nonsense', forged.join('.')])
      assert.equal((await call('GET', '/sync/v4/root', token)).status, 401);
    assert.equal((await call('PUT', `/sync/v3/files/${sha256('x')}`, '', 'x')).status, 401);
  });

  test('a revoked device is locked out at once', async () => {
    const { device, user } = await pairDesktop('desktop-3');
    app.auth.revoke('desktop-3');
    assert.equal((await call('GET', '/sync/v4/root', user)).status, 401);
    assert.equal((await call('POST', '/token/json/2/user/new', device)).status, 401);
  });

  test('guessing codes is rate limited', async () => {
    let status = 0;
    for (let i = 0; i < 7; i++)
      status = (await call('POST', '/token/json/2/device/new', '',
        JSON.stringify({ code: 'aaaaaaaa', deviceID: 'g' }), { 'cf-connecting-ip': '9.9.9.9' })).status;
    assert.equal(status, 429);
  });

  test('tablet flow: pending until approved on the server, then refresh', async () => {
    const form = (data: Record<string, string>) => new URLSearchParams(data).toString();
    const flow: any = await (await call('POST', '/token/oauth/device/code', '', form({ client_id: 'tablet-1' }))).json();
    const grant = form({ grant_type: 'urn:ietf:params:oauth:grant-type:device_code', device_code: flow.device_code });
    const pending: any = await (await call('POST', '/token/oauth/token', '', grant)).json();
    assert.equal(pending.error, 'authorization_pending');
    assert.ok(app.auth.approve(flow.user_code));
    const tokens: any = await (await call('POST', '/token/oauth/token', '', grant)).json();
    assert.equal((await call('GET', '/sync/v4/root', tokens.access_token)).status, 404);
    const refreshed: any = await (await call('POST', '/token/oauth/token', '',
      form({ grant_type: 'refresh_token', refresh_token: tokens.refresh_token }))).json();
    assert.ok(refreshed.access_token);
  });
});

describe('sync', () => {
  const file = Buffer.from('{"visibleName":"Note"}');
  const fileEntry = { hash: sha256(file), type: '0', name: 'abc.metadata', sub: 0, size: file.length };
  const doc = buildIndex([fileEntry], 3, 'abc');
  const root = buildIndex([{ hash: doc.hash, type: '80000000', name: 'abc', sub: 1, size: file.length }], 3, '.');
  const setRoot = (token: string, hash: string, generation: number) =>
    call('PUT', '/sync/v3/root', token, JSON.stringify({ hash, generation, broadcast: true }));

  test('upload, publish, notify the other device, refuse stale and incomplete roots', async () => {
    const one = (await pairDesktop('sync-1')).user;
    const two = (await pairDesktop('sync-2')).user;

    const socket = new WebSocket(`${base.replace('http', 'ws')}/notifications/ws/json/1`,
      { headers: { Authorization: `Bearer ${two}` } } as any);
    await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
    const message = new Promise<any>((resolve) => { socket.onmessage = (e) => resolve(JSON.parse(String(e.data))); });

    assert.equal((await call('PUT', `/sync/v3/files/${root.hash}`, one, root.data)).status, 200);
    assert.equal((await setRoot(one, root.hash, 0)).status, 400, 'documents missing');

    assert.equal((await call('PUT', `/sync/v3/files/${fileEntry.hash}`, one, 'wrong')).status, 400);
    assert.equal((await call('PUT', `/sync/v3/files/${fileEntry.hash}`, one, file)).status, 200);
    assert.equal((await call('PUT', `/sync/v3/files/${doc.hash}`, one, doc.data)).status, 200);
    const published: any = await (await setRoot(one, root.hash, 0)).json();
    assert.ok(published.generation > 1e15);
    assert.equal((await message).message.attributes.event, 'SyncComplete');
    assert.equal((await setRoot(two, root.hash, 0)).status, 412, 'stale generation');

    const rootReply = await call('GET', '/sync/v4/root', two);
    // the tablet refuses a sync reply without a checksum of its body
    const rootBody = Buffer.from(await rootReply.arrayBuffer());
    assert.equal(rootReply.headers.get('x-goog-hash'), `crc32c=${crc32c(rootBody)}`);
    const current: any = JSON.parse(rootBody.toString());
    assert.deepEqual(current, { hash: root.hash, generation: published.generation, schemaVersion: 3 });
    const download = await call('GET', `/sync/v3/files/${fileEntry.hash}`, two);
    assert.equal(Buffer.from(await download.arrayBuffer()).toString(), file.toString());
    socket.close();
  });

  test('a document can be listed and brought back over HTTP', async () => {
    const token = (await pairDesktop('sync-history')).user;
    const first = app.storage.root()!;
    const changed = Buffer.from('{"visibleName":"Renamed"}');
    const entry = { ...fileEntry, hash: sha256(changed), size: changed.length };
    const newDoc = buildIndex([entry], 3, 'abc');
    const newRoot = buildIndex([{ hash: newDoc.hash, type: '80000000', name: 'abc', sub: 1, size: changed.length }], 3, '.');
    for (const [hash, data] of [[entry.hash, changed], [newDoc.hash, newDoc.data], [newRoot.hash, newRoot.data]] as const)
      await call('PUT', `/sync/v3/files/${hash}`, token, data);
    assert.equal((await setRoot(token, newRoot.hash, first.generation)).status, 200);

    assert.equal((await call('GET', '/history/v1/documents/abc')).status, 401);
    const { versions }: any = await (await call('GET', '/history/v1/documents/abc', token)).json();
    assert.match(versions[0].changes, /renamed from "Note"/);
    const old: any = await (await call('GET', `/history/v1/documents/abc/${first.generation}`, token)).json();
    assert.deepEqual(old.files, [{ name: 'abc.metadata', hash: fileEntry.hash, size: file.length }]);
    assert.equal((await call('GET', `/history/v1/documents/abc/${first.generation}`)).status, 401);

    const restore = (body: object) => call('POST', '/history/v1/restore', token, JSON.stringify(body));
    assert.equal((await restore({ document: 'abc', generation: String(first.generation) })).status, 200);
    const root = app.storage.root()!;
    const [doc] = app.storage.entries(root.hash);
    const metadata = app.storage.entries(doc.hash)[0];
    assert.equal(JSON.parse(String(app.storage.get(metadata.hash))).visibleName, 'Note');
    assert.equal((await restore({ document: 'nope', generation: String(first.generation) })).status, 409);
  });

  test('an earlier state can be restored', async () => {
    const token = (await pairDesktop('sync-3')).user;
    const before = app.storage.root()!;
    const empty = buildIndex([], 3, '.');
    await call('PUT', `/sync/v3/files/${empty.hash}`, token, empty.data);
    assert.equal((await setRoot(token, empty.hash, before.generation)).status, 200);
    assert.equal(app.storage.restore(before.generation).hash, before.hash);
    assert.equal(app.storage.root()!.hash, before.hash);
  });
});
