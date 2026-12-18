// Draws a page (.rm "lines" file, version 6) as SVG, for the web site: handwriting, typed text and inserted
// pictures, over whatever background the caller gives (template or PDF page).
// Only reading: the format is described in ../../desktop-app/src/backend/rmlines.h, which this follows.
// Older files (version 3/5) are read too.
import { readRootText } from './rmtext.ts';
import type { RootText } from './rmtext.ts';
import { drawText } from './typedtext.ts';
import type { TextFont } from './typedtext.ts';

export interface Point { x: number; y: number; width: number; pressure: number; direction: number }
export interface Stroke { tool: number; color: number; argb?: number; thickness: number; points: Point[] }
export interface Highlight { color: number; argb?: number; rects: [number, number, number, number][] }
/** An inserted picture: the file next to the page, and x, y, u, v for each corner. */
export interface Image { file: string; vertices: number[] }
/** What moves a group of writing along with the typed text it is attached to. */
export interface Anchor { id?: string; x: number }
export interface Drawn { stroke?: Stroke; highlight?: Highlight; image?: Image; anchors: Anchor[] }
export interface Scene {
  width: number; height: number; strokes: Stroke[]; highlights: Highlight[];
  items: Drawn[]; // everything visible, in the order it is drawn
  text?: RootText;
}

export const PAGE_WIDTH = 1404;
export const PAGE_HEIGHT = 1872;
const HEADER = 43;

const Kind = { Byte1: 0x1, Byte4: 0x4, Byte8: 0x8, Length4: 0xc, Id: 0xf } as const;

export class Reader {
  data: Buffer;
  pos: number;
  end: number;
  ok = true;
  private stack: number[] = [];
  constructor(data: Buffer, pos = 0, end = data.length) { this.data = data; this.pos = pos; this.end = end; }

  private need(n: number) {
    if (!this.ok || this.end - this.pos < n) { this.ok = false; this.pos = this.end; return false; }
    return true;
  }
  u8() { return this.need(1) ? this.data[this.pos++] : 0; }
  u16() { if (!this.need(2)) return 0; const v = this.data.readUInt16LE(this.pos); this.pos += 2; return v; }
  u32() { if (!this.need(4)) return 0; const v = this.data.readUInt32LE(this.pos); this.pos += 4; return v; }
  f32() { if (!this.need(4)) return 0; const v = this.data.readFloatLE(this.pos); this.pos += 4; return v; }
  f64() { if (!this.need(8)) return 0; const v = this.data.readDoubleLE(this.pos); this.pos += 8; return v; }
  varuint() {
    let result = 0;
    let scale = 1;
    for (let i = 0; i < 10; i++) {
      const b = this.u8();
      if (!this.ok) return 0;
      result += (b & 0x7f) * scale;
      if (!(b & 0x80)) return result;
      scale *= 128;
    }
    this.ok = false;
    return 0;
  }
  bytes(length: number) {
    if (!this.need(length)) return Buffer.alloc(0);
    const value = this.data.subarray(this.pos, this.pos + length);
    this.pos += length;
    return value;
  }
  string(index: number) {
    this.begin(index);
    const length = this.varuint();
    this.u8();
    const value = this.bytes(length).toString('utf8');
    this.close();
    return value;
  }
  rawId() { const a = this.u8(); const b = this.varuint(); return `${a}:${b}`; }
  peek(index: number, kind: number) {
    if (!this.ok || this.pos >= this.end) return false;
    const save = this.pos;
    const tag = this.varuint();
    const okay = this.ok;
    this.pos = save;
    this.ok = true;
    return okay && Math.floor(tag / 16) === index && (tag & 0xf) === kind;
  }
  tag(index: number, kind: number) {
    if (!this.peek(index, kind)) { this.ok = false; this.pos = this.end; return false; }
    this.varuint();
    return true;
  }
  id(index: number) { return this.tag(index, Kind.Id) ? this.rawId() : '0:0'; }
  bool(index: number) { return this.tag(index, Kind.Byte1) ? this.u8() !== 0 : false; }
  int32(index: number) { return this.tag(index, Kind.Byte4) ? this.u32() : 0; }
  float(index: number) { return this.tag(index, Kind.Byte4) ? this.f32() : 0; }
  double(index: number) { return this.tag(index, Kind.Byte8) ? this.f64() : 0; }
  begin(index: number) {
    if (!this.tag(index, Kind.Length4)) return this.pos;
    const length = this.u32();
    const end = this.pos + length;
    if (end > this.end) { this.ok = false; this.pos = this.end; return this.pos; }
    this.stack.push(this.end);
    this.end = end;
    return end;
  }
  close() {
    if (!this.stack.length) return;
    if (this.ok) this.pos = this.end;
    this.end = this.stack.pop()!;
  }
  /** Skips the LWW timestamp that starts a last-writer-wins value. */
  lww() { this.id(1); }
}

