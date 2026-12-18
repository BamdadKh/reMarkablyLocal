// Notebook page templates (ruled lines, grids, planners). reMarkable's are JSON files that site/setup.js
// copies from your own desktop app; without them the common ones are drawn from the plain ones below.
// Follows paintTemplate in ../../desktop-app/src/backend/scenerender.cpp.
import fs from 'node:fs';
import path from 'node:path';
import { fontFace } from './typedtext.ts';
import type { FontFace } from './typedtext.ts';

interface Template { orientation?: string; constants?: unknown; items?: unknown }
type Scope = Map<string, number>;
type Expression = (scope: Scope) => number;

// ---- the arithmetic in template files: numbers, names, + - * /, comparisons, && || ! and ?: ----
// (parsed here, never handed to the JavaScript engine)

const BINARY: Record<string, [number, (a: number, b: number) => number]> = {
  '||': [1, (a, b) => a || b], '&&': [2, (a, b) => a && b],
  '==': [3, (a, b) => Number(a === b)], '!=': [3, (a, b) => Number(a !== b)],
  '<': [4, (a, b) => Number(a < b)], '>': [4, (a, b) => Number(a > b)],
  '<=': [4, (a, b) => Number(a <= b)], '>=': [4, (a, b) => Number(a >= b)],
  '+': [5, (a, b) => a + b], '-': [5, (a, b) => a - b],
  '*': [6, (a, b) => a * b], '/': [6, (a, b) => a / b],
};

/** An expression that cannot be read is worth 0. */
export function compile(source: string): Expression {
  const tokens: string[] = source.length > 500 ? [] : source.match(/\d+(\.\d+)?|[A-Za-z_]\w*|\|\||&&|[=!<>]=|\S/g) ?? [];
  let at = 0;
  const bad = (): never => { throw new Error('bad expression'); };
  const expect = (token: string) => { if (tokens[at++] !== token) bad(); };
  const unary = (): Expression => {
    const token = tokens[at++] ?? bad();
    if (token === '-') { const v = unary(); return (s) => -v(s); }
    if (token === '!') { const v = unary(); return (s) => Number(!v(s)); }
    if (token === '(') { const v = ternary(); expect(')'); return v; }
    if (/^\d/.test(token)) { const v = Number(token); return () => v; }
    if (/^[A-Za-z_]/.test(token)) return (s) => s.get(token) ?? 0;
    return bad();
  };
  const binary = (least: number): Expression => {
    let left = unary();
    for (;;) {
      const op = Object.hasOwn(BINARY, tokens[at] ?? '') ? BINARY[tokens[at]] : undefined;
      if (!op || op[0] < least) return left;
      at++;
      const a = left;
      const b = binary(op[0] + 1);
      left = (s) => op[1](a(s), b(s));
    }
  };
  const ternary = (): Expression => {
    const test = binary(1);
    if (tokens[at] !== '?') return test;
    at++;
    const yes = ternary();
    expect(':');
    const no = ternary();
    return (s) => (test(s) ? yes(s) : no(s));
  };
  try {
    const value = ternary();
    if (at !== tokens.length) bad();
    return value;
  } catch {
    return () => 0;
  }
}

// ---- drawing ----

const INK = '#dcdcdc'; // template lines are light grey
const MAX_STEPS = 100_000; // a damaged template must not keep the server busy

interface Area { left: number; top: number; right: number; bottom: number }
type Node = Record<string, unknown>;

