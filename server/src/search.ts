// The tablet's search, in place of reMarkable's service. The tablet keeps the index itself and searches
// it offline; all it asks of the server is what to put in it:
//   GET  /search/v1/delta                 what changed since the generation in If-None-Match
//   GET  /search/v1/<document>[/<page>]   the words of one changed document or page
//   GET/PATCH /search/v1/settings         whether search is on, and its language
// Offered are names, tags and typed text. Handwriting is not: it would have to be read first.
// The shapes come from the tablet's programs (see tablet/docs/cloud-endpoints.md).
import { DOC_TYPE } from './storage.ts';
import type { IndexEntry, Storage } from './storage.ts';
import { typedText } from './rmscene.ts';
import { HttpError } from './http.ts';

export interface Reply { status: number; body?: unknown }

export interface Change { generation: number; entryId: string; pageId?: string; deleted: boolean }

interface Tag { name: string; pageId?: string }

interface Doc {
  type: 'DocumentType' | 'CollectionType';
  title: string;
  tags: Tag[];
  pages: Map<string, string>; // page id -> hash of its .rm file
}

// The tablet gives up on a whole batch of changes when one id is not of this length.
const ID = /^[0-9a-zA-Z-]{36}$/;

export class Search {
  private storage: Storage;
  private log: (line: string) => void;
  private docs = new Map<string, Doc | null>(); // by id and index hash
  private texts = new Map<string, string>(); // typed text by .rm hash

  constructor(storage: Storage, log: (line: string) => void = () => {}) {
    this.storage = storage;
    this.log = log;
    storage.db.exec('CREATE TABLE IF NOT EXISTS search (key TEXT PRIMARY KEY, value TEXT NOT NULL)');
  }

  private json(files: IndexEntry[], name: string): Record<string, any> {
    const file = files.find((f) => f.name === name);
    try {
      return (file && JSON.parse(this.storage.get(file.hash).toString('utf8'))) || {};
    } catch {
      return {};
    }
  }

  /** A document or folder as search sees it; null for what it leaves out. */
  private doc(entry: IndexEntry | undefined): Doc | null {
    if (!entry || entry.type !== DOC_TYPE || !ID.test(entry.name)) return null;
    const key = `${entry.name}/${entry.hash}`;
    const cached = this.docs.get(key);
    if (cached !== undefined) return cached;
    const id = entry.name;
    const files = this.storage.entries(entry.hash);
    const metadata = this.json(files, `${id}.metadata`);
    let doc: Doc | null = null;
    if ((metadata.type === 'DocumentType' || metadata.type === 'CollectionType') && metadata.deleted !== true) {
      const content = this.json(files, `${id}.content`);
      const listed: unknown[] = Array.isArray(content.cPages?.pages)
        ? content.cPages.pages.filter((p: any) => !p?.deleted).map((p: any) => p?.id)
        : Array.isArray(content.pages) ? content.pages : [];
      const written = new Map(files.map((f) => [f.name, f.hash]));
      const pages = new Map<string, string>();
      for (const page of listed) {
        const hash = written.get(`${id}/${page}.rm`);
        if (typeof page === 'string' && ID.test(page) && hash) pages.set(page, hash);
      }
      const tags = (list: unknown, ofPages: boolean): Tag[] => (Array.isArray(list) ? list : [])
        .filter((t: any) => typeof t?.name === 'string' && t.name && (!ofPages || ID.test(String(t.pageId))))
        .map((t: any) => (ofPages ? { name: t.name, pageId: t.pageId } : { name: t.name }));
      doc = {
        type: metadata.type,
        title: String(metadata.visibleName ?? ''),
        tags: [...tags(content.tags, false), ...tags(content.pageTags, true)],
        pages,
      };
    }
    if (this.docs.size > 20_000) this.docs.clear();
    this.docs.set(key, doc);
    return doc;
  }

  private text(hash: string) {
    let text = this.texts.get(hash);
    if (text === undefined) {
      try {
        text = typedText(this.storage.get(hash)).trim();
      } catch (error) {
        this.log(`search: cannot read page ${hash.slice(0, 12)}: ${(error as Error).message}`);
        text = '';
      }
      if (this.texts.size > 20_000) this.texts.clear();
      this.texts.set(hash, text);
    }
    return text;
  }

  private rootAt(generation: number): string | null {
    const row = this.storage.db.prepare('SELECT hash FROM roots WHERE generation = ?').get(generation);
    return row ? String(row.hash) : null;
  }