interface Raw { kind: number; parent: string; id: string; left: string; right: string; deleted: boolean;
  stroke?: Stroke; highlight?: Highlight; group?: string; asset?: string; vertices?: number[] }

/** Orders one CRDT sequence by its left/right neighbours (the same rule as the desktop app). */
function order(items: Raw[]): Raw[] {
  const byId = new Map(items.map((item) => [item.id, item]));
  const after = new Map<string, Raw[]>(); // left neighbour -> items that follow it
  for (const item of items) {
    const left = byId.has(item.left) ? item.left : '';
    after.set(left, [...(after.get(left) ?? []), item]);
  }
  const out: Raw[] = [];
  const seen = new Set<string>();
  const visit = (key: string) => {
    for (const item of (after.get(key) ?? []).sort((a, b) => (a.id < b.id ? -1 : 1))) {
      if (seen.has(item.id)) continue;
      seen.add(item.id);
      out.push(item);
      visit(item.id);
    }
  };
  visit('');
  for (const item of items) if (!seen.has(item.id)) out.push(item); // cycles: keep what is left
  return out;
}

const emptyScene = (): Scene => ({ width: PAGE_WIDTH, height: PAGE_HEIGHT, strokes: [], highlights: [], items: [] });

function readV6(data: Buffer): Scene {
  const scene = emptyScene();
  const anchors = new Map<string, Anchor>(); // by group id
  const imageFiles = new Map<string, string>(); // by asset
  const r = new Reader(data, HEADER);
  const children = new Map<string, Raw[]>();
  const hidden = new Set<string>();

  while (r.ok && r.end - r.pos >= 8) {
    const length = r.u32();
    r.u8();
    r.u8();
    const version = r.u8();
    const type = r.u8();
    const start = r.pos;
    const end = start + length;
    if (end > data.length) break;
    const b = new Reader(data, start, end);

    if (type === 0x02) { // tree node: its label and visibility
      const id = b.id(1);
      b.begin(2); b.close();
      b.begin(3); b.lww(); const visible = b.bool(2); b.close();
      if (b.ok && !visible) hidden.add(id);
      if (b.ok && b.peek(7, Kind.Length4)) {
        b.begin(7); b.lww(); const anchor = b.id(2); b.close();
        for (const i of [8, 9]) if (b.peek(i, Kind.Length4)) { b.begin(i); b.close(); }
        let x = 0;
        if (b.peek(10, Kind.Length4)) { b.begin(10); b.lww(); x = b.float(2); b.close(); }
        anchors.set(id, { id: anchor, x });
      }
    } else if (type === 0x07) { // typed text
      scene.text = readRootText(b) ?? scene.text;
    } else if (type === 0x0e) { // which file each picture is
      b.begin(1);
      const count = b.varuint();
      for (let i = 0; i < count && b.ok; i++) {
        b.begin(0);
        const asset = b.bytes(16).toString('hex');
        b.begin(1); b.id(1); const file = b.string(2); b.close();
        b.close();
        // the name must stay inside the page folder
        if (b.ok && /^[^./\\][^/\\]*$/.test(file)) imageFiles.set(asset, file);
      }
    } else if (type === 0x03 || type === 0x04 || type === 0x05 || type === 0x0f) { // highlight, group, line, picture
      const item: Raw = { kind: type, parent: b.id(1), id: b.id(2), left: b.id(3), right: b.id(4), deleted: b.int32(5) > 0 };
      if (b.ok && b.peek(6, Kind.Length4)) {
        b.begin(6);
        b.u8();
        if (type === 0x04) item.group = b.id(2);
        else if (type === 0x05) {
          const stroke: Stroke = { tool: b.int32(1), color: b.int32(2), thickness: b.double(3), points: [] };
          b.float(4);
          const pointsEnd = b.begin(5);
          const size = version >= 2 ? 14 : 24;
          const count = Math.floor((pointsEnd - b.pos) / size);
          for (let i = 0; i < count && b.ok; i++) {
            const x = b.f32();
            const y = b.f32();
            if (version >= 2) {
              b.u16();
              const width = b.u16() / 4;
              const direction = (b.u8() * 2 * Math.PI) / 255;
              const pressure = b.u8() / 255;
              stroke.points.push({ x, y, width, pressure, direction });
            } else {
              b.f32();
              const direction = b.f32();
              const width = b.f32();
              const pressure = b.f32();
              stroke.points.push({ x, y, width, pressure, direction });
            }
          }
          b.close();
          b.id(6);
          if (b.peek(7, Kind.Id)) b.id(7);
          if (b.peek(8, Kind.Byte4)) stroke.argb = b.int32(8);
          item.stroke = stroke;
        } else if (type === 0x0f) {
          b.begin(1);
          b.id(1);
          const assetEnd = b.begin(2);
          const asset = b.bytes(assetEnd - b.pos).toString('hex');
          b.close();
          b.close();
          b.id(2);
          b.begin(3);
          const vertices: number[] = [];
          const count = b.varuint();
          for (let i = 0; i < count && b.ok; i++) vertices.push(b.f32());
          b.close();
          if (b.ok) { item.asset = asset; item.vertices = vertices; }
        } else {
          const highlight: Highlight = { color: 0, rects: [] };
          if (b.peek(2, Kind.Byte4)) b.int32(2);
          b.int32(3);
          highlight.color = b.int32(4);
          b.begin(5); b.close();
          b.begin(6);
          const n = b.varuint();
          for (let i = 0; i < n && b.ok; i++) highlight.rects.push([b.f64(), b.f64(), b.f64(), b.f64()]);
          b.close();
          if (b.peek(7, Kind.Byte4)) highlight.argb = b.int32(7);
          item.highlight = highlight;
        }
        b.close();
      }
      if (item.stroke || item.highlight || item.group || item.asset || item.deleted)
        children.set(item.parent, [...(children.get(item.parent) ?? []), item]);
    } else if (type === 0x0d) { // scene info: paper size
      for (const i of [1, 2, 3]) if (b.peek(i, Kind.Length4)) { b.begin(i); b.close(); }
      if (b.peek(5, Kind.Length4)) {
        b.begin(5);
        const w = b.u32();
        const h = b.u32();
        b.close();
        if (b.ok && w > 0 && h > 0) { scene.width = w; scene.height = h; }
      }
    }
    r.pos = end;
  }

  const visit = (group: string, depth: number, moved: Anchor[]) => {
    if (depth > 64 || hidden.has(group)) return;
    const anchor = anchors.get(group);
    const chain = anchor ? [...moved, anchor] : moved;
    for (const item of order(children.get(group) ?? [])) {
      const { stroke, highlight } = item;
      if (item.deleted) continue;
      if (stroke) { scene.strokes.push(stroke); scene.items.push({ stroke, anchors: chain }); }
      else if (highlight) { scene.highlights.push(highlight); scene.items.push({ highlight, anchors: chain }); }
      else if (item.asset) {
        const file = imageFiles.get(item.asset);
        if (file) scene.items.push({ image: { file, vertices: item.vertices! }, anchors: chain });
      } else if (item.group) visit(item.group, depth + 1, chain);
    }
  };
  visit('0:1', 0, []);
  return scene;
}

