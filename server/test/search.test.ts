import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { typedText } from '../src/rmscene.ts';
import { createServer } from '../src/server.ts';
import { DOC_TYPE, buildIndex, sha256 } from '../src/storage.ts';
import type { IndexEntry } from '../src/storage.ts';
import { page, textPage } from './rmfile.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-search-'));
const app = createServer(loadConfig(dir));
let base = '';
let token = '';

before(async () => {
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
  app.auth.pair(app.auth.newCode(), 'tablet', 'tablet');
  token = app.auth.userToken('tablet');
});
after(async () => {
  await app.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const store = (data: Buffer) => { const hash = sha256(data); app.storage.put(hash, data); return hash; };
const index = (entries: IndexEntry[], id: string) => {
  const built = buildIndex(entries, 3, id);
  app.storage.put(built.hash, built.data);
  return built.hash;
};

interface Fake { id: string; name: string; type?: string; deleted?: boolean; tags?: string[];
  pages?: [string, Buffer][]; pageTags?: [string, string][] }

function document(d: Fake): IndexEntry {
  const files: [string, Buffer][] = [
    [`${d.id}.metadata`, Buffer.from(JSON.stringify({
      visibleName: d.name, type: d.type ?? 'DocumentType', deleted: d.deleted ?? false }))],
    [`${d.id}.content`, Buffer.from(JSON.stringify({
      tags: (d.tags ?? []).map((name) => ({ name })),
      pageTags: (d.pageTags ?? []).map(([pageId, name]) => ({ pageId, name })),
      cPages: { pages: (d.pages ?? []).map(([id]) => ({ id })) },
    }))],
    ...(d.pages ?? []).map(([id, data]): [string, Buffer] => [`${d.id}/${id}.rm`, data]),
  ];
  const entries = files.map(([name, data]) => ({ hash: store(data), type: '0', name, sub: 0, size: data.length }));
  return { hash: index(entries, d.id), type: DOC_TYPE, name: d.id, sub: entries.length, size: 1 };
}

function publish(...docs: Fake[]) {
  const root = app.storage.setRoot(index(docs.map(document), '.'), app.storage.root()?.generation ?? 0, 'test');
  return root!.generation;
}

const get = (url: string, headers: Record<string, string> = {}) =>
  fetch(base + url, { headers: { Authorization: `Bearer ${token}`, ...headers } });
const delta = async (since: number) => {
  const reply = await get('/search/v1/delta', { 'If-None-Match': String(since), 'rm-expect-version': '2' });
  return reply.status === 200 ? reply.json() : reply.status;
};

const [doc, folder, typed, drawn] = [1, 2, 3, 4].map(() => crypto.randomUUID());
const words = (text: string) => textPage([{ at: 10, text }]);
const scribble = page([{ points: [[0, 0], [10, 10]] }]);

describe('typed text', () => {
  test('reads runs in their order, without what was deleted', () => {
    // "Helo world" typed, then an "l" inserted, "world" deleted and "there" typed after it
    const data = textPage([
      { at: 10, text: 'Helo ' },
      { at: 30, after: 12, before: 13, text: 'l' },
      { at: 15, after: 14, deleted: 5 },
      { at: 40, after: 19, text: 'there\nfriend é' },
    ]);
    assert.equal(typedText(data), 'Hello there\nfriend é');
  });

  test('a page of handwriting, and damaged files, have none', () => {
    assert.equal(typedText(scribble), '');
    assert.equal(typedText(Buffer.from('nothing')), '');
    typedText(words('cut off').subarray(0, 60));
  });
});

describe('search', () => {
  test('the tablet is told it may search', () => {
    const claims = JSON.parse(Buffer.from(token.split('.')[1], 'base64url').toString());
    assert.ok(claims.scopes.split(' ').includes('hws'));
  });

  test('needs a login', async () => {
    assert.equal((await fetch(`${base}/search/v1/delta`)).status, 401);
    assert.equal((await fetch(`${base}/search/v1/settings`)).status, 401);
  });

  test('settings are off until a device turns them on', async () => {
    assert.deepEqual(await (await get('/search/v1/settings')).json(), { searchEnabled: false });
    const reply = await fetch(`${base}/search/v1/settings`, {
      method: 'PATCH', headers: { Authorization: `Bearer ${token}` },
      body: JSON.stringify({ searchEnabled: true, language: 'en_US' }),
    });
    assert.deepEqual(await reply.json(), { searchEnabled: true, language: 'en_US' });
    assert.deepEqual(await (await get('/search/v1/settings')).json(), { searchEnabled: true, language: 'en_US' });
    const bad = await fetch(`${base}/search/v1/settings`, {
      method: 'PATCH', headers: { Authorization: `Bearer ${token}` }, body: '{}' });
    assert.equal(bad.status, 400);
  });

  test('an empty library has nothing to index', async () => assert.equal(await delta(0), 304));

  let first = 0;
  test('a first delta lists every document and every page with typed text', async () => {
    first = publish(
      { id: doc, name: 'Plans', tags: ['work'], pages: [[typed, words('buy milk')], [drawn, scribble]],
        pageTags: [[typed, 'todo']] },
      { id: folder, name: 'Folder', type: 'CollectionType' },
    );
    const reply = await delta(0);
    assert.equal(reply.version, 2);
    assert.equal(reply.latest, true);
    assert.equal(reply.generation, first);
    const plain = reply.changed.map(({ generation, ...rest }: any) => rest);
    assert.deepEqual(plain.filter((c: any) => c.entryId === doc),
      [{ entryId: doc, deleted: false }, { entryId: doc, pageId: typed, deleted: false }]);
    assert.deepEqual(plain.filter((c: any) => c.entryId === folder), [{ entryId: folder, deleted: false }]);
    // only the last change moves the tablet on
    assert.deepEqual(reply.changed.map((c: any) => c.generation), [0, 0, first]);
    assert.equal(await delta(first), 304);
  });

  test('gives the words of a document, a folder and a page', async () => {
    assert.deepEqual(await (await get(`/search/v1/${doc}`)).json(), {
      type: 'DocumentType', metadata: { title: 'Plans', tags: [{ name: 'work' }, { name: 'todo', pageId: typed }] } });
    assert.equal((await (await get(`/search/v1/${folder}`)).json()).type, 'CollectionType');
    assert.deepEqual(await (await get(`/search/v1/${doc}/${typed}`)).json(),
      { digital: [{ id: typed, content: 'buy milk' }] });
    assert.equal((await get(`/search/v1/${doc}/${drawn}`)).status, 404);
    assert.equal((await get(`/search/v1/${crypto.randomUUID()}`)).status, 404);
  });

  test('later deltas hold only what changed', async () => {
    const renamed = publish(
      { id: doc, name: 'Plans', tags: ['work'], pageTags: [[typed, 'todo']],
        pages: [[typed, words('buy bread')], [drawn, scribble]] },
      { id: folder, name: 'Box', type: 'CollectionType' },
    );
    const reply = await delta(first);
    assert.deepEqual(reply.changed.map(({ generation, ...rest }: any) => rest).sort((a: any, b: any) =>
      Number(!!a.pageId) - Number(!!b.pageId)),
      [{ entryId: folder, deleted: false }, { entryId: doc, pageId: typed, deleted: false }]);

    // the words are erased and the folder deleted
    publish(
      { id: doc, name: 'Plans', tags: ['work'], pageTags: [[typed, 'todo']],
        pages: [[typed, scribble], [drawn, scribble]] },
      { id: folder, name: 'Box', type: 'CollectionType', deleted: true },
    );
    const gone = (await delta(renamed)).changed.map(({ generation, ...rest }: any) => rest);
    assert.equal(gone.length, 2);
    assert.ok(gone.some((c: any) => c.entryId === folder && c.deleted && !c.pageId));
    assert.ok(gone.some((c: any) => c.entryId === doc && c.pageId === typed && c.deleted));
  });

  test('a generation it does not know means everything, with nothing to delete', async () => {
    const reply = await delta(12345);
    assert.ok(reply.changed.length && reply.changed.every((c: any) => !c.deleted));
  });

  test('takes error reports', async () => {
    const reply = await fetch(`${base}/search/v1/error`, {
      method: 'POST', headers: { Authorization: `Bearer ${token}` }, body: '{"error":"x"}' });
    assert.equal(reply.status, 200);
  });
});