const color = (value: unknown, otherwise: string) =>
  (typeof value === 'string' && /^#([0-9a-fA-F]{3}){1,2}$/.test(value) ? value : otherwise);
const n = (v: number) => (Math.round(v * 10) / 10).toString();
const escape = (s: string) => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
const object = (v: unknown): Node => (v && typeof v === 'object' ? (v as Node) : {});
const list = (v: unknown): unknown[] => (Array.isArray(v) ? v : []);

function draw(template: Template, width: number, height: number, font?: FontFace): string {
  const scope: Scope = new Map([['templateWidth', width], ['templateHeight', height], ['paperOriginX', width / 2], ['paperOriginY', 0]]);
  const compiled = new Map<string, Expression>();
  const value = (v: unknown): number => {
    if (typeof v === 'number' || typeof v === 'boolean') return Number(v);
    if (typeof v !== 'string') return 0;
    let expression = compiled.get(v);
    if (!expression) compiled.set(v, (expression = compile(v)));
    const result = expression(scope);
    return Number.isFinite(result) ? result : 0;
  };
  for (const constant of list(template.constants))
    for (const [name, v] of Object.entries(object(constant))) scope.set(name, value(v));

  const paths = new Map<string, string[]>(); // by paint, so that a grid is a few long paths
  const texts: string[] = [];
  let steps = 0;

  // (ox, oy): where the item's parent is on the page; seen: the page in the parent's coordinates
  const paint = (item: Node, ox: number, oy: number, pw: number, ph: number, seen: Area, depth: number) => {
    if (++steps > MAX_STEPS || depth > 8) return;
    scope.set('parentWidth', pw);
    scope.set('parentHeight', ph);
    if (item.type === 'group') {
      const box = object(item.boundingBox);
      const [x, y, w, h] = [value(box.x), value(box.y), value(box.width), value(box.height)];
      const repeat = object(item.repeat);
      const range = (spec: unknown, origin: number, step: number, low: number, high: number): [number, number] => {
        if (spec === undefined || step <= 0) return [0, 0];
        if (!['infinite', 'down', 'up', 'right', 'left'].includes(spec as string)) return [0, Math.max(0, Math.floor(value(spec)) - 1)];
        const before = Math.ceil((origin - low) / step);
        const after = Math.ceil((high - origin) / step);
        const [first, last] = spec === 'infinite' ? [-before, after] : spec === 'down' || spec === 'right' ? [0, after] : [-before, 0];
        return [Math.max(first, -2000), Math.min(last, 2000)];
      };
      const rows = range(repeat.rows, y, h, seen.top, seen.bottom);
      const columns = range(repeat.columns, x, w, seen.left, seen.right);
      for (let r = rows[0]; r <= rows[1] && steps <= MAX_STEPS; r++) {
        for (let c = columns[0]; c <= columns[1] && steps <= MAX_STEPS; c++) {
          steps++;
          const [cx, cy] = [x + c * w, y + r * h];
          const visible = cx - 2 < seen.right && cx + w + 2 > seen.left && cy - 2 < seen.bottom && cy + h + 2 > seen.top;
          if (!visible && w > 0 && h > 0) continue;
          const inside = { left: seen.left - cx, right: seen.right - cx, top: seen.top - cy, bottom: seen.bottom - cy };
          for (const child of list(item.children)) paint(object(child), ox + cx, oy + cy, w, h, inside, depth + 1);
        }
      }
    } else if (item.type === 'path') {
      const sizes: Record<string, number> = { M: 2, L: 2, C: 6, Z: 0 };
      let d = '';
      let op = '';
      let args: number[] = [];
      const flush = () => {
        if (Object.hasOwn(sizes, op) && args.length >= sizes[op])
          d += op + args.slice(0, sizes[op]).map((v, i) => n(v + (i % 2 ? oy : ox))).join(' ');
        args = [];
      };
      for (const entry of list(item.data)) {
        if (typeof entry === 'string' && /^[A-Za-z]$/.test(entry)) {
          flush();
          op = entry;
          if (op === 'Z') { flush(); op = ''; }
        } else args.push(value(entry));
      }
      flush();
      if (!d) return;
      const filled = item.fillColor !== undefined;
      const stroked = !filled || item.strokeColor !== undefined || item.strokeWidth !== undefined;
      const style = `fill="${filled ? color(item.fillColor, 'none') : 'none'}"` + (stroked
        ? ` stroke="${color(item.strokeColor, INK)}" stroke-width="${n(item.strokeWidth === undefined ? 1 : value(item.strokeWidth))}"` : '');
      const path = paths.get(style);
      if (path) path.push(d);
      else paths.set(style, [d]);
    } else if (item.type === 'text') {
      const position = object(item.position);
      const size = Math.max(1, Math.floor(value(item.fontSize)));
      texts.push(`<text x="${n(ox + value(position.x))}" y="${n(oy + value(position.y) + size * (font?.ascent ?? 0.95))}" font-size="${size}">` +
        `${escape(String(item.text ?? ''))}</text>`);
    }
  };
  const area = { left: 0, top: 0, right: width, bottom: height };
  for (const item of list(template.items)) paint(object(item), 0, 0, width, height, area, 0);

  return [...paths].map(([style, d]) => `<path ${style} d="${d.join('')}"/>`).join('') +
    (texts.length ? `${font ? `<style>${fontFace('RMLSans', font)}</style>` : ''}<g fill="#000000" ` +
      `font-family="RMLSans, 'reMarkable Sans', 'Segoe UI', Helvetica, sans-serif">${texts.join('')}</g>` : '');
}

/** The template on paper of this size (x = 0 at its centre), as far down as `height` reaches. */
export function templateSvg(template: Template, paperWidth: number, height: number, font?: FontFace): string {
  const landscape = template.orientation === 'landscape'; // drawn turned 90 degrees on the upright page
  const svg = draw(template, landscape ? height : paperWidth, landscape ? paperWidth : height, font);
  if (!svg) return '';
  const turn = landscape ? ` translate(${n(paperWidth)} 0) rotate(90)` : '';
  return `<g transform="translate(${n(-paperWidth / 2)} 0)${turn}">${svg}</g>`;
}

// ---- our own plain versions, used when reMarkable's are not there ----

const line = (data: unknown[]) => ({ type: 'path', data });
const box = (x: number, y: number, side: number) => ['M', x, y, 'L', x + side, y, 'L', x + side, y + side, 'L', x, y + side, 'Z'];
const rows = (step: number, top: number) => ({
  type: 'group', boundingBox: { x: 0, y: top, width: 'templateWidth', height: step }, repeat: { rows: 'down' },
  children: [line(['M', 0, 0, 'L', 'parentWidth', 0])],
});

export function plainTemplate(name: string): Template | null {
  const size = /small| S\b/i.test(name) ? 0 : /large/i.test(name) ? 2 : 1;
  const make = (...items: unknown[]) => ({ orientation: name.startsWith('LS ') ? 'landscape' : 'portrait', items });
  if (/dot/i.test(name)) {
    const gap = [42, 60, 80][size];
    return make({
      type: 'group', boundingBox: { x: 24, y: 24, width: gap, height: gap }, repeat: { rows: 'infinite', columns: 'infinite' },
      children: [{ type: 'path', fillColor: '#909090', data: box(0, 0, 3) }],
    });
  }
  if (/grid/i.test(name)) {
    const gap = [52, 78, 104][size];
    return make(rows(gap, 0), {
      type: 'group', boundingBox: { x: 0, y: 0, width: gap, height: 'templateHeight' }, repeat: { columns: 'right' },
      children: [line(['M', 0, 0, 'L', 0, 'parentHeight'])],
    });
  }
  const step = [60, 80, 105][size];
  if (/margin/i.test(name)) return make(rows(step, 180), line(['M', 200, 0, 'L', 200, 'templateHeight']));
  if (/checklist/i.test(name))
    return make(rows(80, 180), {
      type: 'group', boundingBox: { x: 80, y: 204, width: 40, height: 80 }, repeat: { rows: 'down' },
      children: [line(box(0, 0, 34))],
    });
  if (/line/i.test(name)) return make(rows(step, 180));
  return null;
}

/** reMarkable's template of this name from `dir`, else our plain one; null for a blank or unknown page. */
export function loadTemplate(name: string, dir: string | undefined): Template | null {
  if (!name || name === 'Blank') return null;
  if (dir && /^\w[\w .-]{0,80}$/.test(name)) {
    try { return JSON.parse(fs.readFileSync(path.join(dir, `${name}.template`), 'utf8')) as Template; }
    catch { /* not copied: draw our own */ }
  }
  return plainTemplate(name);
}