/** Versions 3 and 5: layers of strokes, x from 0 to 1404 (moved to the centred coordinates of version 6). */
function readV5(data: Buffer, version: number): Scene {
  const scene = emptyScene();
  const r = new Reader(data, HEADER);
  const layers = r.u32();
  for (let l = 0; l < layers && r.ok; l++) {
    const strokes = r.u32();
    for (let s = 0; s < strokes && r.ok; s++) {
      const tool = r.u32();
      const color = r.u32();
      r.u32();
      const thickness = r.f32();
      if (version >= 5) r.u32();
      const n = r.u32();
      const stroke: Stroke = { tool, color, thickness, points: [] };
      for (let i = 0; i < n && r.ok; i++) {
        const x = r.f32() - PAGE_WIDTH / 2;
        const y = r.f32();
        r.f32();
        const direction = r.f32();
        const width = r.f32();
        const pressure = r.f32();
        stroke.points.push({ x, y, width, pressure, direction });
      }
      if (r.ok) { scene.strokes.push(stroke); scene.items.push({ stroke, anchors: [] }); }
    }
  }
  return scene;
}

export function readScene(data: Buffer): Scene {
  const head = data.subarray(0, HEADER).toString('latin1');
  const version = Number(/version=(\d)/.exec(head)?.[1] ?? 0);
  if (version === 6) return readV6(data);
  if (version === 3 || version === 5) return readV5(data, version);
  return emptyScene();
}

