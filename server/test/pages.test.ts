// What a page shows besides the handwriting: typed text, pictures, templates and PDF pages.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { after, describe, test } from 'node:test';
import { Library } from '../src/library.ts';
import { PdfPages } from '../src/pdfrender.ts';
import { readScene, sceneSvg } from '../src/rmscene.ts';
import { Storage } from '../src/storage.ts';
import { compile, loadTemplate, templateSvg } from '../src/templates.ts';
import { drawText, readFont } from '../src/typedtext.ts';
import { page } from './rmfile.ts';

const PNG = Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==', 'base64');

/** A small valid PDF: one page of this size in points with a black square. */
function pdf(width: number, height: number) {
  const content = '0 0 0 rg 20 20 100 100 re f';
  const objects = [
    '<< /Type /Catalog /Pages 2 0 R >>',
    '<< /Type /Pages /Kids [3 0 R] /Count 1 >>',
    `<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ${width} ${height}] /Contents 4 0 R >>`,
    `<< /Length ${content.length} >>\nstream\n${content}\nendstream`,
  ];
  let out = '%PDF-1.4\n';
  const offsets = objects.map((o, i) => { const at = out.length; out += `${i + 1} 0 obj\n${o}\nendobj\n`; return at; });
  const xref = out.length;
  out += `xref\n0 5\n0000000000 65535 f \n${offsets.map((at) => `${String(at).padStart(10, '0')} 00000 n \n`).join('')}`;
  return Buffer.from(`${out}trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n${xref}\n%%EOF\n`);
}

const temp: string[] = [];
const open: Storage[] = [];
const folder = () => { const d = fs.mkdtempSync(path.join(os.tmpdir(), 'rml-pages-')); temp.push(d); return d; };
after(() => {
  open.forEach((s) => s.db.close()); // Windows cannot delete an open database
  temp.forEach((d) => fs.rmSync(d, { recursive: true, force: true }));
});

describe('typed text', () => {
  test('paragraphs keep their style, and writing on the page is drawn with them', () => {
    const scene = readScene(page([{ points: [[0, 0], [5, 5]] }],
      { text: [[2, 'Title'], [4, 'first <point> & more'], [6, 'to do'], [10, 'one'], [10, 'two']] }));
    assert.deepEqual(scene.text!.paragraphs.map((p) => [p.style, p.text]),
      [[2, 'Title'], [4, 'first <point> & more'], [6, 'to do'], [10, 'one'], [10, 'two']]);
    const svg = sceneSvg(scene);
    assert.match(svg, /font-size="52" font-weight="bold"[^>]*>Title</);
    assert.match(svg, /first &lt;point&gt; &amp; more/);
    assert.match(svg, />\u2022</);
    assert.match(svg, />\u2610</);
    assert.match(svg, />2\.</);
    assert.match(svg, /M0 0L5 5/);
  });

  test('long lines wrap, and the page grows to hold the text', () => {
    const scene = readScene(page([], { text: Array.from({ length: 30 }, () => [1, 'word '.repeat(30).trim()] as [number, string]) }));
    const { svg, bottom } = drawText(scene.text!);
    assert.ok(svg.split('<text').length - 1 >= 60, 'wrapped into several lines each');
    assert.ok(bottom > 1872);
    assert.match(sceneSvg(scene), new RegExp(`viewBox="-702 0 1404 ${Math.ceil(bottom + 20)}"`));
  });

  test('writing attached to a line of text moves with it', () => {
    // character 6 is the first of the second paragraph, whose line ends 2 * 71 below the text's top (234)
    const svg = sceneSvg(readScene(page([{ points: [[0, 0], [5, 5]] }],
      { text: [[1, 'first'], [1, 'second']], anchor: { id: [1, 1006], x: 30 } })));
    assert.match(svg, /<g transform="translate\(30 376\)"><path d="M0 0L5 5"/);
  });

  test('a file that is no font is refused', () => {
    assert.equal(readFont(Buffer.from('not a font')), null);
  });
});

