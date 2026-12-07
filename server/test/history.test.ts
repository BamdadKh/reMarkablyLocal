import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, describe, test } from 'node:test';
import { Storage } from '../src/storage.ts';
import { TimeMachine } from '../src/timemachine.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-history-'));
const library = path.join(dir, 'library');
const storage = new Storage(path.join(dir, 'data'));
const time = new TimeMachine(storage, 3);
after(() => {
  storage.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const write = (name: string, data: string | Buffer) => {
  fs.mkdirSync(path.dirname(path.join(library, name)), { recursive: true });
  fs.writeFileSync(path.join(library, name), data);
};
const metadata = (id: string, name: string, type = 'DocumentType', parent = '') =>
  write(`${id}.metadata`, JSON.stringify({ visibleName: name, type, parent, lastModified: '1' }));
const publish = () => storage.importLibrary(library, 3, true).generation;
const read = (generation: number, name: string) => {
  const root = String(time.state(String(generation)).hash);
  for (const doc of storage.entries(root))
    for (const file of storage.entries(doc.hash)) if (file.name === name) return storage.get(file.hash);
  return null;
};
const current = (name: string) => read(storage.root()!.generation, name);

// a page of "handwriting": incompressible, and growing a little with every edit
const strokes: Buffer[] = [crypto.randomBytes(200_000)];
const pdf = crypto.randomBytes(500_000);
metadata('folder', 'School', 'CollectionType');
metadata('note', 'Maths', 'DocumentType', 'folder');
write('note.content', JSON.stringify({ cPages: { pages: [{ id: 'p1' }, { id: 'p2' }] } }));
write('note/p1.rm', strokes[0]);
write('note/p2.rm', 'second page');
metadata('book', 'Book');
write('book.content', '{}');
write('book.pdf', pdf);

const generations = [publish()];
for (let i = 1; i <= 60; i++) {
  strokes.push(Buffer.concat([strokes[i - 1], crypto.randomBytes(300)]));
  write('note/p1.rm', strokes[i]);
  generations.push(publish());
}

describe('storing history', () => {
  test('older versions take little more than what changed, and all read back identical', async () => {
    const before = storage.blobs.diskBytes();
    await storage.compact();
    const after = storage.blobs.diskBytes();
    assert.ok(before > 12_000_000, `${before}`);
    // one full page, the PDF once, 60 edits of 300 bytes, plus a full copy where a chain was cut
    assert.ok(after < 1_400_000, `${after}`);
    for (let i = 0; i < generations.length; i++) assert.ok(read(generations[i], 'note/p1.rm')!.equals(strokes[i]), `version ${i}`);
    assert.ok(current('book.pdf')!.equals(pdf));
    for (const state of time.states()) assert.deepEqual(storage.missingFrom(state.hash), []);
    // the current state is stored as received
    for (const doc of storage.entries(storage.root()!.hash))
      for (const file of storage.entries(doc.hash)) assert.equal(storage.blobs.baseOf(file.hash), null);
  });

  test('going back to old content does not make files depend on each other', async () => {
    for (const version of [3, 4, 3, 5, 4]) {
      write('note/p1.rm', strokes[version]);
      publish();
      await storage.compact();
    }
    for (let i = 0; i < generations.length; i++) assert.ok(read(generations[i], 'note/p1.rm')!.equals(strokes[i]), `version ${i}`);
    write('note/p1.rm', strokes[60]);
    publish();
  });

  test('an index rewritten under the same name leaves older versions readable', () => {
    const blobs = storage.blobs;
    const name = 'a'.repeat(64);
    const first = Buffer.from('x'.repeat(5000));
    const other = Buffer.from(`${'x'.repeat(5000)} and more`);
    blobs.put(name, first);
    const older = Buffer.from(`${'x'.repeat(4000)}`);
    blobs.put('b'.repeat(64), older);
    assert.equal(blobs.pack('b'.repeat(64), name), name);
    blobs.put(name, other);
    assert.ok(blobs.get(name).equals(other));
    assert.ok(blobs.get('b'.repeat(64)).equals(older));
  });
});

describe('time machine', () => {
  test('the log says what changed', async () => {
    const [latest] = time.log(1, time.find('maths'));
    assert.match(latest.changes[0], /School\/Maths: page 1 changed/);
  });

  test('one page comes back without touching the rest', () => {
    write('note/p2.rm', 'second page, edited');
    publish();
    time.restore(String(generations[10]), 'note', { page: 1 });
    assert.ok(current('note/p1.rm')!.equals(strokes[10]));
    assert.equal(current('note/p2.rm')!.toString(), 'second page, edited');
  });

  test('a deleted folder comes back with its documents, and a copy leaves the current one', () => {
    const before = storage.root()!.generation;
    fs.rmSync(path.join(library, 'folder.metadata'));
    fs.rmSync(path.join(library, 'note.metadata'));
    publish();
    assert.equal(current('note.metadata'), null);

    time.restore(String(before), time.find('School'));
    assert.equal(JSON.parse(String(current('note.metadata'))).parent, 'folder');
    assert.ok(current('folder.metadata'));

    const result = time.restore(String(generations[0]), 'note', { copy: true });
    assert.match(result.restored[0], /^Maths \(\d{4}-\d\d-\d\d\)$/);
    const tree = time.tree(storage.root()!.hash);
    const copy = [...tree.values()].find((d) => d.name === result.restored[0])!;
    assert.ok(read(storage.root()!.generation, `${copy.id}/p1.rm`)!.equals(strokes[0]));
    assert.ok(current('note/p1.rm')!.equals(strokes[10]));
  });

  test('export writes a library folder and stays inside it', () => {
    const out = path.join(dir, 'export');
    time.export(String(generations[5]), out, 'note');
    assert.ok(fs.readFileSync(path.join(out, 'note', 'p1.rm')).equals(strokes[5]));
    assert.throws(() => time.export(String(generations[5]), out), /not empty/);
  });

  test('states can be named by date', () => {
    assert.equal(time.state('2999-01-01').generation, storage.root()!.generation);
    assert.throws(() => time.state('2000-01-01'), /nothing is recorded/);
  });
});

describe('versions of a document', () => {
  test('a sync that only noted what was opened is not a version', () => {
    const count = time.versions('book').length;
    write('book.metadata', JSON.stringify({ visibleName: 'Book', type: 'DocumentType', parent: '', lastModified: '1', lastOpened: '2' }));
    publish();
    assert.equal(time.versions('book').length, count);
  });
});
