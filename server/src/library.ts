// The current library as the web site shows it: folders, documents and their pages. Read only.
import { DOC_TYPE } from './storage.ts';
import type { IndexEntry, Storage } from './storage.ts';
import { readScene, sceneSvg } from './rmscene.ts';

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

  constructor(storage: Storage) { this.storage = storage; }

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
    return { ...item, pageList: pages, original: !!original && (item.kind === 'pdf' || item.kind === 'epub') };
  }

  private file(id: string, name: string) {
    const { files } = this.find(id);
    const file = files.find((f) => f.name === name);
    if (!file || !this.storage.has(file.hash)) return null;
    return this.storage.get(file.hash);
  }

  /** The writing on a page as SVG; a blank page when there is none. */
  pageSvg(id: string, page: string) {
    const data = this.file(id, `${id}/${page}.rm`);
    return sceneSvg(readScene(data ?? Buffer.alloc(0)));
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