// ---- drawing ----

const PALETTE: Record<number, string> = {
  0: '#000000', 1: '#909090', 2: '#ffffff', 3: '#fbf719', 4: '#00ff00', 5: '#ffc0cb', 6: '#4e69c9',
  7: '#b33e39', 8: '#7d7d7d', 9: '#fbf719', 10: '#a1d87d', 11: '#8bd0e5', 12: '#b782cd', 13: '#f7e851',
};
const HIGHLIGHTER: Record<number, string> = { 0: '#ffed75', 3: '#ffed75', 4: '#acff85', 5: '#ff8fd6', 1: '#c8c8c8', 8: '#c8c8c8' };

const hex = (argb: number) => `#${(argb & 0xffffff).toString(16).padStart(6, '0')}`;
const alpha = (argb: number) => ((argb >>> 24) & 0xff) / 255;
const n = (v: number) => (Math.round(v * 10) / 10).toString();

const isHighlighter = (tool: number) => tool === 5 || tool === 18;
const isPencil = (tool: number) => tool === 1 || tool === 14;
const isMechanical = (tool: number) => tool === 7 || tool === 13;
const isFineliner = (tool: number) => tool === 4 || tool === 17;
const isBallpoint = (tool: number) => tool === 2 || tool === 15;

function strokeSvg(s: Stroke): string {
  const pts = s.points;
  if (!pts.length || s.tool === 8) return ''; // erase-area strokes draw nothing
  let color = s.argb !== undefined ? hex(s.argb) : PALETTE[s.color] ?? '#000000';
  let opacity = s.argb !== undefined ? alpha(s.argb) : 1;
  if (s.tool === 6) { color = '#ffffff'; opacity = 1; }
  const path = `M${pts.map((p) => `${n(p.x)} ${n(p.y)}`).join('L')}`;

  if (isHighlighter(s.tool) || s.tool === 23) {
    const width = Math.max(...pts.map((p) => p.width)) || 30 * s.thickness;
    if (s.argb === undefined) color = HIGHLIGHTER[s.color] ?? color;
    if (s.tool === 23) opacity = 0.12;
    else if (opacity === 1) opacity = 0.45;
    const cap = s.tool === 23 ? 'round' : 'square';
    return `<path d="${path}" stroke="${color}" stroke-opacity="${n(opacity)}" stroke-width="${n(width)}" ` +
      `stroke-linecap="${cap}" stroke-linejoin="round" fill="none" style="mix-blend-mode:multiply"/>`;
  }
  const op = opacity < 1 ? ` opacity="${n(opacity)}"` : '';
  if (pts.length === 1)
    return `<circle cx="${n(pts[0].x)}" cy="${n(pts[0].y)}" r="${n(Math.max(1, pts[0].width) / 2)}" fill="${color}"${op}/>`;
  if (isFineliner(s.tool) || isMechanical(s.tool) || isPencil(s.tool)) {
    const width = Math.max(1, pts.reduce((a, p) => a + p.width, 0) / pts.length);
    const o = isMechanical(s.tool) ? 0.8 : isPencil(s.tool) ? 0.85 : opacity;
    return `<path d="${path}" stroke="${color}" stroke-width="${n(width)}" stroke-linecap="round" ` +
      `stroke-linejoin="round" fill="none"${o < 1 ? ` opacity="${n(o)}"` : ''}/>`;
  }
  // pressure-sensitive pens: one segment per pair of points, grouped by rounded width
  const segments = new Map<string, string[]>();
  for (let i = 1; i < pts.length; i++) {
    const a = pts[i - 1];
    const b = pts[i];
    let w = b.width;
    if (isBallpoint(s.tool)) w = Math.max(1, b.width * (0.6 + 0.4 * b.pressure));
    else if (s.tool === 21) w = Math.max(1, b.width * (0.5 + 0.5 * Math.abs(Math.sin(b.direction + 0.6))));
    const key = n(Math.max(0.8, w));
    const list = segments.get(key) ?? [];
    list.push(`M${n(a.x)} ${n(a.y)}L${n(b.x)} ${n(b.y)}`);
    segments.set(key, list);
  }
  return `<g stroke="${color}" stroke-linecap="round" fill="none"${op}>` +
    [...segments].map(([w, d]) => `<path stroke-width="${w}" d="${d.join('')}"/>`).join('') + '</g>';
}

