import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { rollingSum } from '../src/gentree.ts';
import { createServer } from '../src/server.ts';
import { DOC_TYPE, buildIndex, sha256 } from '../src/storage.ts';

const DOC = '11111111-1111-4111-8111-111111111111';
const NEW = '22222222-2222-4222-8222-222222222222';
// which numbers the real client uses is unknown; the server must not care
const PUT = 7;
const REMOVE = 3;

async function start(settings: Record<string, unknown>) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-gentree-'));
  const app = createServer({ ...loadConfig(dir), ...settings });
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  const base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
  const post = async (url: string, token: string, body: string) =>
    (await fetch(base + url, { method: 'POST', body, headers: { Authorization: `Bearer ${token}` } })).text();
  const device = await post('/token/json/2/device/new', '',
    JSON.stringify({ code: app.auth.newCode(), deviceID: 'tablet', deviceDesc: 'x' }));
  const token = await post('/token/json/2/user/new', device, '');
  const call = async (method: string, url: string, body?: unknown) => {
    const res = await fetch(base + url, {
      method, headers: { Authorization: `Bearer ${token}` },
      body: (body === undefined || Buffer.isBuffer(body) ? body : JSON.stringify(body)) as BodyInit | undefined,
    });
    const data = Buffer.from(await res.arrayBuffer());
    let json: any;
    try { json = JSON.parse(data.toString()); } catch { json = undefined; }
    return { status: res.status, data, json };
  };
  const stop = async () => {
    await app.close();
    fs.rmSync(dir, { recursive: true, force: true });
  };
  return { app, base, call, stop };
}

/** Writes a library the way a /sync/v3 client would. */
function seed(app: ReturnType<typeof createServer>, docs: Record<string, Record<string, string>>) {
  const { storage } = app;
  const list = Object.entries(docs).map(([name, contents]) => {
    const files = Object.entries(contents).map(([file, text]) => {
      const data = Buffer.from(text);
      storage.put(sha256(data), data);
      return { hash: sha256(data), type: '0', name: file, sub: 0, size: data.length };
    });
    const index = buildIndex(files, 3, name);
    storage.put(index.hash, index.data);
    return { hash: index.hash, type: DOC_TYPE, name, sub: files.length, size: files.reduce((a, f) => a + f.size, 0) };
  });
  const index = buildIndex(list, 3, '.');
  storage.put(index.hash, index.data);
  storage.setRoot(index.hash, storage.root()?.generation ?? 0, 'seed');
}

const filesOf = (app: ReturnType<typeof createServer>, uuid: string) => {
  const doc = app.storage.entries(app.storage.root()!.hash).find((d) => d.name === uuid);
  return doc && app.storage.entries(doc.hash).map((f) => f.name).sort();
};

const put = (file: string, text: string) => ({ path: file, hash: sha256(text), sizeBytes: text.length, op: PUT });

test('the rolling sum adds four 64-bit lanes without carry between them', () => {
  assert.equal(rollingSum([]), '0'.repeat(64));
  const top = 'f'.repeat(16);
  const one = '0'.repeat(15) + '1';
  const zero = '0'.repeat(16);
  assert.equal(rollingSum([zero + top + zero + one, zero + one + zero + one]),
    zero + zero + zero + '0'.repeat(15) + '2');
});

test('it is off unless config.json turns it on', async () => {
  const server = await start({});
  try {
    for (const url of ['/gentree/v1/GetEntries?generation=0', `/gentree/v1/GetFiles?entryUuid=${DOC}`])
      assert.equal((await server.call('GET', url)).status, 404);
    assert.equal((await server.call('POST', '/gentree/v1/DeleteEntry', { uuid: DOC })).status, 404);
    const tables = server.app.storage.db.prepare("SELECT 1 FROM sqlite_master WHERE name = 'gentree'").all();
    assert.equal(tables.length, 0);
  } finally {
    await server.stop();
  }
});

