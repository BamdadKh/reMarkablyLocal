// Changing the library from the server: new folders, import, rename, move, trash and restore. Each change is a new
// state made the way a device makes one (the same files and index formats), so devices pick it up and
// the history can undo it. Only the files that have to change are written; all others stay as they are.
import crypto from 'node:crypto';
import { pdfPageCount } from './pdfpages.ts';
import { DOC_TYPE, buildIndex, sha256 } from './storage.ts';
import type { IndexEntry, Root, Storage } from './storage.ts';

/** A change that cannot be made; `status` is the HTTP status that says why. */
export class FileError extends Error {
  status: number;
  constructor(status: number, message: string) { super(message); this.status = status; }
}

const TRASH = 'trash';
type Json = Record<string, unknown>;
interface Doc { entry: IndexEntry; files: IndexEntry[]; metadata: Json }
interface State { root: Root | null; schema: number; entries: IndexEntry[] }

const cleanName = (name: unknown) => {
  const text = typeof name === 'string' ? name.replace(/[\u0000-\u001f\u007f]/g, ' ').trim() : '';
  if (!text) throw new FileError(400, 'Give it a name.');
  if (text.length > 200) throw new FileError(400, 'That name is too long.');
  return text;
};

/** The kind of an uploaded file, told from its contents. */
export function fileKind(data: Buffer): 'pdf' | 'epub' | null {
  if (data.subarray(0, 1024).includes('%PDF-')) return 'pdf';
  if (data.subarray(0, 4).equals(Buffer.from('PK\x03\x04')) && data.includes('META-INF/container.xml')) return 'epub';
  return null;
}

export class FileManager {
  private storage: Storage;
  private schema: number; // of the index, for a library that is still empty

  constructor(storage: Storage, schema: number) {
    this.storage = storage;
    this.schema = schema;
  }

  private state(): State {
    const root = this.storage.root();
    if (!root?.hash) return { root, schema: this.schema, entries: [] };
    // keep writing the index format the library is in
    const schema = this.storage.get(root.hash).toString('latin1', 0, 1) === '4' ? 4 : 3;
    return { root, schema, entries: this.storage.entries(root.hash) };
  }

  /** A folder or document that exists. Refuses one whose metadata cannot be read: rewriting it would lose it. */
  private read(entry: IndexEntry | undefined): Doc {
    if (!entry || entry.type !== DOC_TYPE) throw new FileError(404, 'That no longer exists.');
    const files = this.storage.entries(entry.hash);
    const file = files.find((f) => f.name === `${entry.name}.metadata`);
    let metadata: unknown;
    try {
      metadata = JSON.parse(this.storage.get(file!.hash).toString('utf8'));
    } catch { /* reported below */ }
    if (!metadata || typeof metadata !== 'object') throw new FileError(409, 'Its details cannot be read, so it is left alone.');
    if ((metadata as Json).deleted === true) throw new FileError(404, 'That no longer exists.');
    return { entry, files, metadata: metadata as Json };
  }

  private find(state: State, id: string) { return this.read(state.entries.find((e) => e.name === id)); }

  /** Refuses anything but My files ('') or a folder that is not in the trash and not inside `moving`. */
  private checkTarget(state: State, parent: string, moving?: string) {
    const seen = new Set<string>();
    for (let id = parent; id !== ''; ) {
      if (id === moving) throw new FileError(409, 'A folder cannot go inside itself.');
      if (id === TRASH) throw new FileError(409, 'That folder is in the trash.');
      if (seen.has(id)) throw new FileError(409, 'That folder cannot be used.');
      seen.add(id);
      const folder = this.find(state, id);
      if (folder.metadata.type !== 'CollectionType') throw new FileError(409, 'That is not a folder.');
      id = String(folder.metadata.parent ?? '');
    }
  }

  private file(name: string, data: Buffer): IndexEntry {
    const hash = sha256(data);
    this.storage.put(hash, data);
    return { hash, type: '0', name, sub: 0, size: data.length };
  }

  private json(name: string, value: Json) { return this.file(name, Buffer.from(JSON.stringify(value, null, 4) + '\n')); }

  private document(id: string, files: IndexEntry[], schema: number): IndexEntry {
    const index = buildIndex(files, schema, id);
    this.storage.put(index.hash, index.data);
    return { hash: index.hash, type: DOC_TYPE, name: id, sub: files.length, size: files.reduce((a, f) => a + f.size, 0) };
  }

  /** Makes `entry` part of the library, only if nothing else changed it since `state` was read. */
  private publish(state: State, entry: IndexEntry): Root {
    const entries = state.entries.filter((e) => e.name !== entry.name).concat(entry);
    const index = buildIndex(entries, state.schema, '.');
    this.storage.put(index.hash, index.data);
    if (this.storage.missingFrom(index.hash).length) throw new FileError(409, 'The library is incomplete; sync a device first.');
    const root = this.storage.setRoot(index.hash, state.root?.generation ?? 0, 'web');
    if (!root) throw new FileError(409, 'The library changed meanwhile. Try again.');
    return root;
  }

