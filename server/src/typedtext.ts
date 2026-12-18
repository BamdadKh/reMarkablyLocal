// Lays typed text out as xochitl and the desktop app do (same sizes and line heights) and draws it as SVG.
// Lines break by the real letter widths when the font is at hand (site/setup.js copies it from your own
// desktop app), otherwise by rough ones; each line is then stretched to its measured width, so a viewer
// with another font shows the same line breaks.
import { ANCHOR_END, ANCHOR_START } from './rmtext.ts';
import type { Paragraph, RootText } from './rmtext.ts';

export interface FontFace { data: Buffer; advance: (code: number) => number; ascent: number; descent: number }
/** advance, ascent and descent are fractions of the font size. */
export interface TextFont { regular?: FontFace; bold?: FontFace }

/** Reads what layout needs from a TrueType or OpenType file; null if it is not one. */
export function readFont(data: Buffer): FontFace | null {
  try {
    const tables = new Map<string, number>();
    for (let i = 0; i < data.readUInt16BE(4); i++)
      tables.set(data.toString('latin1', 12 + i * 16, 16 + i * 16), data.readUInt32BE(20 + i * 16));
    const at = (name: string) => tables.get(name)!;
    const em = data.readUInt16BE(at('head') + 18);
    const hhea = at('hhea');
    const metrics = data.readUInt16BE(hhea + 34);
    const hmtx = at('hmtx');
    const glyphs = new Map<number, number>();
    const cmap = at('cmap');
    for (let i = 0; i < data.readUInt16BE(cmap + 2) && !glyphs.size; i++) {
      const platform = data.readUInt16BE(cmap + 4 + i * 8);
      const table = cmap + data.readUInt32BE(cmap + 8 + i * 8);
      if ((platform !== 0 && platform !== 3) || data.readUInt16BE(table) !== 4) continue;
      const doubled = data.readUInt16BE(table + 6);
      for (let s = 0; s < doubled; s += 2) {
        const end = data.readUInt16BE(table + 14 + s);
        const start = data.readUInt16BE(table + 16 + doubled + s);
        const delta = data.readUInt16BE(table + 16 + doubled * 2 + s);
        const offsetAt = table + 16 + doubled * 3 + s;
        const offset = data.readUInt16BE(offsetAt);
        for (let c = start; c <= end && c < 0xffff; c++) {
          let glyph = offset ? data.readUInt16BE(offsetAt + offset + (c - start) * 2) : c;
          if (!offset || glyph) glyph = (glyph + delta) & 0xffff;
          if (glyph) glyphs.set(c, glyph);
        }
      }
    }
    if (!em || !metrics || !glyphs.size) return null;
    const width = (glyph: number) => data.readUInt16BE(hmtx + Math.min(glyph, metrics - 1) * 4) / em;
    return {
      data,
      advance: (code) => width(glyphs.get(code) ?? 0),
      ascent: data.readInt16BE(hhea + 4) / em,
      descent: -data.readInt16BE(hhea + 6) / em,
    };
  } catch {
    return null;
  }
}

// Without the font: about the widths of a common serif.
function roughAdvance(code: number): number {
  const c = String.fromCodePoint(code);
  if (' .,;:\'!|'.includes(c)) return 0.27;
  if ('ijlt()[]fr-"'.includes(c)) return 0.33;
  if ('mwMW@'.includes(c)) return 0.82;
  if (c >= 'A' && c <= 'Z') return 0.66;
  return code > 0x2e7f ? 1 : 0.48;
}

interface Style { size: number; bold: boolean; line: number; indent: number; marker: string }

function styleOf(code: number): Style {
  const style = { size: 32, bold: false, line: 71, indent: 0, marker: '' };
  if (code === 2) return { ...style, size: 52, bold: true, line: 104 };
  if (code === 3) return { ...style, bold: true };
  if (code === 4) return { ...style, indent: 48, marker: '\u2022' };
  if (code === 5) return { ...style, indent: 96, marker: '\u25e6' };
  if (code === 6) return { ...style, indent: 56, marker: '\u2610' };
  if (code === 7) return { ...style, indent: 56, marker: '\u2611' };
  if (code === 10) return { ...style, indent: 56 };
  return style;
}

const escape = (s: string) => s
  // characters XML does not allow would make the whole page unreadable
  .replace(/[^\t\n\r\u0020-\ud7ff\ue000-\ufffd\u{10000}-\u{10ffff}]/gu, '')
  .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
const n = (v: number) => (Math.round(v * 10) / 10).toString();

