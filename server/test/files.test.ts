import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import zlib from 'node:zlib';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { pdfPageCount } from '../src/pdfpages.ts';
import { createServer } from '../src/server.ts';
import { buildIndex, indexHash, parseIndex, sha256 } from '../src/storage.ts';
import { TimeMachine } from '../src/timemachine.ts';

/** A small PDF with `pages` pages; with `packed`, its page tree sits in a compressed object stream. */
function makePdf(pages: number, packed = false) {
  const catalog = '<< /Type /Catalog /Pages 2 0 R >>';
  const tree = `<< /Type /Pages /Count ${pages} /Kids [] >>`;
  if (!packed)
    return Buffer.from(`%PDF-1.4\n1 0 obj\n${catalog}\nendobj\n2 0 obj\n${tree}\nendobj\ntrailer\n<< /Root 1 0 R >>\n%%EOF`);
  const table = `1 0 2 ${catalog.length} `;
  const stream = zlib.deflateSync(table + catalog + tree);
  return Buffer.concat([
    Buffer.from(`%PDF-1.5\n3 0 obj\n<< /Type /ObjStm /N 2 /First ${table.length} /Filter /FlateDecode /Length ${stream.length} >>\nstream\n`),
    stream,
    Buffer.from('\nendstream\nendobj\n4 0 obj\n<< /Type /XRef /Root 1 0 R >>\nstream\nxx\nendstream\nendobj\n%%EOF'),
  ]);
}
const epub = Buffer.concat([Buffer.from('PK\x03\x04'), Buffer.from('....mimetypeapplication/epub+zip META-INF/container.xml')]);

describe('PDF page count', () => {
  test('plain, packed, and unknown', () => {
    assert.equal(pdfPageCount(makePdf(3)), 3);
    assert.equal(pdfPageCount(makePdf(12, true)), 12);
    assert.equal(pdfPageCount(Buffer.from('%PDF-1.4 nothing here')), 0);
    assert.equal(pdfPageCount(Buffer.concat([makePdf(3), Buffer.from('\ntrailer << /Encrypt 9 0 R >>')])), 0);
  });
});