  /** Rewrites the metadata of one document, as the desktop app does when it renames or moves. */
  private edit(state: State, doc: Doc, changes: Json): Root {
    const id = doc.entry.name;
    const metadata = {
      ...doc.metadata, ...changes,
      lastModified: String(Date.now()), metadatamodified: true, modified: true, synced: false,
      version: doc.metadata.version ?? 0,
    };
    const files = doc.files.map((f) => (f.name === `${id}.metadata` ? this.json(f.name, metadata) : f));
    return this.publish(state, this.document(id, files, state.schema));
  }

  /** Null when there was nothing to change. */
  rename(id: string, name: unknown): Root | null {
    const visibleName = cleanName(name);
    const state = this.state();
    const doc = this.find(state, id);
    return doc.metadata.visibleName === visibleName ? null : this.edit(state, doc, { visibleName });
  }

  /** Into a folder, or '' for My files. Also takes something out of the trash. */
  move(id: string, parent: string): Root | null {
    const state = this.state();
    const doc = this.find(state, id);
    this.checkTarget(state, parent, id);
    return doc.metadata.parent === parent ? null : this.edit(state, doc, { parent });
  }

  /** To the trash, as the tablet does: only its parent changes, so what a folder holds goes with it. */
  trash(id: string): Root | null {
    const state = this.state();
    const doc = this.find(state, id);
    return doc.metadata.parent === TRASH ? null : this.edit(state, doc, { parent: TRASH });
  }

  /** Back to the folder it was trashed from, or to My files if that folder is gone. */
  restore(id: string): Root {
    const state = this.state();
    const doc = this.find(state, id);
    if (doc.metadata.parent !== TRASH) throw new FileError(409, 'That is not in the trash.');
    let parent = this.parentBefore(id);
    try { this.checkTarget(state, parent, id); } catch { parent = ''; }
    return this.edit(state, doc, { parent });
  }

  /** The folder it was in before it was last put in the trash, from the history. */
  private parentBefore(id: string): string {
    let previous = '';
    for (const { hash } of this.storage.history()) {
      if (!hash) continue;
      const entry = this.storage.entries(String(hash)).find((e) => e.name === id);
      if (!entry || entry.hash === previous) continue;
      previous = entry.hash;
      try {
        const parent = String(this.read(entry).metadata.parent ?? '');
        if (parent !== TRASH) return parent;
      } catch { /* a state where it cannot be read */ }
    }
    return '';
  }

  /** What the desktop app writes in the metadata of anything it has just made. */
  private fresh(type: string, visibleName: string, parent: string): Json {
    const now = String(Date.now());
    return {
      createdTime: now, deleted: false, lastModified: now, lastOpened: '', lastOpenedPage: 0,
      metadatamodified: true, modified: true, parent, pinned: false, synced: false, type, version: 0, visibleName,
    };
  }

  /** An empty folder in another, or in My files (''). */
  createFolder(name: unknown, parent: string): Root & { id: string } {
    const visibleName = cleanName(name);
    const state = this.state();
    this.checkTarget(state, parent);
    const id = crypto.randomUUID();
    const files = [this.json(`${id}.content`, { tags: [] }),
      this.json(`${id}.metadata`, this.fresh('CollectionType', visibleName, parent))];
    return { id, ...this.publish(state, this.document(id, files, state.schema)) };
  }

  /** A new document from a PDF or EPUB, with the files the desktop app makes when it imports one. */
  import(name: unknown, parent: string, data: Buffer): Root & { id: string } {
    const visibleName = cleanName(name);
    const kind = fileKind(data);
    if (!kind) throw new FileError(415, 'Only PDF and EPUB files can be imported.');
    // an EPUB's pages depend on how it is laid out: the tablet makes them when it opens it
    const count = kind === 'pdf' ? pdfPageCount(data) : 0;
    const state = this.state();
    this.checkTarget(state, parent);

    const id = crypto.randomUUID();
    const value = (v: unknown) => ({ timestamp: '1:2', value: v });
    const idx = (i: number) => 'b' + [676, 26, 1].map((n) => String.fromCharCode(97 + (Math.floor(i / n) % 26))).join('');
    const pages = Array.from({ length: count }, (_, i) => ({
      id: crypto.randomUUID(), idx: value(idx(i)), redir: value(i), template: value('Blank'),
    }));
    const content = {
      cPages: count ? { original: value(count), pages, uuids: [] } : { pages },
      coverPageNumber: -1,
      documentMetadata: {},
      extraMetadata: {},
      fileType: kind,
      fontName: '',
      formatVersion: 2,
      lineHeight: -1,
      orientation: 'portrait',
      originalPageCount: count,
      pageCount: count,
      pageTags: [],
      tags: [],
    };
    const metadata = { ...this.fresh('DocumentType', visibleName, parent), new: true };
    const files = [this.json(`${id}.content`, content), this.json(`${id}.metadata`, metadata), this.file(`${id}.${kind}`, data)];
    return { id, ...this.publish(state, this.document(id, files, state.schema)) };
  }
}
