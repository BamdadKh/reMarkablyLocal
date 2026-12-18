// The current library as the web site shows it: folders, documents and their pages. Read only.
import fs from 'node:fs';
import path from 'node:path';
import { DOC_TYPE } from './storage.ts';
import type { IndexEntry, Storage } from './storage.ts';
import { PAGE_HEIGHT, PAGE_WIDTH, readScene, sceneSvg } from './rmscene.ts';
import type { Drawing } from './rmscene.ts';
import type { PdfPages } from './pdfrender.ts';
import { loadTemplate, templateSvg } from './templates.ts';
import { readFont } from './typedtext.ts';
import type { FontFace, TextFont } from './typedtext.ts';

/** A PDF page is its size in points times this, in page units (as the desktop app has it). */
const PDF_SCALE = 227 / 72;

interface Page { id: string; template: string; source: number } // source: page of the PDF, -1 for none

export interface Item {
  id: string;
  name: string;
  kind: 'folder' | 'notebook' | 'pdf' | 'epub';
  parent: string; // '' is My files, 'trash' the trash
  modified: number; // ms since 1970
  opened: number;
  favorite: boolean;
  pages: number;
  tags: string[];
  firstPage?: string;
  thumbnail?: boolean; // the tablet's picture of the first page exists
}

interface Parsed { item: Item; files: IndexEntry[]; content: Record<string, unknown>; deleted: boolean }

const json = (data: Buffer | undefined): Record<string, unknown> => {
  try { return data ? JSON.parse(data.toString('utf8')) : {}; } catch { return {}; }
};

export class Library {
  private storage: Storage;
  private cache = new Map<string, Parsed>(); // by index hash: a document's index never changes under its hash

  private pdfs: PdfPages;
  private templates?: string;
  private font: TextFont = {}; // typed text
  private sans?: FontFace; // the words printed on templates

  /** assets: the folder site/setup.js fills (fonts and templates); what is not there is drawn without. */
  constructor(storage: Storage, { assets, pdfs }: { assets?: string; pdfs: PdfPages }) {
    this.storage = storage;
    this.pdfs = pdfs;
    if (!assets) return;
    this.templates = path.join(assets, 'templates');
    const face = (name: string) => {
      for (const type of ['ttf', 'otf']) {
        try { return readFont(fs.readFileSync(path.join(assets, `${name}.${type}`))) ?? undefined; } catch { /* absent */ }
      }
      return undefined;
    };
    this.font = { regular: face('serif'), bold: face('serif-bold') };
    this.sans = face('sans');
  }

  private parse(entry: IndexEntry): Parsed {
    const cached = this.cache.get(entry.hash);
    if (cached) return cached;
    const files = entry.type === DOC_TYPE ? this.storage.entries(entry.hash) : [];
    const read = (name: string) => {
      const file = files.find((f) => f.name === name);
      return file && this.storage.has(file.hash) ? this.storage.get(file.hash) : undefined;
    };
    const metadata = json(read(`${entry.name}.metadata`));
    const content = json(read(`${entry.name}.content`));
    const folder = metadata.type === 'CollectionType';
    const fileType = String(content.fileType ?? '');
    const pages = this.pageIds(content);
    const item: Item = {
      id: entry.name,
      name: String(metadata.visibleName ?? entry.name),
      kind: folder ? 'folder' : fileType === 'pdf' ? 'pdf' : fileType === 'epub' ? 'epub' : 'notebook',
      parent: String(metadata.parent ?? ''),
      modified: Number(metadata.lastModified ?? 0) || 0,
      opened: Number(metadata.lastOpened ?? 0) || 0,
      favorite: metadata.pinned === true,
      pages: folder ? 0 : pages.length || Number(content.pageCount ?? 0) || 0,
      tags: Array.isArray(content.tags) ? content.tags.map((t: { name?: unknown }) => String(t.name ?? '')).filter(Boolean) : [],
    };
    if (pages.length) {
      item.firstPage = pages[0];
      item.thumbnail = files.some((f) => f.name === `${entry.name}.thumbnails/${pages[0]}.png`);
    }
    const parsed = { item, files, content, deleted: metadata.deleted === true };
    this.cache.set(entry.hash, parsed);
    return parsed;
  }

  /** Page order, and for each page the template or the page of the PDF under it. */
  private pages({ item, content, files }: Parsed): Page[] {
    const imported = item.kind === 'pdf' || item.kind === 'epub';
    type CPage = { id: string; template?: { value?: unknown }; redir?: { value?: unknown } };
    const cPages = (content.cPages as { pages?: CPage[] } | undefined)?.pages;
    const byId = new Map((Array.isArray(cPages) ? cPages : []).map((p) => [p.id, p]));
    const map = Array.isArray(content.redirectionPageMap) ? content.redirectionPageMap : [];
    const pagedata = files.find((f) => f.name === `${item.id}.pagedata`);
    const names = pagedata && this.storage.has(pagedata.hash) ? this.storage.get(pagedata.hash).toString('utf8').split('\n') : [];
    return this.pageIds(content).map((id, index) => {
      const page = byId.get(id);
      const source = page ? Number(page.redir?.value ?? -1)
        : map.length ? Number(map[index] ?? -1) : imported ? index : -1;
      const template = page ? String(page.template?.value ?? '') : (names[index] ?? '').trim();
      return { id, template, source: imported && Number.isInteger(source) && source >= 0 ? source : -1 };
    });
  }