/** A page is shown as a picture, which cannot fetch a font: it carries its own. */
export const fontFace = (family: string, face: FontFace, weight = 400) =>
  `@font-face{font-family:${family};font-weight:${weight};src:url(data:font/ttf;base64,${face.data.toString('base64')})}`;

export interface Text { svg: string; bottom: number; anchorY: (id: string) => number }

export function drawText(text: RootText, font: TextFont = {}): Text {
  const anchors = new Map<string, number>();
  const out: string[] = [];
  const used = new Set<FontFace>();
  const width = Math.max(10, Number.isFinite(text.width) ? text.width : 936);
  let y = text.y;
  let number = 0;

  for (const para of text.paragraphs) {
    const style = styleOf(para.style);
    number = para.style === 10 ? number + 1 : 0;
    const isBold = (flag: number) => style.bold || (flag & 1) !== 0;
    const faceFor = (flag: number) => (isBold(flag) ? font.bold : undefined) ?? font.regular;
    const advance = (i: number) => {
      const code = para.text.codePointAt(i)!;
      if (code >= 0xdc00 && code <= 0xdfff) return 0; // second half of a pair
      const flag = para.flags[i];
      const face = faceFor(flag);
      const widened = isBold(flag) && face !== font.bold ? 1.06 : 1;
      return (face?.advance(code) ?? roughAdvance(code)) * style.size * widened;
    };
    const lines = wrap(para, Math.max(10, width - style.indent), advance);
    const face = faceFor(0);
    const ascent = (face?.ascent ?? 0.9) * style.size;
    const height = ascent + (face?.descent ?? 0.25) * style.size;
    const baseline = (line: number) => y + line * style.line + (style.line - height) / 2 + ascent;
    const x = text.x + style.indent;
    const attributes = `font-size="${style.size}"${style.bold ? ' font-weight="bold"' : ''}`;

    lines.forEach(([from, to], line) => {
      let end = to;
      while (end > from && para.text[end - 1] === ' ') end--;
      for (let i = from; i < to; i++) anchors.set(para.ids[i], y + (line + 1) * style.line);
      if (end === from) return;
      let length = 0;
      let spans = '';
      for (let i = from, run = from; i < end; i++) {
        length += advance(i);
        if (i + 1 < end && para.flags[i + 1] === para.flags[i]) continue;
        const flag = para.flags[i];
        const chunk = escape(para.text.slice(run, i + 1));
        const extra = (flag & 1 ? ' font-weight="bold"' : '') + (flag & 2 ? ' font-style="italic"' : '');
        spans += extra ? `<tspan${extra}>${chunk}</tspan>` : chunk;
        const drawnWith = faceFor(flag);
        if (drawnWith) used.add(drawnWith);
        run = i + 1;
      }
      // one character cannot be stretched
      const stretch = end - from > 1 ? ` textLength="${n(length)}" lengthAdjust="spacingAndGlyphs"` : '';
      out.push(`<text x="${n(x)}" y="${n(baseline(line))}" ${attributes}${stretch}>${spans}</text>`);
    });
    const marker = para.style === 10 ? `${number}.` : style.marker;
    if (marker) out.push(`<text x="${n(x - 14)}" y="${n(baseline(0))}" ${attributes} text-anchor="end">${marker}</text>`);
    y += lines.length * style.line;
  }

  const bottom = y;
  const anchorY = (id: string) => (id === ANCHOR_START ? text.y : id === ANCHOR_END ? bottom : anchors.get(id) ?? 0);
  if (!out.length) return { svg: '', bottom, anchorY };

  const faces = [...used].map((face) => fontFace('RMLText', face, face === font.bold ? 700 : 400)).join('');
  return {
    svg: `${faces && `<style>${faces}</style>`}<g fill="#000000" xml:space="preserve" style="white-space:pre" ` +
      `font-family="RMLText, 'reMarkable Serif', Georgia, serif">${out.join('')}</g>`,
    bottom,
    anchorY,
  };
}

/** Where each line of a paragraph starts and ends: at spaces, or inside a word too long for a line. */
function wrap(para: Paragraph, width: number, advance: (i: number) => number): [number, number][] {
  const lines: [number, number][] = [];
  let start = 0;
  let used = 0;
  let space = -1; // last place to break after
  for (let i = 0; i < para.text.length; i++) {
    const w = advance(i);
    if (para.text[i] !== ' ' && used + w > width && i > start) {
      const end = space > start ? space : i;
      lines.push([start, end]);
      start = end;
      used = 0;
      for (let k = start; k < i; k++) used += advance(k);
    }
    used += w;
    if (para.text[i] === ' ') space = i + 1;
  }
  lines.push([start, para.text.length]);
  return lines;
}
