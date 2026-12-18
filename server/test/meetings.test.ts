// The calendar and messaging integrations, against a pretend calendar server and mail server.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { createServer } from '../src/server.ts';

const stamp = (hours: number) =>
  new Date(Date.now() + hours * 3_600_000).toISOString().replace(/[-:]|\.\d+/g, '');
const ics = ['BEGIN:VCALENDAR', 'BEGIN:VEVENT', 'UID:one', `DTSTART:${stamp(2)}`, `DTEND:${stamp(3)}`,
  'SUMMARY:Review', 'ATTENDEE;PARTSTAT=ACCEPTED:mailto:owner@localhost', 'END:VEVENT', 'END:VCALENDAR'].join('\r\n');

const asked: { method: string; url: string; auth: string; depth: string; body: string }[] = [];
const calendars = http.createServer(async (req, res) => {
  let body = '';
  for await (const chunk of req) body += chunk;
  asked.push({ method: req.method!, url: req.url!, auth: req.headers.authorization ?? '',
    depth: String(req.headers.depth ?? ''), body });
  if (req.url === '/secret.ics') return res.end(ics);
  if (req.url === '/dav/') return res.writeHead(207).end(
    `<d:multistatus xmlns:d="DAV:"><d:response><C:calendar-data xmlns:C="urn:ietf:params:xml:ns:caldav">${ics}`
    + '</C:calendar-data></d:response></d:multistatus>');
  if (req.url === '/page.html') return res.end('<html>sign in</html>');
  res.writeHead(403).end();
});

const sent: { to: string[]; data: string }[] = [];
const smtp = net.createServer((socket) => {
  const mail = { to: [] as string[], data: '' };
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
      if (line.startsWith('RCPT')) mail.to.push(line.slice(9, -1));
      if (line === 'DATA') { inData = true; socket.write('354 go on\r\n'); }
      else socket.write(line.startsWith('AUTH') ? '235 in\r\n' : '250 ok\r\n');
    }
  });
});

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-meetings-'));
const logged: string[] = [];
let app: ReturnType<typeof createServer>;
let base = '';
let token = '';
let instances: any[] = [];