for (const schema of [3, 4]) describe(`changing files on the web site (index schema ${schema})`, () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-files-'));
  const config = { ...loadConfig(dir), schemaVersion: schema };
  const app = createServer(config);
  const { storage } = app;
  let base = '';
  let cookie = '';
  let token = '';

  before(async () => {
    await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
    base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;

    const source = path.join(dir, 'source');
    const write = (name: string, data: string | Buffer) => {
      fs.mkdirSync(path.dirname(path.join(source, name)), { recursive: true });
      fs.writeFileSync(path.join(source, name), data);
    };
    const meta = (id: string, name: string, type = 'DocumentType', parent = '') => write(`${id}.metadata`,
      JSON.stringify({ visibleName: name, type, parent, lastModified: '1', pinned: true, somethingNew: { kept: 1 } }));
    meta('school', 'School', 'CollectionType');
    meta('sub', 'Sub', 'CollectionType', 'school');
    meta('note', 'Maths', 'DocumentType', 'school');
    write('note.content', '{"cPages":{"pages":[{"id":"p1"}]}}');
    write('note.pagedata', 'Blank\n');
    write('note/p1.rm', 'strokes');
    meta('other', 'Other');
    write('other.content', '{}');
    storage.importLibrary(source, schema);

    app.web.setPassword('correct horse');
    const login = await post('login', { password: 'correct horse' });
    cookie = login.headers.get('set-cookie')!.split(';')[0];
    const code = app.auth.newCode();
    const device = await (await fetch(`${base}/token/json/2/device/new`, {
      method: 'POST', body: JSON.stringify({ code, deviceID: 'desktop-1', deviceDesc: 'desktop-windows' }),
    })).text();
    token = await (await fetch(`${base}/token/json/2/user/new`,
      { method: 'POST', headers: { Authorization: `Bearer ${device}` } })).text();
  });
  after(async () => {
    await app.close();
    fs.rmSync(dir, { recursive: true, force: true });
  });

  const post = (action: string, body: object = {}, headers: Record<string, string> = {}) =>
    fetch(`${base}/site/api/${action}`, {
      method: 'POST', body: JSON.stringify(body), headers: { 'Content-Type': 'application/json', Cookie: cookie, ...headers },
    });
  const upload = (name: string, data: Buffer, folder = '', headers: Record<string, string> = {}) =>
    fetch(`${base}/site/api/import`, {
      method: 'POST', body: data as unknown as BodyInit,
      headers: { 'Content-Type': 'application/pdf', 'X-File-Name': encodeURIComponent(name), 'X-Folder': folder, Cookie: cookie, ...headers },
    });

  /** Every file of every document: "id/name" -> hash. */
  const snapshot = () => Object.fromEntries(storage.entries(storage.root()!.hash)
    .flatMap((doc) => storage.entries(doc.hash).map((f) => [`${doc.name}: ${f.name}`, f.hash])));
  const changedFiles = (before: Record<string, string>) => {
    const after = snapshot();
    return [...new Set([...Object.keys(before), ...Object.keys(after)])].filter((k) => before[k] !== after[k]).sort();
  };
  const metadata = (id: string) => {
    const doc = storage.entries(storage.root()!.hash).find((e) => e.name === id)!;
    const file = storage.entries(doc.hash).find((f) => f.name === `${id}.metadata`)!;
    return JSON.parse(storage.get(file.hash).toString());
  };
  /** The tree is one a device accepts: every index is named right, sized right and complete. */
  const checkTree = () => {
    const root = storage.root()!;
    const text = storage.get(root.hash).toString();
    assert.equal(text.split('\n')[0], String(schema));
    const docs = parseIndex(Buffer.from(text))!;
    assert.equal(indexHash(docs), root.hash);
    assert.equal(buildIndex(docs, schema, '.').data.toString(), text);
    for (const doc of docs) {
      const files = storage.entries(doc.hash);
      assert.equal(indexHash(files), doc.hash);
      assert.equal(buildIndex(files, schema, doc.name).data.toString(), storage.get(doc.hash).toString());
      assert.equal(doc.sub, files.length);
      assert.equal(doc.size, files.reduce((a, f) => a + f.size, 0));
      for (const file of files) {
        assert.equal(sha256(storage.get(file.hash)), file.hash);
        assert.equal(storage.get(file.hash).length, file.size);
      }
    }
    assert.deepEqual(storage.missingFrom(root.hash), []);
  };

  test('rename and move change only the metadata of that document, keeping what it does not know', async () => {
    let before = snapshot();
    const generation = storage.root()!.generation;
    assert.equal((await post('documents/note/rename', { name: '  Calculus ' })).status, 200);
    assert.deepEqual(changedFiles(before), ['note: note.metadata']);
    const renamed = metadata('note');
    assert.equal(renamed.visibleName, 'Calculus');
    assert.deepEqual([renamed.parent, renamed.pinned, renamed.somethingNew], ['school', true, { kept: 1 }]);
    assert.ok(Number(renamed.lastModified) > 1);
    assert.ok(storage.root()!.generation > generation);
    checkTree();

    before = snapshot();
    assert.equal((await post('documents/note/move', { parent: 'sub' })).status, 200);
    assert.deepEqual(changedFiles(before), ['note: note.metadata']);
    assert.equal(metadata('note').parent, 'sub');
    checkTree();
    assert.equal(storage.history()[0].device, 'web');
  });

  test('nothing to change makes no new state', async () => {
    const generation = storage.root()!.generation;
    assert.equal((await post('documents/note/rename', { name: 'Calculus' })).status, 200);
    assert.equal((await post('documents/note/move', { parent: 'sub' })).status, 200);
    assert.equal(storage.root()!.generation, generation);
  });

  test('changes that would damage the library are refused and leave it alone', async () => {
    const generation = storage.root()!.generation;
    const refused: [string, object, number][] = [
      ['documents/school/move', { parent: 'school' }, 409],
      ['documents/school/move', { parent: 'sub' }, 409], // into its own subfolder
      ['documents/note/move', { parent: 'other' }, 409], // not a folder
      ['documents/note/move', { parent: 'nope' }, 404],
      ['documents/note/move', { parent: 'trash' }, 409], // the trash has its own action
      ['documents/note/move', {}, 400],
      ['documents/note/rename', { name: '   ' }, 400],
      ['documents/note/rename', { name: 'x'.repeat(201) }, 400],
      ['documents/nope/trash', {}, 404],
      ['documents/note/restore', {}, 409], // not in the trash
    ];
    for (const [action, body, status] of refused)
      assert.equal((await post(action, body)).status, status, `${action} ${JSON.stringify(body)}`);
    assert.equal(storage.root()!.generation, generation);
  });

  test('to the trash as the tablet does it, and back to the folder it came from', async () => {
    let before = snapshot();
    assert.equal((await post('documents/school/trash')).status, 200);
    assert.deepEqual(changedFiles(before), ['school: school.metadata'], 'what is inside stays untouched');
    assert.equal(metadata('school').parent, 'trash');
    assert.ok(!metadata('school').deleted);
    assert.equal((await post('documents/other/move', { parent: 'sub' })).status, 409, 'not into the trash');
    assert.equal((await post('documents/note/trash')).status, 200);

    // note came from sub, which is inside the trashed folder: it goes to My files
    assert.equal((await post('documents/note/restore')).status, 200);
    assert.equal(metadata('note').parent, '');
    assert.equal((await post('documents/school/restore')).status, 200);
    assert.equal(metadata('school').parent, '');

    await post('documents/note/move', { parent: 'sub' });
    await post('documents/note/trash');
    await post('documents/note/rename', { name: 'Calculus 2' }); // a change while in the trash
    before = snapshot();
    assert.equal((await post('documents/note/restore')).status, 200);
    assert.equal(metadata('note').parent, 'sub');
    assert.equal(metadata('note').visibleName, 'Calculus 2', 'restoring does not undo other changes');
    assert.deepEqual(changedFiles(before), ['note: note.metadata']);
    checkTree();
  });

  test('import a PDF and an EPUB: the files the desktop app makes, and nothing else changes', async () => {
    let before = snapshot();
    const pdf = makePdf(2);
    const reply: any = await (await upload('Lecture ünit 1', pdf, 'school')).json();
    const id = reply.id;
    assert.match(id, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[0-9a-f]{4}-[0-9a-f]{12}$/);
    assert.deepEqual(changedFiles(before), [`${id}: ${id}.content`, `${id}: ${id}.metadata`, `${id}: ${id}.pdf`]);
    checkTree();
    const added = metadata(id);
    assert.deepEqual([added.visibleName, added.parent, added.type, added.deleted, added.new],
      ['Lecture ünit 1', 'school', 'DocumentType', false, true]);

    const doc: any = await (await fetch(`${base}/site/api/documents/${id}`, { headers: { Cookie: cookie } })).json();
    assert.deepEqual([doc.kind, doc.pages, doc.original], ['pdf', 2, true]);
    const original = await fetch(`${base}/site/api/documents/${id}/original`, { headers: { Cookie: cookie } });
    assert.ok(Buffer.from(await original.arrayBuffer()).equals(pdf));

    before = snapshot();
    const book: any = await (await upload('Book', epub, '', { 'Content-Type': 'application/epub+zip' })).json();
    assert.equal(changedFiles(before).length, 3);
    assert.equal(metadata(book.id).parent, '');
    checkTree();

    // the history sees it like any document, and it can be exported whole
    const time = new TimeMachine(storage, schema);
    assert.equal(time.versions(id)[0].changes, 'created');
    const out = path.join(dir, 'export');
    time.export(String(storage.root()!.generation), out, id);
    assert.ok(fs.readFileSync(path.join(out, `${id}.pdf`)).equals(pdf));
  });

  test('a new folder: the files the desktop app makes, and nothing else changes', async () => {
    const before = snapshot();
    const { id }: any = await (await post('folders', { name: ' Essays ', parent: 'school' })).json();
    assert.deepEqual(changedFiles(before), [`${id}: ${id}.content`, `${id}: ${id}.metadata`]);
    checkTree();
    const added = metadata(id);
    assert.deepEqual([added.visibleName, added.parent, added.type, added.deleted], ['Essays', 'school', 'CollectionType', false]);
    const { items }: any = await (await fetch(`${base}/site/api/library`, { headers: { Cookie: cookie } })).json();
    assert.equal(items.find((i: any) => i.id === id).kind, 'folder');
    assert.equal((await post('documents/other/move', { parent: id })).status, 200, 'things can go into it');

    const generation = storage.root()!.generation;
    assert.equal((await post('folders', { name: '  ', parent: '' })).status, 400);
    assert.equal((await post('folders', { name: 'x' })).status, 400);
    assert.equal((await post('folders', { name: 'x', parent: 'note' })).status, 409);
    assert.equal((await post('folders', { name: 'x', parent: 'trash' })).status, 409);
    assert.equal((await post('folders', { name: 'x', parent: '' }, { Cookie: '' })).status, 401);
    assert.equal(storage.root()!.generation, generation);
    await post('documents/other/move', { parent: '' });
  });

  test('imports that are not a PDF or EPUB, or go nowhere sensible, are refused', async () => {
    const generation = storage.root()!.generation;
    assert.equal((await upload('x', Buffer.from('hello'))).status, 415);
    assert.equal((await upload('', makePdf(1))).status, 400);
    assert.equal((await upload('x', makePdf(1), 'other')).status, 409);
    assert.equal((await upload('x', makePdf(1), '', { 'Content-Type': 'text/plain' })).status, 415);
    assert.equal((await upload('x', makePdf(1), '', { Cookie: '' })).status, 401);
    assert.equal((await upload('x', makePdf(1), '', { Origin: 'https://evil.example' })).status, 403);
    assert.equal((await post('documents/note/trash', {}, { Cookie: '' })).status, 401);
    assert.equal((await post('documents/note/trash', {}, { Origin: 'https://evil.example' })).status, 403);
    assert.equal(storage.root()!.generation, generation);
  });

  test('devices are told, see the change, and a device that had not seen it cannot overwrite it', async () => {
    const socket = new WebSocket(`${base.replace('http', 'ws')}/notifications/ws/json/1`,
      { headers: { Authorization: `Bearer ${token}` } } as any);
    await new Promise((resolve) => socket.addEventListener('open', resolve));
    const message = new Promise<any>((resolve) =>
      socket.addEventListener('message', async (e) => resolve(JSON.parse(await new Response(e.data).text()))));

    const auth = { Authorization: `Bearer ${token}` };
    const old: any = await (await fetch(`${base}/sync/v4/root`, { headers: auth })).json();
    assert.equal((await post('documents/other/rename', { name: 'Renamed on the web' })).status, 200);
    assert.equal((await message).message.attributes.event, 'SyncComplete');
    socket.close();

    const now: any = await (await fetch(`${base}/sync/v4/root`, { headers: auth })).json();
    assert.ok(now.generation > old.generation);
    assert.equal((await fetch(`${base}/sync/v3/files/${now.hash}`, { headers: auth })).status, 200);
    const stale = await fetch(`${base}/sync/v3/root`, {
      method: 'PUT', headers: auth, body: JSON.stringify({ hash: old.hash, generation: old.generation }),
    });
    assert.equal(stale.status, 412);
    assert.equal(storage.root()!.hash, now.hash);
  });
});
