import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import { loadConfig } from '../src/config.ts';
import { ROOM_TTL, Rooms } from '../src/screenshare.ts';
import { createServer } from '../src/server.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-share-'));
const app = createServer(loadConfig(dir));
const sockets: WebSocket[] = [];
let base = '';

before(async () => {
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `127.0.0.1:${(app.server.address() as AddressInfo).port}`;
});
after(async () => {
  for (const socket of sockets) socket.close();
  await app.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

/** A paired device listening on the notification socket. */
async function device(id: string) {
  const token = app.auth.pair(app.auth.newCode(), id, id)!;
  const user = app.auth.userToken(app.auth.verify(token, 'device')!['device-id']);
  const socket = new WebSocket(`ws://${base}/notifications/ws/json/1`,
    { headers: { Authorization: `Bearer ${user}` } } as unknown as string[]);
  sockets.push(socket);
  const inbox: any[] = [];
  let wake = () => {};
  socket.onmessage = (event) => { inbox.push(JSON.parse(String(event.data)).message); wake(); };
  await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = reject; });
  return {
    id,
    inbox,
    async next() {
      while (!inbox.length) await new Promise<void>((resolve) => { wake = resolve; });
      return inbox.shift();
    },
    async call(method: string, url: string, body?: unknown) {
      const res = await fetch(`http://${base}/screenshare/v1${url}`, {
        method, body: body === undefined ? undefined : JSON.stringify(body),
        headers: { Authorization: `Bearer ${user}` },
      });
      return { status: res.status, body: await res.json().catch(() => null) as any };
    },
  };
}

const decode = (message: any) => JSON.parse(Buffer.from(message.data, 'base64').toString('utf8'));

test('a tablet offers its screen and a viewer negotiates with it', async () => {
  const tablet = await device('tablet');
  const viewer = await device('viewer');
  const other = await device('other');

  assert.equal((await viewer.call('POST', '/rooms/join-active', {})).status, 404);
  const room = (await tablet.call('POST', '/rooms')).body;
  assert.deepEqual(room.iceServers, []);
  assert.deepEqual((await viewer.next()).attributes,
    { event: 'ScreenshareRoomCreated', sourceDeviceID: 'tablet', roomId: room.roomId });
  await other.next();
  assert.equal((await tablet.call('POST', '/rooms/join-active')).status, 404); // not its own

  const joined = await viewer.call('POST', '/rooms/join-active', {});
  assert.deepEqual(joined.body, room);
  assert.equal((await viewer.call('POST', `/rooms/${room.roomId}/keepalive`, {})).status, 200);

  await viewer.call('POST', `/rooms/${room.roomId}/messages/broadcast`, { payload: { type: 'request-offer' } });
  const asked = await tablet.next();
  assert.equal(asked.attributes.event, 'ScreenshareMessage');
  assert.equal(asked.attributes.sourceDeviceID, 'viewer');
  assert.deepEqual(decode(asked), { type: 'request-offer' });

  const offer = { type: 'webtrc', payload: { type: 'offer', description: 'v=0\r\n' } };
  const sent = await tablet.call('POST', `/rooms/${room.roomId}/messages/direct`,
    { targetClientId: asked.attributes.sourceDeviceID, payload: offer });
  assert.equal(sent.status, 200);
  const got = await viewer.next();
  assert.equal(got.attributes.sourceDeviceID, 'tablet');
  assert.deepEqual(decode(got), offer);

  // a device that did not join can neither write into the room nor be written to
  const url = `/rooms/${room.roomId}/messages`;
  assert.equal((await other.call('POST', `${url}/broadcast`, { payload: {} })).status, 403);
  assert.equal((await tablet.call('POST', `${url}/direct`, { targetClientId: 'other', payload: {} })).status, 404);
  assert.equal((await tablet.call('POST', `${url}/broadcast`, {})).status, 400);
  assert.equal(other.inbox.length, 0);

  // a viewer leaving keeps the room; the tablet closing it ends it
  await viewer.call('DELETE', `/rooms/${room.roomId}`);
  assert.equal((await tablet.call('GET', `/rooms/${room.roomId}`)).status, 200);
  await tablet.call('DELETE', `/rooms/${room.roomId}`);
  assert.equal((await tablet.call('POST', `/rooms/${room.roomId}/keepalive`, {})).status, 404);
  assert.equal((await viewer.call('POST', '/rooms/join-active', {})).status, 404);
});

test('screen share needs a login', async () => {
  for (const url of ['/rooms', '/rooms/join-active'])
    assert.equal((await fetch(`http://${base}/screenshare/v1${url}`, { method: 'POST' })).status, 401);
});

test('a room lasts while its tablet is heard from, and a new one replaces it', () => {
  let time = 0;
  const rooms = new Rooms(() => time);
  const room = rooms.create('tablet');
  time += ROOM_TTL;
  rooms.touch(room, 'viewer'); // does not count
  rooms.touch(room, 'tablet');
  time += ROOM_TTL;
  assert.equal(rooms.active('viewer'), room);
  time += 1;
  assert.equal(rooms.active('viewer'), undefined);
  const first = rooms.create('tablet');
  const second = rooms.create('tablet');
  assert.equal(rooms.get(first.id), undefined);
  assert.equal(rooms.active('viewer'), second);
});
