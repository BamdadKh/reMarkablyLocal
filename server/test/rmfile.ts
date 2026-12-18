// Writes small version 6 pages for the tests: a layer group holding strokes.
const varuint = (n: number) => {
  const out: number[] = [];
  do { let b = n & 0x7f; n = Math.floor(n / 128); if (n) b |= 0x80; out.push(b); } while (n);
  return Buffer.from(out);
};
const tag = (index: number, kind: number) => varuint(index * 16 + kind);
const id = (index: number, [a, b]: [number, number]) => Buffer.concat([tag(index, 0xf), Buffer.from([a]), varuint(b)]);
const u32 = (index: number, v: number) => { const b = Buffer.alloc(4); b.writeUInt32LE(v); return Buffer.concat([tag(index, 4), b]); };
const f32 = (index: number, v: number) => { const b = Buffer.alloc(4); b.writeFloatLE(v); return Buffer.concat([tag(index, 4), b]); };
const f64 = (index: number, v: number) => { const b = Buffer.alloc(8); b.writeDoubleLE(v); return Buffer.concat([tag(index, 8), b]); };
const sub = (index: number, ...parts: Buffer[]) => {
  const body = Buffer.concat(parts);
  const len = Buffer.alloc(4);
  len.writeUInt32LE(body.length);
  return Buffer.concat([tag(index, 0xc), len, body]);
};
const block = (type: number, version: number, ...parts: Buffer[]) => {
  const body = Buffer.concat(parts);
  const head = Buffer.alloc(8);
  head.writeUInt32LE(body.length);
  head[6] = version;
  head[7] = type;
  return Buffer.concat([head, body]);
};

export interface TestStroke { tool?: number; color?: number; points: [number, number][]; deleted?: boolean }

export function page(strokes: TestStroke[], { hiddenLayer = false } = {}) {
  const header = Buffer.from('reMarkable .lines file, version=6'.padEnd(43, ' '), 'latin1');
  const layer: [number, number] = [0, 11];
  const blocks = [
    block(0x01, 1, id(1, layer), id(2, [0, 0]), Buffer.concat([tag(3, 1), Buffer.from([1])]), sub(4, id(1, [0, 1]))),
    block(0x02, 2, id(1, layer),
      sub(2, id(1, [0, 0]), sub(2, varuint(7), Buffer.from([1]), Buffer.from('Layer 1'))),
      sub(3, id(1, [0, 0]), Buffer.concat([tag(2, 1), Buffer.from([hiddenLayer ? 0 : 1])]))),
    block(0x04, 1, id(1, [0, 1]), id(2, [0, 13]), id(3, [0, 0]), id(4, [0, 0]), u32(5, 0), sub(6, Buffer.from([2]), id(2, layer))),
  ];
  let left: [number, number] = [0, 0];
  strokes.forEach((s, i) => {
    const me: [number, number] = [1, 100 + i];
    const points = Buffer.concat(s.points.map(([x, y]) => {
      const b = Buffer.alloc(14);
      b.writeFloatLE(x, 0);
      b.writeFloatLE(y, 4);
      b.writeUInt16LE(0, 8);
      b.writeUInt16LE(8, 10); // width 2
      b[12] = 0;
      b[13] = 200;
      return b;
    }));
    const value = s.deleted ? Buffer.alloc(0) : sub(6, Buffer.from([3]),
      u32(1, s.tool ?? 17), u32(2, s.color ?? 0), f64(3, 2), f32(4, 0), sub(5, points), id(6, [0, 1]));
    blocks.push(block(0x05, 2, id(1, layer), id(2, me), id(3, left), id(4, [0, 0]), u32(5, s.deleted ? 1 : 0), value));
    left = me;
  });
  return Buffer.concat([header, ...blocks]);
}

/** A typed run: its first character's id, what it follows, and its text (or how much of it was deleted). */
export interface TestRun { at: number; after?: number; before?: number; text?: string; deleted?: number }

/** A page holding only typed text: the root text block, as the desktop app writes it. */
export function textPage(runs: TestRun[]) {
  const header = Buffer.from('reMarkable .lines file, version=6'.padEnd(43, ' '), 'latin1');
  const ref = (n?: number): [number, number] => (n === undefined ? [0, 0] : [1, n]);
  const items = runs.map((r) => sub(0, id(2, [1, r.at]), id(3, ref(r.after)), id(4, ref(r.before)),
    u32(5, r.deleted ?? 0),
    ...(r.text === undefined ? [] : [sub(6, varuint(Buffer.byteLength(r.text)), Buffer.from([1]), Buffer.from(r.text))])));
  const pos = Buffer.alloc(16);
  const text = block(0x07, 1, id(1, [0, 0]),
    sub(2, sub(1, sub(1, varuint(items.length), ...items)), sub(2, sub(1, varuint(0)))),
    sub(3, pos), f32(4, 936));
  return Buffer.concat([header, text]);
}
