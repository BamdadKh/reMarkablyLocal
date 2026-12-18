import assert from 'node:assert/strict';
import { execFile, execFileSync } from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, describe, test } from 'node:test';
import { promisify } from 'node:util';
import { backup, backups, check, recover } from '../src/backup.ts';
import { lockData, Storage } from '../src/storage.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-backup-'));
const library = path.join(dir, 'library');
const data = path.join(dir, 'data');
const to = path.join(dir, 'backups');
const storage = new Storage(data);
after(() => {
  storage.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const write = (file: string, content: string | Buffer) => {
  fs.mkdirSync(path.dirname(file), { recursive: true });
  fs.writeFileSync(file, content);
};
const pdf = crypto.randomBytes(100_000);
let page = crypto.randomBytes(50_000);
write(path.join(library, 'book.metadata'), JSON.stringify({ visibleName: 'Book', type: 'DocumentType' }));
write(path.join(library, 'book.pdf'), pdf);
const edit = () => {
  page = Buffer.concat([page, crypto.randomBytes(200)]);
  write(path.join(library, 'book', 'p1.rm'), page);
  return storage.importLibrary(library, 3, true).generation;
};
for (let i = 0; i < 5; i++) edit();
write(path.join(data, 'secret'), 'signing secret');
write(path.join(data, 'config.json'), '{}');
write(path.join(data, 'updates', 'signing.pem'), 'key');

const quiet = () => {};
const make = (keep = 3) => backup(data, { to, keep }, quiet);

describe('backups', () => {
  test('the database, the files and the secrets are copied while the server has them open', async () => {
    await storage.compact(); // so that there are differences and compressed files too
    const made = await make();
    for (const file of ['server.db', 'secret', 'config.json', path.join('updates', 'signing.pem')])
      assert.ok(fs.existsSync(path.join(made, file)), file);
    assert.ok(!fs.existsSync(path.join(made, 'compact.lock')));
    assert.ok(!fs.existsSync(path.join(made, 'server.db-wal')));
    assert.equal(check(made, true).states, 5);
  });

  test('a recovered folder has every state, and a server can use it', async () => {
    const root = storage.root()!;
    const made = await make();
    const target = path.join(dir, 'recovered');
    assert.equal(recover(made, target).states, 5);
    const copy = new Storage(target);
    try {
      assert.deepEqual(copy.root(), root);
      assert.deepEqual(copy.missingFrom(root.hash), []);
      assert.equal(fs.readFileSync(path.join(target, 'secret'), 'utf8'), 'signing secret');
      assert.ok(copy.setRoot(root.hash, root.generation, 'after'));
    } finally {
      copy.close();
    }
    assert.equal(check(made).states, 5, 'using the recovered folder leaves the backup alone');
    assert.throws(() => recover(made, target), /not empty/);
  });

  test('unchanged files are shared with the backup before, and only a few are kept', async () => {
    const first = backups(to).at(-1)!;
    edit();
    await storage.compact(); // repacks files the earlier backups hold in their old form
    const second = await make();
    const shared = crypto.createHash('sha256').update(pdf).digest('hex');
    assert.ok(fs.statSync(path.join(second, 'blobs', shared)).nlink > 1);
    assert.equal(check(second, true).states, 6);
    assert.equal(check(path.join(to, first), true).states, 5);

    fs.mkdirSync(path.join(to, 'backup-2000-01-01T00-00-00-000Z.partial'));
    fs.mkdirSync(path.join(to, 'something else'));
    edit();
    await make();
    edit();
    const last = await make();
    assert.equal(backups(to).length, 3);
    assert.equal(fs.readdirSync(to).length, 4, 'the unfinished one went, the unrelated folder stayed');
    assert.equal(check(last, true).states, 8);
  });

  test('a damaged backup is noticed when it is recovered', async () => {
    const made = await make();
    const hash = crypto.createHash('sha256').update(pdf).digest('hex');
    const file = path.join(made, 'blobs', hash);
    fs.rmSync(file); // not writing into it: the other backups share it
    fs.writeFileSync(file, 'rubbish');
    assert.throws(() => recover(made, path.join(dir, 'bad')), /damaged/);
  });

  test('a backup of a damaged library does not push out the good ones', async () => {
    const hash = crypto.createHash('sha256').update(pdf).digest('hex');
    const file = path.join(data, 'blobs', hash);
    const good = fs.readFileSync(file);
    const before = backups(to);
    fs.rmSync(file);
    try {
      await assert.rejects(make(1), /cannot be read/);
      assert.deepEqual(backups(to), before);
    } finally {
      fs.writeFileSync(file, good);
    }
  });

  test('the server does not pack while a backup holds the lock', async () => {
    const lock = lockData(data)!;
    edit();
    assert.equal(await storage.compact(), 0);
    lock.release();
    assert.ok(await storage.compact() > 0);
  });

  test('destinations that would be no backup, or would give the secrets away, are refused', async () => {
    await assert.rejects(backup(data, undefined, quiet), /no backup destination/);
    await assert.rejects(backup(data, { to: 'relative' }, quiet), /full path/);
    await assert.rejects(backup(data, { to: path.join(data, 'backups') }, quiet), /apart/);
    await assert.rejects(backup(data, { to: dir }, quiet), /apart/);
    await assert.rejects(backup(data, { to: path.join(dir, 'OneDrive - Home', 'b') }, quiet), /synced/);
    await assert.rejects(backup(data, { to, keep: 0 }, quiet), /keep/);
    await assert.rejects(backup(path.join(dir, 'nothing'), { to }, quiet), /no server data/);
  });

  test('a backup made while another process is syncing is whole', async () => {
    const script = path.join(dir, 'writer.mjs');
    fs.writeFileSync(script, `
      import crypto from 'node:crypto';
      import { Storage, buildIndex, sha256, DOC_TYPE } from ${JSON.stringify(new URL('../src/storage.ts', import.meta.url).href)};
      const storage = new Storage(${JSON.stringify(data)});
      const put = (entries, id) => { const i = buildIndex(entries, 3, id); storage.put(i.hash, i.data); return i.hash; };
      const until = Date.now() + 2500;
      while (Date.now() < until) {
        const bytes = crypto.randomBytes(2000), hash = sha256(bytes);
        storage.put(hash, bytes);
        const doc = put([{ hash, type: '0', name: 'n.rm', sub: 0, size: 2000 }], 'n');
        const root = put([{ hash: doc, type: DOC_TYPE, name: 'n', sub: 1, size: 2000 }], '.');
        storage.setRoot(root, storage.root().generation, 'writer');
      }
      storage.close();
    `);
    const writing = promisify(execFile)(process.execPath, [script]);
    await new Promise((resolve) => setTimeout(resolve, 800));
    const before = storage.root()!.generation;
    const made = await make();
    await writing;
    assert.ok(storage.root()!.generation > before);
    check(made, true);
  });

  test('the command line backs up, lists and recovers', () => {
    write(path.join(data, 'config.json'), JSON.stringify({ backup: { to } }));
    const main = path.join(import.meta.dirname, '..', 'src', 'main.ts');
    const run = (...args: string[]) =>
      execFileSync(process.execPath, [main, ...args], { env: { ...process.env, RML_DATA: data }, encoding: 'utf8' });
    assert.match(run('backup'), /backed up to/);
    const newest = run('backups').trim().split(/\r?\n/).at(-1)!;
    assert.match(run('recover', newest, path.join(dir, 'by-hand')), /recovered into/);
  });
});