export interface Drawing {
  width?: number; // the paper, when it is not the one the writing names (a PDF page has its own size)
  height?: number;
  /** What lies under everything, as SVG in page units; given the size of the finished page. */
  background?: (width: number, height: number) => string;
  /** The bytes of a picture file on this page. */
  image?: (file: string) => Buffer | undefined;
  font?: TextFont;
}

const MAX_IMAGE_BYTES = 20 * 1024 * 1024;

const imageType = (data: Buffer) => (data.subarray(0, 4).equals(Buffer.from([0x89, 0x50, 0x4e, 0x47])) ? 'image/png'
  : data[0] === 0xff && data[1] === 0xd8 ? 'image/jpeg' : null);

/** The corners of a picture: three of them place it. */
function corners(v: number[]) {
  if (v.length < 16 || !v.every(Number.isFinite)) return null;
  return [0, 4, 8, 12].map((i) => ({ x: v[i], y: v[i + 1], u: v[i + 2], v: v[i + 3] }));
}

function imageSvg(image: Image, data: Buffer | undefined): string {
  const points = corners(image.vertices);
  if (!points) return '';
  const [p, q, r] = points;
  const det = (q.u - p.u) * (r.v - p.v) - (r.u - p.u) * (q.v - p.v);
  const type = data && data.length <= MAX_IMAGE_BYTES ? imageType(data) : null;
  if (!type || !det) { // not here (yet): show where it goes
    const xs = points.map((c) => c.x);
    const ys = points.map((c) => c.y);
    const [x, y] = [Math.min(...xs), Math.min(...ys)];
    return `<rect x="${n(x)}" y="${n(y)}" width="${n(Math.max(...xs) - x)}" height="${n(Math.max(...ys) - y)}" ` +
      'fill="none" stroke="#808080" stroke-width="2" stroke-dasharray="12 8"/>';
  }
  // The matrix taking the picture's own 0..1 square (u, v) to the page.
  const solve = (p0: number, p1: number, p2: number) => {
    const a = ((p1 - p0) * (r.v - p.v) - (p2 - p0) * (q.v - p.v)) / det;
    const c = ((p2 - p0) * (q.u - p.u) - (p1 - p0) * (r.u - p.u)) / det;
    return [a, c, p0 - a * p.u - c * p.v];
  };
  const [a, c, e] = solve(p.x, q.x, r.x);
  const [b, d, f] = solve(p.y, q.y, r.y);
  return `<image width="1" height="1" preserveAspectRatio="none" transform="matrix(${[a, b, c, d, e, f].map(n).join(' ')})" ` +
    `href="data:${type};base64,${data!.toString('base64')}"/>`;
}

function highlightSvg(h: Highlight): string {
  const color = h.argb !== undefined ? hex(h.argb) : HIGHLIGHTER[h.color] ?? '#ffed75';
  return h.rects.map(([x, y, w, hh]) => `<rect x="${n(x)}" y="${n(y)}" width="${n(w)}" height="${n(hh)}" fill="${color}" ` +
    'fill-opacity="0.45" style="mix-blend-mode:multiply"/>').join('');
}