describe('pictures', () => {
  const image = { file: 'a.png', x: -100, y: 200, width: 300, height: 150 };

  test('are placed on the page, under what was written after them', () => {
    const scene = readScene(page([{ points: [[0, 0], [5, 5]] }], { image }));
    const svg = sceneSvg(scene, { image: (file) => (file === 'a.png' ? PNG : undefined) });
    assert.match(svg, /<image width="1" height="1" preserveAspectRatio="none" transform="matrix\(300 0 0 150 -100 200\)" href="data:image\/png;base64,/);
    assert.ok(svg.indexOf('<image') < svg.indexOf('M0 0L5 5'));
  });

  test('a missing or unreadable file leaves a frame where it goes', () => {
    for (const data of [undefined, Buffer.from('<svg onload="alert(1)"/>')]) {
      const svg = sceneSvg(readScene(page([], { image })), { image: () => data });
      assert.match(svg, /<rect x="-100" y="200" width="300" height="150"[^>]*stroke-dasharray/);
      assert.doesNotMatch(svg, /data:|onload/);
    }
  });

  test('a name leading out of the page folder is ignored', () => {
    const scene = readScene(page([], { image: { ...image, file: '../x.png' } }));
    assert.equal(scene.items.length, 0);
  });
});

describe('templates', () => {
  test('arithmetic is evaluated, anything else is worth 0', () => {
    const scope = new Map([['w', 1404]]);
    assert.equal(compile('w > 1000 ? w / 2 - 2 * 3 : 1')(scope), 696);
    assert.equal(compile('-(1 + 2) * 2 <= -6 && !0 || 0')(scope), 1);
    for (const bad of ['process.exit(1)', 'w = 1', '1 +', 'constructor("x")', '((((']) assert.equal(compile(bad)(scope), 0, bad);
  });

  test('a copied template is used, with repeats; without it we draw our own', () => {
    const dir = folder();
    fs.writeFileSync(path.join(dir, 'P Lines medium.template'), JSON.stringify({
      orientation: 'portrait', constants: [{ step: 'templateHeight / 4' }],
      items: [{ type: 'group', boundingBox: { x: 0, y: 'step', width: 'templateWidth', height: 'step' }, repeat: { rows: 'down' },
        children: [{ type: 'path', data: ['M', 0, 0, 'L', 'parentWidth', 0] }] },
      { type: 'text', text: '<Mon>', position: { x: 10, y: 20 }, fontSize: 30 }],
    }));
    const svg = templateSvg(loadTemplate('P Lines medium', dir)!, 1404, 1872);
    assert.match(svg, /^<g transform="translate\(-702 0\)"><path fill="none" stroke="#dcdcdc"/);
    assert.match(svg, /M0 468L1404 468M0 936L1404 936M0 1404L1404 1404/);
    assert.match(svg, /&lt;Mon&gt;/);

    assert.match(templateSvg(loadTemplate('P Grid medium', dir)!, 1404, 1872), /M0 0L1404 0/);
    assert.match(templateSvg(loadTemplate('LS Lines medium', undefined)!, 1404, 1872), /translate\(1404 0\) rotate\(90\)/);
    assert.equal(loadTemplate('Blank', dir), null);
    assert.equal(loadTemplate('../../secret', dir), null);
  });

  test('a template that repeats for ever is cut off', () => {
    const svg = templateSvg({ items: [{ type: 'group', boundingBox: { x: 0, y: 0, width: 0.001, height: 0.001 },
      repeat: { rows: 1e9, columns: 1e9 }, children: [{ type: 'path', data: ['M', 0, 0, 'L', 1, 0] }] }] }, 1404, 1872);
    assert.ok(svg.length < 2_000_000);
  });
});

/** A library holding a notebook and a PDF, with the given PDF pages drawer. */
function library(pdfs: PdfPages) {
  const source = folder();
  const write = (name: string, data: string | Buffer) => {
    fs.mkdirSync(path.dirname(path.join(source, name)), { recursive: true });
    fs.writeFileSync(path.join(source, name), data);
  };
  const meta = (name: string) => JSON.stringify({ visibleName: name, type: 'DocumentType', parent: '' });
  write('n1.metadata', meta('Notebook'));
  write('n1.content', JSON.stringify({ fileType: 'notebook', cPages: { pages: [
    { id: 'p1', idx: { value: 'a' }, template: { value: 'P Lines medium' } }] } }));
  write('n1/p1.rm', page([], { image: { file: 'a.png', x: 0, y: 0, width: 10, height: 10 } }));
  write('n1/p1/a.png', PNG);
  write('d1.metadata', meta('Paper'));
  // the second page was inserted into the PDF, so it is a note page
  write('d1.content', JSON.stringify({ fileType: 'pdf', cPages: { pages: [
    { id: 'q1', idx: { value: 'a' }, redir: { value: 0 } }, { id: 'q2', idx: { value: 'b' }, template: { value: 'P Grid medium' } }] } }));
  write('d1.pdf', pdf(300, 400));
  const storage = new Storage(folder());
  open.push(storage);
  storage.importLibrary(source, 3);
  return new Library(storage, { pdfs });
}

describe('a page of the library', () => {
  test('has its template, pictures and, on a PDF, the page under the writing', async () => {
    let drawn = 0;
    const lib = library(new PdfPages(folder(), async (_pdf, _page, png) => {
      drawn++;
      fs.writeFileSync(png, PNG);
      return { width: 300, height: 400 };
    }));
    const note = await lib.pageSvg('n1', 'p1');
    assert.match(note, /stroke="#dcdcdc"/);
    assert.match(note, /data:image\/png/);

    const under = await lib.pageSvg('d1', 'q1');
    assert.match(under, /viewBox="-472\.9\d* 0 945\.8\d* 1262"/, 'the paper is the PDF page');
    assert.match(under, /data:image\/png/);
    await lib.pageSvg('d1', 'q1');
    assert.equal(drawn, 1, 'drawn once, then taken from the cache');
    assert.match(await lib.pageSvg('d1', 'q2'), /viewBox="-702 0 1404 1872".*stroke="#dcdcdc"/);
    assert.equal(lib.document('d1').background, true);
  });

  test('is shown without the PDF page when it cannot be drawn', async () => {
    const lib = library(new PdfPages(folder(), null));
    assert.match(await lib.pageSvg('d1', 'q1'), /^<svg [^>]*><\/svg>$/);
    assert.equal(lib.document('d1').background, false);
    const broken = library(new PdfPages(folder(), async () => { throw new Error('damaged'); }));
    assert.match(await broken.pageSvg('d1', 'q1'), /^<svg [^>]*><\/svg>$/);
  });

  test('Windows draws the PDF page', { skip: process.platform !== 'win32', timeout: 90_000 }, async () => {
    const sheet = await new PdfPages(folder()).page('test', () => pdf(300, 400), 0);
    assert.ok(sheet, 'rendered');
    assert.ok(Math.abs(sheet.width - 300) < 1 && Math.abs(sheet.height - 400) < 1, `${sheet.width} x ${sheet.height}`);
    assert.equal(sheet.png.readUInt32BE(16), 1600, 'pixels across');
  });
});
