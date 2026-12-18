import assert from 'node:assert/strict';
import fs from 'node:fs';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { isAddress } from '../src/mail.ts';
import { createServer } from '../src/server.ts';

/** A pretend mail server: it says yes to everything and keeps what it was sent. */
const sent: { commands: string[]; data: string }[] = [];
const smtp = net.createServer((socket) => {
  const mail = { commands: [] as string[], data: '' };
  let buffered = '';
  let inData = false;
  socket.write('220 hello\r\n');
  socket.on('data', (chunk) => {
    buffered += chunk;
    for (;;) {
      const end = buffered.indexOf(inData ? '\r\n.\r\n' : '\r\n');
      if (end < 0) return;
      const line = buffered.slice(0, end);
      buffered = buffered.slice(end + (inData ? 5 : 2));
      if (inData) { inData = false; mail.data = line; sent.push(mail); socket.write('250 kept\r\n'); continue; }
      mail.commands.push(line);
      if (line === 'DATA') { inData = true; socket.write('354 go on\r\n'); }
      else if (line.startsWith('AUTH')) socket.write('235 in\r\n');
      else if (line.startsWith('EHLO')) socket.write('250-pretend\r\n250 AUTH PLAIN\r\n');
      else socket.write('250 ok\r\n');
    }
  });
});

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-share-'));
let app: ReturnType<typeof createServer>;
let base = '';
let token = '';

before(async () => {
  await new Promise<void>((resolve) => smtp.listen(0, '127.0.0.1', resolve));
  app = createServer({ ...loadConfig(dir), publicHost: 'sync.example.com',
    smtp: { host: '127.0.0.1', port: (smtp.address() as AddressInfo).port, user: 'me@example.com', password: 'pw' } });
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
  const device = await (await fetch(`${base}/token/json/2/device/new`, {
    method: 'POST', body: JSON.stringify({ code: app.auth.newCode(), deviceID: 't', deviceDesc: 'tablet' }),
  })).text();
  token = await (await fetch(`${base}/token/json/2/user/new`,
    { method: 'POST', headers: { Authorization: `Bearer ${device}` } })).text();
});
after(async () => {
  await app.close();
  smtp.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const post = (url: string, form: FormData, bearer = token) =>
  fetch(base + url, { method: 'POST', body: form, headers: bearer ? { Authorization: `Bearer ${bearer}` } : {} });

const png = Buffer.concat([Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]), Buffer.from('page')]);
const picture = (data: Buffer) => new Blob([new Uint8Array(data)], { type: 'image/png' });

function email(fields: Record<string, string> = {}) {
  const form = new FormData();
  for (const [name, value] of Object.entries({
    'reply-to': 'owner@localhost', to: 'a@example.com, b@example.org', subject: 'Notes – café',
    html: '<p>here</p>', ...fields,
  })) form.append(name, value);
  form.append('attachment', new Blob(['%PDF-1.7 pretend'], { type: 'application/pdf' }), 'Ünit 1.pdf');
  return form;
}

describe('send by email', () => {
  test('mails the files to every recipient', async () => {
    assert.equal((await post('/share/v1/email', email())).status, 200);
    const mail = sent.at(-1)!;
    assert.deepEqual(mail.commands.filter((c) => c.startsWith('RCPT')),
      ['RCPT TO:<a@example.com>', 'RCPT TO:<b@example.org>']);
    assert.match(mail.data, /^From: me@example\.com\r\n/);
    assert.match(mail.data, /Subject: =\?utf-8\?B\?/);
    assert.ok(!/Reply-To/.test(mail.data), 'an address that cannot exist is left out');
    assert.match(mail.data, /filename\*=utf-8''%C3%9Cnit%201\.pdf/);
    assert.ok(mail.data.includes(Buffer.from('%PDF-1.7 pretend').toString('base64')));
  });

  test('refuses strangers, bad addresses and header tricks', async () => {
    const before = sent.length;
    assert.equal((await post('/share/v1/email', email(), '')).status, 401);
    assert.equal((await post('/share/v1/email', email({ to: 'nobody' }))).status, 400);
    assert.equal((await post('/share/v1/email', email({ to: 'a@example.com>\r\nDATA' }))).status, 400);
    assert.equal(sent.length, before);
    assert.ok(!isAddress('a@b.co\r\nBcc: c@d.co'));
  });

  test('a line break in the subject adds no header', async () => {
    assert.equal((await post('/share/v1/email', email({ subject: 'hi\r\nBcc: x@example.com' }))).status, 200);
    assert.ok(!/^Bcc:/m.test(sent.at(-1)!.data));
  });
});

describe('share as a link', () => {
  const form = (data = png) => {
    const f = new FormData();
    f.append('metadata', JSON.stringify({ DocID: 'd', MailList: [], Pages: ['p'] }));
    f.append('page', picture(data), 'p.png');
    return f;
  };

  test('gives a link that shows the page to anyone who has it', async () => {
    const reply = await post('/share/v1/link', form());
    assert.equal(reply.status, 200);
    const { link, url } = await reply.json() as { link: string; url: string };
    assert.equal(link, url);
    assert.match(link, /^https:\/\/sync\.example\.com\/s\/[A-Za-z0-9_-]{24}$/);
    const page = await fetch(base + new URL(link).pathname);
    assert.equal(page.headers.get('content-type'), 'image/png');
    assert.deepEqual(Buffer.from(await page.arrayBuffer()), png);
    assert.equal((await fetch(`${base}/s/${'x'.repeat(24)}`)).status, 404);
  });

  test('an old link stops working', async () => {
    const { link } = await (await post('/share/v1/link', form())).json() as { link: string };
    const file = path.join(dir, 'shares', `${link.split('/s/')[1]}.png`);
    const old = new Date(Date.now() - 31 * 86_400_000);
    fs.utimesSync(file, old, old);
    assert.equal((await fetch(base + new URL(link).pathname)).status, 404);
    assert.ok(!fs.existsSync(file));
  });

  test('takes only pictures, and only from a paired device', async () => {
    assert.equal((await post('/share/v1/link', form(Buffer.from('<script>')))).status, 400);
    assert.equal((await post('/share/v1/link', form(), '')).status, 401);
  });
});