  /** What the index needs since the state the tablet has; null when it is up to date. */
  delta(since: number) {
    const root = this.storage.root();
    const generation = root?.generation ?? 0;
    if (since === generation) return null;
    const old = this.rootAt(since); // unknown (a first time, another server): everything is new
    const from = old === null ? 0 : since;
    const index = (hash: string) => new Map(this.storage.entries(hash).map((e) => [e.name, e]));
    const before = index(old ?? '');
    const after = index(root?.hash ?? '');
    const changed: Change[] = [];
    const add = (entryId: string, pageId: string | undefined, deleted: boolean) =>
      changed.push({ generation: from, entryId, ...(pageId && { pageId }), deleted });
    for (const id of new Set([...before.keys(), ...after.keys()])) {
      if (before.get(id)?.hash === after.get(id)?.hash) continue;
      const a = this.doc(before.get(id));
      const b = this.doc(after.get(id));
      if (!b) {
        if (a) add(id, undefined, true);
        continue;
      }
      // the document first: its pages take their tags from it
      if (!a || a.type !== b.type || a.title !== b.title || JSON.stringify(a.tags) !== JSON.stringify(b.tags))
        add(id, undefined, false);
      for (const page of new Set([...(a?.pages.keys() ?? []), ...b.pages.keys()])) {
        const was = a?.pages.get(page);
        const is = b.pages.get(page);
        if (was === is) continue;
        const had = was ? this.text(was) : '';
        const has = is ? this.text(is) : '';
        // the tablet refuses a page without words, so one that lost them is taken out
        if (had !== has) add(id, page, !has);
      }
    }
    // The tablet notes each change's generation as it goes. Only the last one moves it forward, so that
    // one which stops half way asks for all of it again.
    if (changed.length) changed[changed.length - 1].generation = generation;
    return { version: 2, generation, latest: true, changed };
  }

  /** The words of a document, folder or page as they are now; null when there are none. */
  content(entryId: string, pageId?: string) {
    const root = this.storage.root();
    const doc = root && this.doc(this.storage.entries(root.hash).find((e) => e.name === entryId));
    if (!doc) return null;
    if (pageId === undefined) return { type: doc.type, metadata: { title: doc.title, tags: doc.tags } };
    const hash = doc.pages.get(pageId);
    const text = hash ? this.text(hash) : '';
    return text ? { digital: [{ id: pageId, content: text }] } : null;
  }

  private setting(key: string): unknown {
    const row = this.storage.db.prepare('SELECT value FROM search WHERE key = ?').get(key);
    return row && JSON.parse(String(row.value));
  }

  private set(key: string, value: unknown) {
    this.storage.db.prepare('INSERT INTO search (key, value) VALUES (?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value')
      .run(key, JSON.stringify(value));
  }

  settings() {
    const language = this.setting('language');
    return { searchEnabled: this.setting('searchEnabled') === true, ...(typeof language === 'string' && { language }) };
  }

  /**
   * Answers a request under /search/v1, or null if it is not one of ours. The caller has checked the
   * login; `body` reads the request's JSON.
   */
  async handle(method: string, path: string, ifNoneMatch: string | undefined,
    body: () => Promise<any>): Promise<Reply | null> {
    const rest = /^\/search\/v1\/(.+)$/.exec(path)?.[1];
    if (!rest) return null;
    if (rest === 'settings') {
      if (method === 'GET') return { status: 200, body: this.settings() };
      // the tablet's verb is a number in its program, so any of the three that change something will do
      if (!['PATCH', 'PUT', 'POST'].includes(method)) return null;
      const { searchEnabled, language } = (await body()) ?? {};
      if (typeof searchEnabled !== 'boolean') throw new HttpError(400, 'searchEnabled is required');
      this.set('searchEnabled', searchEnabled);
      if (typeof language === 'string') this.set('language', language.slice(0, 20));
      this.log(`search ${searchEnabled ? 'on' : 'off'} (${method})`);
      return { status: 200, body: this.settings() };
    }
    if (rest === 'error' && method === 'POST') {
      this.log(`search: the tablet reports ${JSON.stringify(await body()).slice(0, 500)}`);
      return { status: 200 };
    }
    if (method !== 'GET') return null;
    if (rest === 'delta') {
      const since = Number(/\d+/.exec(ifNoneMatch ?? '')?.[0] ?? 0);
      const delta = this.delta(since);
      if (!delta) return { status: 304 };
      this.log(`search delta since ${since}: ${delta.changed.length} changes`);
      return { status: 200, body: delta };
    }
    const [entryId, pageId, extra] = rest.split('/');
    if (!ID.test(entryId) || (pageId !== undefined && !ID.test(pageId)) || extra !== undefined) return null;
    const content = this.content(entryId, pageId);
    return content ? { status: 200, body: content } : { status: 404, body: { message: 'not found' } };
  }
}
