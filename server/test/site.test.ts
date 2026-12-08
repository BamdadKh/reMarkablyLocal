import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { createServer } from '../src/server.ts';
import { page } from './rmfile.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-site-'));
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

const api = (action: string, body?: object, cookie = '', headers: Record<string, string> = {}) =>
  fetch(`${base}/site/api/${action}`, {
    method: body ? 'POST' : 'GET',
    body: body && JSON.stringify(body),
    headers: { ...(body && { 'Content-Type': 'application/json' }), ...(cookie && { Cookie: cookie }), ...headers },
  });

async function signIn() {
  const reply = await api('login', { password: 'correct horse' });
  assert.equal(reply.status, 200);
  const cookie = reply.headers.get('set-cookie')!;
  assert.match(cookie, /HttpOnly/);
  assert.match(cookie, /SameSite=Strict/);
  return cookie.split(';')[0];
}

describe('web site', () => {
  test('pages are served, with a strict content policy', async () => {
    for (const page of ['/', '/pair?code=ABC', '/device/browser/connect']) {
      const reply = await fetch(base + page);
      assert.equal(reply.status, 200);
      assert.match(reply.headers.get('content-type')!, /text\/html/);
      assert.match(reply.headers.get('content-security-policy')!, /default-src 'self'/);
    }
    assert.equal((await fetch(`${base}/site/site.js`)).status, 200);
  });

  test('nothing works without the password, and there is none until the owner sets one', async () => {
    assert.deepEqual(await (await api('state')).json(), { signedIn: false, passwordSet: false });
    assert.equal((await api('login', { password: '' })).status, 401);
    app.web.setPassword('correct horse');
    assert.equal((await api('login', { password: 'wrong' }, '', { 'cf-connecting-ip': '5.5.5.5' })).status, 401);
    for (const action of ['code', 'approve', 'revoke']) assert.equal((await api(action, {})).status, 401);
    assert.equal((await api('code', {}, 'rml_session=forged.token.here')).status, 401);
  });

  test('signed in: make a desktop code, approve a tablet, unpair', async () => {
    app.web.setPassword('correct horse');
    const cookie = await signIn();
    const state: any = await (await api('state', undefined, cookie)).json();
    assert.equal(state.signedIn, true);

    const { code }: any = await (await api('code', {}, cookie)).json();
    const paired = await fetch(`${base}/token/json/2/device/new`, {
      method: 'POST', body: JSON.stringify({ code, deviceID: 'web-desktop', deviceDesc: 'desktop-windows' }),
    });
    assert.equal(paired.status, 200);

    const flow: any = await (await fetch(`${base}/token/oauth/device/code`, {
      method: 'POST', body: 'client_id=web-tablet',
    })).json();
    assert.equal((await (await api('state', undefined, cookie)).json() as any).waiting, 1);
    assert.equal((await api('approve', { code: 'nottheone' }, cookie)).status, 404);
    assert.equal((await api('approve', { code: flow.user_code.toLowerCase() }, cookie)).status, 200);

    const devices = (await (await api('state', undefined, cookie)).json() as any).devices;
    assert.ok(devices.some((d: any) => d.id === 'web-desktop' && !d.revoked));
    assert.equal((await api('revoke', { id: 'web-desktop' }, cookie)).status, 200);
    assert.equal(app.auth.verify(await paired.text(), 'device'), null);
  });

  test('a new password signs every browser out', async () => {
    app.web.setPassword('correct horse');
    const cookie = await signIn();
    app.web.setPassword('battery staple');
    assert.equal((await api('code', {}, cookie)).status, 401);
  });

  test('requests from other sites are refused', async () => {
    app.web.setPassword('correct horse');
    const cookie = await signIn();
    const form = await fetch(`${base}/site/api/code`, {
      method: 'POST', body: 'x=1', headers: { 'Content-Type': 'application/x-www-form-urlencoded', Cookie: cookie },
    });
    assert.equal(form.status, 415);
    assert.equal((await api('code', {}, cookie, { Origin: 'https://evil.example' })).status, 403);
  });

  test('guessing the password is rate limited', async () => {
    let status = 0;
    for (let i = 0; i < 7; i++)
      status = (await api('login', { password: `guess${i}` }, '', { 'cf-connecting-ip': '7.7.7.7' })).status;
    assert.equal(status, 429);
  });

  test('the library: folders, documents, pages as pictures, the PDF itself', async () => {
    const lib = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-lib-'));
    const write = (name: string, data: string | Buffer) => {
      fs.mkdirSync(path.dirname(path.join(lib, name)), { recursive: true });
      fs.writeFileSync(path.join(lib, name), data);
    };
    const meta = (name: string, type: string, parent = '', extra = {}) =>
      JSON.stringify({ visibleName: name, type, parent, lastModified: '1765200000000', ...extra });
    write('f1.metadata', meta('School', 'CollectionType'));
    write('n1.metadata', meta('Chem <b>notes</b>', 'DocumentType', 'f1', { pinned: true }));
    write('n1.content', JSON.stringify({ fileType: 'notebook', cPages: { pages: [
      { id: 'p2', idx: { value: 'bb' } }, { id: 'p1', idx: { value: 'ba' } }, { id: 'gone', idx: { value: 'bc' }, deleted: { value: 1 } }] } }));
    write('n1/p1.rm', page([{ points: [[0, 100], [50, 150]] }]));
    write('d1.metadata', meta('Paper', 'DocumentType', 'trash'));
    write('d1.content', JSON.stringify({ fileType: 'pdf', pages: ['q1'] }));
    write('d1.pdf', '%PDF-1.4 test');
    app.storage.importLibrary(lib, 3);
    fs.rmSync(lib, { recursive: true, force: true });

    app.web.setPassword('correct horse');
    const cookie = await signIn();
    assert.equal((await api('library')).status, 401);
    const { items }: any = await (await api('library', undefined, cookie)).json();
    const byId = Object.fromEntries(items.map((i: any) => [i.id, i]));
    assert.equal(byId.f1.kind, 'folder');
    assert.equal(byId.f1.pages, 1, 'items in the folder');
    assert.deepEqual([byId.n1.parent, byId.n1.pages, byId.n1.favorite, byId.n1.firstPage], ['f1', 2, true, 'p1']);
    assert.equal(byId.d1.parent, 'trash');

    const doc: any = await (await api('documents/n1', undefined, cookie)).json();
    assert.deepEqual(doc.pageList.map((p: any) => p.id), ['p1', 'p2']);
    const svg = await fetch(`${base}/site/api/documents/n1/pages/p1.svg`, { headers: { Cookie: cookie } });
    assert.equal(svg.headers.get('content-type'), 'image/svg+xml');
    assert.match(await svg.text(), /M0 100L50 150/);
    const blank = await fetch(`${base}/site/api/documents/n1/pages/p2.svg`, { headers: { Cookie: cookie } });
    assert.match(await blank.text(), /^<svg[^>]*><\/svg>$/);
    assert.equal((await fetch(`${base}/site/api/documents/n1/pages/p1.svg`)).status, 401);

    const pdf = await fetch(`${base}/site/api/documents/d1/original`, { headers: { Cookie: cookie } });
    assert.equal(pdf.headers.get('content-type'), 'application/pdf');
    assert.equal(await pdf.text(), '%PDF-1.4 test');
    assert.equal((await api('documents/nope', undefined, cookie)).status, 404);
    assert.equal((await api('documents/n1/original', undefined, cookie)).status, 404);
  });
});