describe('turned on', () => {
  let server: Awaited<ReturnType<typeof start>>;
  const meta = `${DOC}.metadata`;
  const page = `${DOC}/page.rm`;
  const entries = async (since = 0) =>
    (await server.call('GET', `/gentree/v1/GetEntries?generation=${since}`)).json.payload;
  const entryOf = async (uuid: string) => (await entries()).entries.find((e: any) => e.uuid === uuid);
  const session = (uuid: string, generation: number, after: string[], ops: unknown[]) =>
    server.call('POST', '/gentree/v1/EntrySession',
      { uuid, preEntryGeneration: generation, postEntryHash: rollingSum(after.map((t) => sha256(t))), ops });
  const upload = (id: string, file: string, text: string) =>
    server.call('PUT', `/gentree/v1/PutFile?sessionId=${id}&filePath=${encodeURIComponent(file)}`, Buffer.from(text));

  before(async () => {
    server = await start({ gentree: true });
    seed(server.app, { [DOC]: { [meta]: 'meta', [page]: 'page one' } });
  });
  after(() => server.stop());

  test('it needs a user token', async () => {
    assert.equal((await fetch(`${server.base}/gentree/v1/GetEntries?generation=0`)).status, 401);
  });

  test('shows the /sync/v3 library', async () => {
    const list = await entries();
    const hash = rollingSum([sha256('meta'), sha256('page one')]);
    const generation = server.app.storage.root()!.generation;
    assert.deepEqual(list.entries, [{ uuid: DOC, generation, hash, sizeBytes: 12 }]);
    assert.deepEqual(list.library, { generation, hash: rollingSum([hash]) });
    assert.equal((await entries(generation)).entries.length, 0);

    const files = (await server.call('GET', `/gentree/v1/GetFiles?generation=0&entryUuid=${DOC}`)).json.payload;
    assert.deepEqual(files.entries[0].files.map((f: any) => [f.path, f.hash, f.sizeBytes]).sort(),
      [[meta, sha256('meta'), 4], [page, sha256('page one'), 8]].sort());
    const got = await server.call('GET', `/gentree/v1/GetFile?fileHash=${sha256('page one')}`);
    assert.equal(got.data.toString(), 'page one');
  });

  test('a session commits when the last file has arrived, as an ordinary new root', async () => {
    const before = server.app.storage.root()!;
    const { generation } = await entryOf(DOC);
    const extra = `${DOC}/two.rm`;
    const opened = await session(DOC, generation, ['meta', 'page 1b', 'page two'],
      [put(page, 'page 1b'), put(extra, 'page two')]);
    assert.equal(opened.status, 200);
    const { id, state } = opened.json.payload.session;
    assert.equal(state, 'pending');
    assert.equal((await upload(id, `${DOC}/other.rm`, 'x')).status, 400);
    assert.equal((await upload(id, page, 'not what was announced')).status, 400);
    assert.equal((await upload(id, page, 'page 1b')).json.payload.session.state, 'pending');
    assert.deepEqual(server.app.storage.root(), before);
    assert.equal((await upload(id, extra, 'page two')).json.payload.session.state, 'completed');
    assert.deepEqual(filesOf(server.app, DOC), [meta, page, extra].sort());
    assert.deepEqual(server.app.storage.missingFrom(server.app.storage.root()!.hash), []);
    assert.deepEqual((await entries(before.generation)).entries.map((e: any) => e.uuid), [DOC]);
  });

  test('removing a file needs no upload', async () => {
    const { generation } = await entryOf(DOC);
    const reply = await session(DOC, generation, ['meta', 'page 1b'],
      [{ path: `${DOC}/two.rm`, hash: sha256('page two'), sizeBytes: 8, op: REMOVE }]);
    assert.equal(reply.json.payload.session.state, 'completed');
    assert.deepEqual(filesOf(server.app, DOC), [meta, page].sort());
  });

  test('a stale generation, a wrong hash or a foreign path writes nothing', async () => {
    const root = server.app.storage.root();
    const { generation } = await entryOf(DOC);
    assert.equal((await session(DOC, generation - 1, ['meta'], [put(page, 'x')])).status, 412);
    assert.equal((await session(DOC, generation, ['something else'], [put(page, 'x')])).status, 400);
    for (const file of [`${NEW}.metadata`, `${DOC}/../x`, `${DOC}/a:b`, `${DOC}/a\nb`])
      assert.equal((await session(DOC, generation, ['meta'], [put(file, 'x')])).status, 400, file);
    assert.equal((await server.call('POST', '/gentree/v1/DeleteEntry',
      { uuid: DOC, preEntryGeneration: 1 })).status, 412);
    assert.deepEqual(server.app.storage.root(), root);
  });

  test('a change made through /sync/v3 during a session wins', async () => {
    const { generation } = await entryOf(DOC);
    const opened = await session(DOC, generation, ['meta', 'mine'], [put(page, 'mine')]);
    seed(server.app, { [DOC]: { [meta]: 'meta', [page]: 'theirs' } });
    assert.equal((await upload(opened.json.payload.session.id, page, 'mine')).status, 412);
    assert.equal((await entryOf(DOC)).hash, rollingSum([sha256('meta'), sha256('theirs')]));
  });

  test('creates and deletes a document', async () => {
    const file = `${NEW}.metadata`;
    const opened = await session(NEW, 0, ['new'], [put(file, 'new')]);
    await upload(opened.json.payload.session.id, file, 'new');
    assert.deepEqual(filesOf(server.app, NEW), [file]);
    assert.deepEqual(filesOf(server.app, DOC), [meta, page].sort());

    const since = server.app.storage.root()!.generation;
    const { generation } = await entryOf(NEW);
    const gone = await server.call('POST', '/gentree/v1/DeleteEntry', { uuid: NEW, preEntryGeneration: generation });
    assert.equal(gone.status, 200);
    assert.equal(filesOf(server.app, NEW), undefined);
    const [deleted] = (await entries(since)).entries;
    assert.equal(deleted.uuid, NEW);
    assert.ok(deleted.deletedAt);
    assert.equal(await entryOf(NEW), undefined);
  });
});