before(async () => {
  await new Promise<void>((resolve) => calendars.listen(0, '127.0.0.1', resolve));
  await new Promise<void>((resolve) => smtp.listen(0, '127.0.0.1', resolve));
  const at = `http://127.0.0.1:${(calendars.address() as AddressInfo).port}`;
  app = createServer({
    ...loadConfig(dir),
    smtp: { host: '127.0.0.1', port: (smtp.address() as AddressInfo).port, user: 'me@example.com', password: 'pw' },
    integrations: [
      { name: 'Work', provider: 'ics', url: `${at}/secret.ics` },
      { name: 'Home', provider: 'caldav', url: `${at}/dav/`, user: 'me', password: 'app-password' },
      { name: 'Refused', provider: 'ics', url: `${at}/private-token.ics` },
      { name: 'Page', provider: 'ics', url: `${at}/page.html` },
      { name: 'To myself', provider: 'email' },
      { name: 'Team', provider: 'email', to: ['a@example.com', 'b@example.org'] },
      { name: 'Broken', provider: 'email', to: 'not an address' },
      { name: 'Also broken', provider: 'ics', url: 'file:///etc/passwd' },
    ],
  }, (line) => logged.push(line));
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
  const device = await (await fetch(`${base}/token/json/2/device/new`, {
    method: 'POST', body: JSON.stringify({ code: app.auth.newCode(), deviceID: 't', deviceDesc: 'tablet' }),
  })).text();
  token = await (await fetch(`${base}/token/json/2/user/new`,
    { method: 'POST', headers: { Authorization: `Bearer ${device}` } })).text();
  instances = ((await (await call('/integrations/v2/instances')).json()) as any).integrations;
});
after(async () => {
  await app.close();
  calendars.close();
  smtp.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const call = (url: string, init: RequestInit = {}) =>
  fetch(base + url, { ...init, headers: { Authorization: `Bearer ${token}`, ...init.headers } });
const id = (name: string) => instances.find((i) => i.name === name).id;
const events = (name: string) => call(`/integrations/v2/calendars/${id(name)}/events?source=test`);
const png = Buffer.from('\x89PNG\r\n\x1a\npage', 'latin1');

/** The request as the tablet's program builds it: the JSON part has a type and no file name. */
function message(name: string, title = 'Meeting – notes', picture = png) {
  const data = JSON.stringify({ destinations: [], documentId: 'doc', title, pageId: 'page' });
  const body = Buffer.concat([
    Buffer.from('--edge\r\nContent-Disposition: form-data; name="data"\r\nContent-Type: application/json\r\n\r\n'
      + `${data}\r\n--edge\r\nContent-Disposition: form-data; name="attachment"; filename="reMarkable.png"\r\n`
      + 'Content-Type: image/png\r\n\r\n'),
    picture,
    Buffer.from('\r\n--edge--\r\n'),
  ]);
  return call(`/integrations/v2/messaging/${id(name)}/message`,
    { method: 'POST', body: new Uint8Array(body), headers: { 'Content-Type': 'multipart/form-data; boundary=edge' } });
}

test('the tablet is told which kind each integration is, and broken ones are left out', () => {
  assert.deepEqual(instances.map((i) => [i.name, i.providerType, i.provider]), [
    ['Work', 'Calendar', 'ics'], ['Home', 'Calendar', 'caldav'], ['Refused', 'Calendar', 'ics'],
    ['Page', 'Calendar', 'ics'], ['To myself', 'Messaging', 'email'], ['Team', 'Messaging', 'email']]);
  assert.match(logged.join('\n'), /Broken ignored[\s\S]*Also broken ignored/);
});

describe('calendar', () => {
  test('events from an ICS address', async () => {
    const res = await events('Work');
    assert.equal(res.status, 200);
    const { events: [first] } = await res.json() as any;
    assert.equal(first.title, 'Review');
    assert.equal(first.responseStatus, 'accepted');
    assert.match(first.id, /^[0-9a-f]{32}$/);
  });

  test('events from a CalDAV calendar, with the password', async () => {
    const res = await events('Home');
    assert.equal(res.status, 200);
    assert.equal((await res.json() as any).events.length, 1);
    const request = asked.at(-1)!;
    assert.equal(request.method, 'REPORT');
    assert.equal(request.depth, '1');
    assert.equal(request.auth, `Basic ${Buffer.from('me:app-password').toString('base64')}`);
    assert.match(request.body, /<c:time-range start="\d{8}T\d{6}Z" end="\d{8}T\d{6}Z"\/>/);
  });

  test('a calendar that cannot be read is an error, and its address stays out of the log', async () => {
    assert.equal((await events('Refused')).status, 502);
    assert.equal((await events('Page')).status, 502);
    assert.match(logged.join('\n'), /Refused: the calendar could not be read: .*403/);
    assert.doesNotMatch(logged.join('\n'), /private-token|secret\.ics|app-password/);
  });

  test('only a calendar, and only for a paired device', async () => {
    assert.equal((await events('Team')).status, 404);
    assert.equal((await fetch(`${base}/integrations/v2/calendars/${id('Work')}/events`)).status, 401);
  });
});

describe('messaging', () => {
  test('a page is mailed to yourself', async () => {
    const res = await message('To myself');
    assert.equal(res.status, 200);
    assert.deepEqual(sent.at(-1)!.to, ['me@example.com']);
    assert.match(sent.at(-1)!.data, /Subject: =\?utf-8\?B\?/);
    assert.match(sent.at(-1)!.data, /filename="reMarkable\.png"/);
    assert.ok(sent.at(-1)!.data.includes(png.toString('base64')));
  });

  test('or to the addresses named', async () => {
    assert.equal((await message('Team', '')).status, 200);
    assert.deepEqual(sent.at(-1)!.to, ['a@example.com', 'b@example.org']);
    assert.match(sent.at(-1)!.data, /Subject: A page from my reMarkable/);
  });

  test('nothing but a picture is mailed', async () => {
    const before = sent.length;
    assert.equal((await message('Team', 'x', Buffer.from('MZ program'))).status, 400);
    assert.equal(sent.length, before);
    assert.equal((await message('Work')).status, 404);
  });
});