/** The page as an SVG document, in page units. A page that was written past its bottom grows to fit. */
export function sceneSvg(scene: Scene, drawing: Drawing = {}): string {
  const width = drawing.width ?? scene.width;
  const text = scene.text && drawText(scene.text, drawing.font);
  let bottom = drawing.height ?? scene.height;
  if (text?.svg) bottom = Math.max(bottom, text.bottom + 20);

  const body = scene.items.map(({ stroke, highlight, image, anchors }) => {
    let dx = 0;
    let dy = 0;
    for (const anchor of anchors) {
      dx += anchor.x;
      if (anchor.id !== undefined && text) dy += text.anchorY(anchor.id);
    }
    let svg = '';
    if (stroke) {
      for (const p of stroke.points) bottom = Math.max(bottom, p.y + dy + p.width + 20);
      svg = strokeSvg(stroke);
    } else if (highlight) {
      svg = highlightSvg(highlight);
    } else if (image) {
      for (const corner of corners(image.vertices) ?? []) bottom = Math.max(bottom, corner.y + dy);
      svg = imageSvg(image, drawing.image?.(image.file));
    }
    return svg && (dx || dy) ? `<g transform="translate(${n(dx)} ${n(dy)})">${svg}</g>` : svg;
  }).join('');

  const height = Math.ceil(bottom);
  return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="${n(-width / 2)} 0 ${n(width)} ${height}" ` +
    `width="${n(width)}" height="${height}">${drawing.background?.(width, height) ?? ''}${text?.svg ?? ''}${body}</svg>`;
}

// ---- typed text (for the search index) ----

const TEXT_LIMIT = 200_000; // characters of one page, deleted ones included

interface Char { key: string; left: string; right: string; ch: string }

/** Orders the characters: each comes after its left neighbour and before its right one, ties by id. */
function orderChars(chars: Char[]): Char[] {
  const byKey = new Map(chars.map((c) => [c.key, c]));
  const before = new Map(chars.map((c) => [c.key, 0])); // how many must still come first
  const next = new Map<string, string[]>();
  const link = (a: string, b: string) => {
    if (!byKey.has(a) || !byKey.has(b)) return;
    next.set(a, [...(next.get(a) ?? []), b]);
    before.set(b, before.get(b)! + 1);
  };
  for (const c of chars) { link(c.left, c.key); link(c.key, c.right); }
  const id = (key: string) => key.split(':').map(Number);
  const byId = (x: string, y: string) => id(x)[0] - id(y)[0] || id(x)[1] - id(y)[1];
  const out: Char[] = [];
  for (let ready = [...before].filter(([, n]) => !n).map(([k]) => k); ready.length;) {
    const following: string[] = [];
    for (const key of ready.sort(byId)) {
      out.push(byKey.get(key)!);
      for (const after of next.get(key) ?? []) {
        before.set(after, before.get(after)! - 1);
        if (!before.get(after)) following.push(after);
      }
    }
    ready = following;
  }
  return out;
}

/** What was typed on a version 6 page (its root text block), without what was deleted again. */
export function typedText(data: Buffer): string {
  if (!data.subarray(0, HEADER).toString('latin1').includes('version=6')) return '';
  const chars: Char[] = [];
  for (let pos = HEADER; pos + 8 <= data.length;) {
    const start = pos + 8;
    const end = start + data.readUInt32LE(pos);
    if (end > data.length) break;
    if (data[pos + 7] === 0x07) {
      const b = new Reader(data, start, end);
      b.id(1);
      b.begin(2); b.begin(1); b.begin(1);
      const items = b.varuint();
      for (let i = 0; i < items && b.ok && chars.length < TEXT_LIMIT; i++) {
        b.begin(0);
        const [author, first] = b.id(2).split(':').map(Number);
        const left = b.id(3);
        const right = b.id(4);
        const deleted = b.int32(5);
        let text = '';
        if (b.peek(6, Kind.Length4)) {
          b.begin(6);
          const length = b.varuint();
          b.u8();
          text = data.toString('utf8', b.pos, Math.min(b.pos + length, b.end));
          b.close();
        }
        b.close();
        if (!b.ok) break;
        // one id per character; a deleted stretch and a format mark keep their ids but show nothing
        const count = Math.min(text.length || Math.max(1, deleted), TEXT_LIMIT - chars.length);
        for (let n = 0; n < count; n++) {
          chars.push({
            key: `${author}:${first + n}`,
            left: n ? `${author}:${first + n - 1}` : left,
            right: n < count - 1 ? `${author}:${first + n + 1}` : right,
            ch: deleted ? '' : text[n] ?? '',
          });
        }
      }
    }
    pos = end;
  }
  return orderChars(chars).map((c) => c.ch).join('');
}
