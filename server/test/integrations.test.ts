import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { safeName } from '../src/integrations.ts';
import { createServer } from '../src/server.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-integrations-'));
const shared = path.join(dir, 'shared');
const outside = path.join(dir, 'outside');
fs.mkdirSync(path.join(shared, 'Books', 'Deep', 'Deeper'), { recursive: true });
fs.mkdirSync(outside);
fs.writeFileSync(path.join(outside, 'secret.pdf'), 'secret');
fs.writeFileSync(path.join(shared, 'Paper.pdf'), '%PDF-paper');
fs.writeFileSync(path.join(shared, 'notes.txt'), 'not something the tablet can import');
fs.writeFileSync(path.join(shared, '.hidden.pdf'), 'hidden');
fs.writeFileSync(path.join(shared, 'Books', 'Novel.EPUB'), 'epub');
fs.writeFileSync(path.join(shared, 'Books', 'Deep', 'Deeper', 'Far.pdf'), '%PDF-far');
fs.symlinkSync(outside, path.join(shared, 'link'), 'junction'); // a junction needs no rights on Windows

const config = loadConfig(path.join(dir, 'data'));
config.integrations = [
  { name: 'Shelf', provider: 'folder', path: shared },
  { name: 'Broken', provider: 'folder', path: 'relative/path' },
];
const app = createServer(config);
let base = '';
let token = '';

before(async () => {
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
  const device = await (await fetch(`${base}/token/json/2/device/new`, {
    method: 'POST', body: JSON.stringify({ code: app.auth.newCode(), deviceID: 'tablet', deviceDesc: 'x' }),
  })).text();
  token = await (await fetch(`${base}/token/json/2/user/new`, {
    method: 'POST', headers: { Authorization: `Bearer ${device}` },
  })).text();
});
after(async () => {
  await app.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const call = (url: string, init: RequestInit = {}) =>
  fetch(base + url, { ...init, headers: { Authorization: `Bearer ${token}` } });
const json = async (url: string): Promise<any> => {
  const res = await call(url);
  assert.equal(res.status, 200, url);
  return res.json();
};
const storage = async () => {
  const { integrations } = await json('/integrations/v2/instances');
  return `/integrations/v2/storage/${integrations[0].id}`;
};
const named = (list: any[], name: string) => list.find((entry) => entry.name === name);

describe('integrations', () => {
  test('lists the configured folders, and only those that are usable', async () => {
    const { integrations } = await json('/integrations/v2/instances');
    assert.equal(integrations.length, 1);
    assert.equal(integrations[0].name, 'Shelf');
    assert.equal(integrations[0].providerType, 'Storage');
    assert.deepEqual(integrations[0].issues, []);
  });

  test('needs a user token', async () => {
    assert.equal((await fetch(`${base}/integrations/v2/instances`)).status, 401);
  });

  test('browses one level, leaving deeper folders unread', async () => {
    const root = await json(`${await storage()}/folders/root?folderDepth=1`);
    assert.equal(root.id, 'root');
    assert.deepEqual(root.files.map((f: any) => f.name), ['Paper']);
    assert.deepEqual(root.subFolders.map((f: any) => f.name), ['Books']); // not the link
    assert.equal(root.subFolders[0].files, null);
    assert.equal(root.subFolders[0].subFolders, null);
    const paper = root.files[0];
    assert.equal(paper.providedFileType, 'application/pdf');
    assert.deepEqual(paper.supportedFileTypes, ['application/pdf']);
    assert.equal(paper.size, 10);
    assert.ok(!Number.isNaN(Date.parse(paper.dateChanged)));

    const two = await json(`${await storage()}/folders/root?folderDepth=2`);
    assert.deepEqual(two.subFolders[0].files.map((f: any) => f.providedFileType), ['application/epub+zip']);
    assert.equal(two.subFolders[0].subFolders[0].files, null);
  });

  test('downloads a file, and describes it', async () => {
    const at = await storage();
    const root = await json(`${at}/folders/root`);
    const id = root.files[0].id;
    assert.equal(await (await call(`${at}/files/${id}`)).text(), '%PDF-paper');
    assert.deepEqual(await json(`${at}/files/${id}/metadata`), { id, name: 'Paper', thumbnail: '' });
  });

  test('gives the folders leading to an entry', async () => {
    const at = await storage();
    const two = await json(`${at}/folders/root?folderDepth=4`);
    const deeper = two.subFolders[0].subFolders[0].subFolders[0];
    const tree = await json(`${at}/tree/${deeper.id}`);
    const down = tree.subFolders[0].subFolders[0].subFolders[0];
    assert.equal(down.id, deeper.id);
    assert.deepEqual(down.files.map((f: any) => f.name), ['Far']);
  });

  test('stores an export without overwriting, under a safe name', async () => {
    const at = await storage();
    const books = named((await json(`${at}/folders/root`)).subFolders, 'Books').id;
    const upload = async (name: string) => {
      const res = await call(`${at}/files/${books}?name=${encodeURIComponent(name)}&fileType=pdf`,
        { method: 'POST', body: '%PDF-export' });
      assert.equal(res.status, 200);
      return (await res.json() as any).name;
    };
    assert.equal(await upload('My notes'), 'My notes');
    assert.equal(await upload('My notes.pdf'), 'My notes (2)');
    assert.equal(await upload('../../escape'), 'escape');
    assert.equal(fs.readFileSync(path.join(shared, 'Books', 'My notes.pdf'), 'utf8'), '%PDF-export');
    assert.ok(fs.existsSync(path.join(shared, 'Books', 'escape.pdf')));
    assert.ok(!fs.existsSync(path.join(dir, 'escape.pdf')));
  });

  test('refuses what it should', async () => {
    const at = await storage();
    const post = (url: string, body = 'x') => call(url, { method: 'POST', body });
    assert.equal((await post(`${at}/files/root?name=x&fileType=exe`)).status, 400);
    assert.equal((await post(`${at}/files/root?name=x&fileType=pdf`, '')).status, 400);
    assert.equal((await post(`${at}/files/${'0'.repeat(32)}?name=x&fileType=pdf`)).status, 404);
    for (const url of [`${at}/files/${'0'.repeat(32)}`, `${at}/folders/${'0'.repeat(32)}`, `${at}/files/root`,
      `/integrations/v2/storage/${'0'.repeat(32)}/folders/root`, `${at}/files/..%2F..%2Foutside%2Fsecret.pdf`])
      assert.equal((await call(url)).status, 404, url);
  });

  test('notices files added after it started', async () => {
    const at = await storage();
    fs.mkdirSync(path.join(shared, 'New'));
    const fresh = named((await json(`${at}/folders/root`)).subFolders, 'New');
    assert.deepEqual((await json(`${at}/folders/${fresh.id}`)).files, []);
  });

  test('names are safe on Windows', () => {
    assert.equal(safeName('a:b/c?'), 'a b c');
    assert.equal(safeName('CON'), '_CON');
    assert.equal(safeName(' .. '), 'Untitled');
  });
});
