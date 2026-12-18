// The typed text of a page (block 0x07): one sequence of characters, ordered by each piece's neighbours,
// with a style per paragraph. Follows readTextBlock in ../../desktop-app/src/backend/rmlines.cpp.
import type { Reader } from './rmscene.ts';

export interface Paragraph {
  text: string;
  style: number; // 1 plain, 2 heading, 3 bold, 4 bullet, 5 second bullet, 6 checkbox, 7 ticked, 10 numbered
  ids: string[]; // one per character, for writing attached to the text
  flags: number[]; // one per character: 1 bold, 2 italic
}
export interface RootText { x: number; y: number; width: number; paragraphs: Paragraph[] }

/** The anchors the format uses for "the start" and "the end" of the text. */
export const ANCHOR_START = '0:281474976710654';
export const ANCHOR_END = '0:281474976710655';

interface Id { a: number; b: number }
interface Run { id: Id; left: Id; right: Id; deleted: boolean; length: number; text: string; format?: number }

const MAX_CHARS = 200_000;
const key = (id: Id) => `${id.a}:${id.b}`;
const none = (id: Id) => id.a === 0 && id.b === 0;
const parse = (id: string): Id => { const [a, b] = id.split(':').map(Number); return { a, b }; };
const next = (id: Id, by: number): Id => ({ a: id.a, b: id.b + by });

/** Cuts runs where a neighbour points into the middle of one, so every reference meets an end. */
function split(runs: Run[]): Run[] {
  const after = new Set(runs.filter((r) => !none(r.left)).map((r) => key(r.left)));
  const before = new Set(runs.filter((r) => !none(r.right)).map((r) => key(r.right)));
  const parts: Run[] = [];
  for (const r of runs) {
    let start = 0;
    for (let i = 1; i <= r.length; i++) {
      if (i < r.length && !after.has(key(next(r.id, i - 1))) && !before.has(key(next(r.id, i)))) continue;
      parts.push({
        ...r, id: next(r.id, start), text: r.text.slice(start, i), length: i - start,
        left: start ? next(r.id, start - 1) : r.left, right: i < r.length ? next(r.id, i) : r.right,
      });
      start = i;
    }
  }
  const firstOf = new Map(parts.map((p) => [key(next(p.id, p.length - 1)), p.id]));
  for (const p of parts) p.left = firstOf.get(key(p.left)) ?? p.left;
  return parts;
}

/** Orders runs so that each comes after its left neighbour and before its right one; ties go by id. */
function order(runs: Run[]): Run[] {
  const index = new Map(runs.map((r, i) => [key(r.id), i]));
  const followers = runs.map(() => [] as number[]);
  const waiting = runs.map(() => 0);
  const link = (first: number, second: number) => { followers[first].push(second); waiting[second]++; };
  runs.forEach((r, i) => {
    const left = index.get(key(r.left));
    const right = index.get(key(r.right));
    if (left !== undefined) link(left, i);
    if (right !== undefined) link(i, right);
  });
  let ready = runs.map((_, i) => i).filter((i) => !waiting[i]);
  const out: Run[] = [];
  const done = new Set<number>();
  while (ready.length) {
    ready.sort((x, y) => runs[x].id.a - runs[y].id.a || runs[x].id.b - runs[y].id.b);
    const following: number[] = [];
    for (const i of ready) {
      out.push(runs[i]);
      done.add(i);
      for (const j of followers[i]) if (!--waiting[j]) following.push(j);
    }
    ready = following;
  }
  runs.forEach((r, i) => { if (!done.has(i)) out.push(r); }); // a cycle (damaged file): keep the rest
  return out;
}

/** Reads the block's contents; undefined when it cannot be read. */
export function readRootText(b: Reader): RootText | undefined {
  const runs: Run[] = [];
  const styles = new Map<string, number>(); // by the newline that starts the paragraph; 0:0 the first one
  let total = 0;
  b.id(1);
  b.begin(2);
  b.begin(1);
  b.begin(1);
  const count = b.varuint();
  for (let i = 0; i < count && b.ok; i++) {
    b.begin(0);
    const run: Run = { id: parse(b.id(2)), left: parse(b.id(3)), right: parse(b.id(4)), deleted: false, length: 1, text: '' };
    const deletedLength = b.int32(5);
    run.deleted = deletedLength > 0;
    if (b.peek(6, 0xc)) {
      b.begin(6);
      const length = b.varuint();
      b.u8();
      run.text = b.bytes(length).toString('utf8');
      if (b.peek(2, 0x4)) run.format = b.int32(2);
      b.close();
      run.length = run.text.length || 1;
    } else run.length = Math.max(1, deletedLength);
    b.close();
    total += run.length;
    if (b.ok && total <= MAX_CHARS) runs.push(run);
  }
  b.close();
  b.close();
  b.begin(2);
  b.begin(1);
  const styleCount = b.varuint();
  for (let i = 0; i < styleCount && b.ok; i++) {
    const charId = b.rawId();
    b.id(1);
    b.begin(2);
    b.u8();
    const code = b.u8();
    b.close();
    if (b.ok) styles.set(charId, code);
  }
  b.close();
  b.close();
  b.close();
  b.begin(3);
  const x = b.f64();
  const y = b.f64();
  b.close();
  const width = b.float(4);
  if (!b.ok && !runs.length) return undefined;

  const paragraphs: Paragraph[] = [];
  const paragraph = (style: number): Paragraph => ({ text: '', style, ids: [], flags: [] });
  let current = paragraph(styles.get('0:0') ?? 1);
  let format = 0;
  for (const run of order(split(runs))) {
    if (run.deleted) continue;
    if (!run.text) { // a mark: bold or italic on or off
      if (run.format === 1) format |= 1;
      else if (run.format === 2) format &= ~1;
      else if (run.format === 3) format |= 2;
      else if (run.format === 4) format &= ~2;
      continue;
    }
    for (let i = 0; i < run.text.length; i++) {
      const id = key(next(run.id, i));
      if (run.text[i] === '\n') {
        paragraphs.push(current);
        current = paragraph(styles.get(id) ?? 1);
      } else {
        current.text += run.text[i];
        current.ids.push(id);
        current.flags.push(format);
      }
    }
  }
  paragraphs.push(current);
  if (paragraphs.length === 1 && !current.text) paragraphs.length = 0;
  return { x, y, width, paragraphs };
}