  private pageIds(content: Record<string, unknown>): string[] {
    const cPages = content.cPages as { pages?: { id: string; deleted?: unknown; idx?: { value?: string } }[] } | undefined;
    if (Array.isArray(cPages?.pages))
      return cPages.pages.filter((p) => !p.deleted)
        .sort((a, b) => ((a.idx?.value ?? '') < (b.idx?.value ?? '') ? -1 : (a.idx?.value ?? '') > (b.idx?.value ?? '') ? 1 : 0))
        .map((p) => p.id);
    return Array.isArray(content.pages) ? content.pages.map(String) : [];
  }

  private all(): Parsed[] {
    const root = this.storage.root();
    if (!root) return [];
    if (this.cache.size > 20_000) this.cache.clear();
    return this.storage.entries(root.hash).map((e) => this.parse(e)).filter((p) => !p.deleted);
  }

  /** Every folder and document, with the number of items in each folder. */
  items() {
    const items = this.all().map((p) => p.item);
    const counts = new Map<string, number>();
    for (const item of items) counts.set(item.parent, (counts.get(item.parent) ?? 0) + 1);
    return items.map((item) => (item.kind === 'folder' ? { ...item, pages: counts.get(item.id) ?? 0 } : item));
  }

  private find(id: string) {
    const found = this.all().find((p) => p.item.id === id);
    if (!found) throw new Error('no such document');
    return found;
  }

  /** A document and its pages, in order. */
  document(id: string) {
    const { item, files, content } = this.find(id);
    const pages = this.pageIds(content).map((page) => ({
      id: page,
      hasWriting: files.some((f) => f.name === `${id}/${page}.rm`),
      thumbnail: files.some((f) => f.name === `${id}.thumbnails/${page}.png`),
    }));
    const original = files.find((f) => f.name === `${id}.${item.kind}`);
    const imported = item.kind === 'pdf' || item.kind === 'epub';
    // whether the pages of an imported document can be shown; the tablet syncs an EPUB laid out as a PDF too
    const background = this.pdfs.available && files.some((f) => f.name === `${id}.pdf`);
    return { ...item, pageList: pages, original: !!original && imported, background };
  }

  private file(id: string, name: string) {
    const { files } = this.find(id);
    const file = files.find((f) => f.name === name);
    if (!file || !this.storage.has(file.hash)) return null;
    return this.storage.get(file.hash);
  }

  /** A page as SVG: its template or PDF page, typed text, pictures and writing. */
  async pageSvg(id: string, page: string) {
    const document = this.find(id);
    const info = this.pages(document).find((p) => p.id === page);
    const scene = readScene(this.file(id, `${id}/${page}.rm`) ?? Buffer.alloc(0));
    const drawing: Drawing = { font: this.font, image: (file) => this.file(id, `${id}/${page}/${file}`) ?? undefined };

    if (info && info.source >= 0) {
      const pdf = document.files.find((f) => f.name === `${id}.pdf`);
      const sheet = pdf && this.storage.has(pdf.hash)
        ? await this.pdfs.page(pdf.hash, () => this.storage.get(pdf.hash), info.source) : null;
      const width = sheet ? sheet.width * PDF_SCALE : PAGE_WIDTH;
      const height = sheet ? sheet.height * PDF_SCALE : PAGE_HEIGHT;
      drawing.width = width;
      drawing.height = height;
      if (sheet) {
        drawing.background = () => `<image x="${-width / 2}" y="0" width="${width}" height="${height}" ` +
          `preserveAspectRatio="none" href="data:image/png;base64,${sheet.png.toString('base64')}"/>`;
      }
    } else if (info) {
      const template = loadTemplate(info.template, this.templates);
      if (template) drawing.background = (width, height) => templateSvg(template, width, height, this.sans);
    }
    return sceneSvg(scene, drawing);
  }

  thumbnail(id: string, page: string) { return this.file(id, `${id}.thumbnails/${page}.png`); }

  /** The PDF or EPUB a document was made from. */
  original(id: string) {
    const { item } = this.find(id);
    if (item.kind !== 'pdf' && item.kind !== 'epub') return null;
    const data = this.file(id, `${id}.${item.kind}`);
    return data && { data, kind: item.kind, name: item.name };
  }
}
