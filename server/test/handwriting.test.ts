import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, before, test } from 'node:test';
import type { AddressInfo } from 'node:net';
import zlib from 'node:zlib';
import { loadConfig } from '../src/config.ts';
import { draw, jiix, lineBoxes } from '../src/handwriting.ts';
import { createServer } from '../src/server.ts';

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-hw-'));
let seen = 0;
const app = createServer(loadConfig(dir), () => {}, async (png) => { seen = png.length; return 'hi there'; });
let base = '', token = '';

before(async () => {
  await new Promise<void>((resolve) => app.server.listen(0, '127.0.0.1', resolve));
  base = `http://127.0.0.1:${(app.server.address() as AddressInfo).port}`;
  const code = app.auth.newCode();
  const device = app.auth.pair(code, 'tablet', 'test')!;
  token = app.auth.userToken('tablet');
  assert.ok(device);
});
after(async () => {
  await app.close();
  fs.rmSync(dir, { recursive: true, force: true });
});

const post = (body: unknown, auth = token, accept = 'application/vnd.myscript.jiix') =>
  fetch(`${base}/convert/v1/handwriting`, {
    method: 'POST', body: JSON.stringify(body),
    headers: { Authorization: `Bearer ${auth}`, Accept: accept, 'Content-Type': 'application/json' },
  });
const request = { contentType: 'Text', strokeGroups: [{ strokes: [{ x: [0, 100], y: [0, 50] }] }] };

test('strokes are drawn as a grey PNG with ink on it', () => {
  const png = draw([{ x: [0, 100], y: [0, 0] }]);
  assert.equal(png.subarray(1, 4).toString(), 'PNG');
  const width = png.readUInt32BE(16), height = png.readUInt32BE(20);
  const data = zlib.inflateSync(png.subarray(41, 41 + png.readUInt32BE(33)));
  assert.equal(data.length, (width + 1) * height);
  assert.ok(data.includes(0, width + 1));
});

test('a conversion answers in JIIX, or as plain text when asked', async () => {
  const reply = await post(request);
  assert.equal(reply.status, 200);
  assert.equal(reply.headers.get('content-type'), 'application/vnd.myscript.jiix');
  assert.deepEqual(await reply.json(), jiix('hi there', 'Text'));
  assert.ok(seen > 0);
  assert.equal(await (await post(request, token, 'text/plain')).text(), 'hi there');
});

test('no token or no strokes is refused', async () => {
  assert.equal((await post(request, 'nonsense')).status, 401);
  assert.equal((await post({ strokeGroups: [] })).status, 400);
  assert.equal((await post({ strokeGroups: [{ strokes: [{ x: [1], y: [] }] }] })).status, 400);
});

test('the tablet gets text blocks with word boxes in millimetres', async () => {
  // as the tablet sends it: ten units to a page pixel, 2280 to the inch
  const reply: any = await (await post({ contentType: 'Raw Content', xDPI: 2280,
    strokeGroups: [{ strokes: [{ x: [0, 2280], y: [0, 570] }] }] })).json();
  assert.equal(reply.type, 'Raw Content');
  const [block] = reply.elements;
  assert.equal(block.type, 'Text');
  assert.deepEqual(block['bounding-box'], { x: 0, y: 0, width: 25.4, height: 6.35 });
  assert.deepEqual(block.words.map((w: any) => w.label), ['hi', ' ', 'there']);
  assert.equal(block.words[2]['bounding-box'].x, 9.525);
});

test('lines that overlap in height stay apart and in order', () => {
  const stroke = (top: number, bottom: number) => ({ x: [0, 10], y: [top, bottom] });
  // a dot high up, then two lines whose tall letters reach into each other
  const lines = lineBoxes([stroke(2, 3), stroke(0, 30), stroke(5, 35), stroke(22, 60), stroke(30, 62)], 2);
  assert.deepEqual(lines.map((l) => [l.top, l.bottom]), [[0, 35], [22, 62]]);
});
