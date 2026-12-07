// Looking at and bringing back earlier states of the library. Every restore is published as a new
// state, so a restore can itself be undone.
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { DOC_TYPE, buildIndex, sha256 } from './storage.ts';
import type { IndexEntry, Storage } from './storage.ts';

export interface State { generation: number; hash: string; device: string; created: string }
export interface Doc { id: string; entry: IndexEntry; name: string; folder: boolean; parent: string; deleted: boolean }

export class TimeMachine {
  private storage: Storage;
  private schema: number;
  private docs = new Map<string, Doc>(); // by index hash and id
  private held = new Map<string, string>(); // "root/id" -> the document's index hash in that state

  constructor(storage: Storage, schema: number) {
    this.storage = storage;
    this.schema = schema;
  }

  /** Newest first. */
  states(): State[] { return this.storage.history() as unknown as State[]; }

  /** A state from a generation number, or from a date or time: the newest one at that moment. */
  state(when: string): State {
    const states = this.states();
    if (/^\d{10,}$/.test(when)) {
      const found = states.find((s) => String(s.generation) === when);
      if (!found) throw new Error(`no state with generation ${when}`);
      return found;
    }
    // a bare date means the end of that day, local time
    const time = Date.parse(/^\d{4}-\d\d-\d\d$/.test(when) ? `${when}T23:59:59.999` : when.replace(' ', 'T'));
    if (Number.isNaN(time)) throw new Error(`not a generation or a date: ${when}`);
    const found = states.find((s) => Date.parse(s.created) <= time);
    if (!found) throw new Error(`nothing is recorded from before ${when}`);
    return found;
  }

  private doc(entry: IndexEntry): Doc {
    const key = `${entry.hash}/${entry.name}`;
    let doc = this.docs.get(key);
    if (!doc) {
      let metadata: Record<string, unknown> = {};
      const file = this.files(entry).find((f) => f.name === `${entry.name}.metadata`);
      try {
        if (file) metadata = JSON.parse(this.storage.get(file.hash).toString('utf8'));
      } catch { /* shown by its id */ }
      doc = {
        id: entry.name, entry, name: String(metadata.visibleName ?? entry.name),
        folder: metadata.type === 'CollectionType', parent: String(metadata.parent ?? ''),
        deleted: metadata.deleted === true,
      };
      this.docs.set(key, doc);
    }
    return doc;
  }

  private files(entry: IndexEntry) { return entry.type === DOC_TYPE ? this.storage.entries(entry.hash) : []; }

  tree(rootHash: string): Map<string, Doc> {
    return new Map(this.storage.entries(rootHash).map((e) => [e.name, this.doc(e)]));
  }

  /** "Folder/Notebook" as it was in that state. */
  path(tree: Map<string, Doc>, id: string): string {
    const names: string[] = [];
    const seen = new Set<string>();
    for (let doc = tree.get(id); doc && !seen.has(doc.id); doc = tree.get(doc.parent)) {
      seen.add(doc.id);
      names.unshift(doc.name);
      if (doc.parent === 'trash') names.unshift('(trash)');
    }
    return names.join('/');
  }

  private pageIds(doc: Doc): string[] {
    const file = this.files(doc.entry).find((f) => f.name === `${doc.id}.content`);
    if (!file) return [];
    try {
      const content = JSON.parse(this.storage.get(file.hash).toString('utf8'));
      if (Array.isArray(content.cPages?.pages))
        return content.cPages.pages.filter((p: { deleted?: unknown }) => !p.deleted).map((p: { id: string }) => p.id);
      return Array.isArray(content.pages) ? content.pages : [];
    } catch {
      return [];
    }
  }

  /** The files a document consisted of in that state. */
  filesAt(when: string, id: string): IndexEntry[] {
    const doc = this.tree(this.state(when).hash).get(id);
    if (!doc) throw new Error('that document did not exist in that state');
    return this.files(doc.entry);
  }

  /** What differs in one document, in words. */
  private describe(before: Doc, after: Doc): string {
    const parts: string[] = [];
    if (before.name !== after.name) parts.push(`renamed from "${before.name}"`);
    if (before.parent !== after.parent) parts.push(after.parent === 'trash' ? 'moved to trash' : 'moved');
    const pages = (doc: Doc) => new Map(this.files(doc.entry)
      .filter((f) => f.name.endsWith('.rm')).map((f) => [path.posix.basename(f.name, '.rm'), f.hash]));
    const old = pages(before);
    const now = pages(after);
    const order = this.pageIds(after);
    const oldOrder = this.pageIds(before);
    const added = order.filter((id) => !oldOrder.includes(id)).length;
    const removed = oldOrder.filter((id) => !order.includes(id)).length;
    const written = [...new Set([...now.keys(), ...old.keys()])]
      .filter((id) => now.get(id) !== old.get(id) && order.includes(id) && oldOrder.includes(id))
      .map((id) => order.indexOf(id) + 1).sort((a, b) => a - b);
    if (added) parts.push(`${added} page${added > 1 ? 's' : ''} added`);
    if (removed) parts.push(`${removed} page${removed > 1 ? 's' : ''} removed`);
    if (written.length) parts.push(`page ${written.join(', ')} changed`);
    const templates = (doc: Doc) => this.files(doc.entry).find((f) => f.name.endsWith('.pagedata'))?.hash;
    if (!added && !removed && templates(before) !== templates(after)) parts.push('template changed');
    return parts.join(', ') || 'changed';
  }

  /** What happened between two states, one line per document. */
  changes(beforeHash: string, afterHash: string, only?: string): string[] {
    const before = this.tree(beforeHash);
    const after = this.tree(afterHash);
    const lines: string[] = [];
    for (const id of new Set([...before.keys(), ...after.keys()])) {
      if (only && id !== only) continue;
      const a = before.get(id);
      const b = after.get(id);
      if (a?.entry.hash === b?.entry.hash) continue;
      if (!a || (a.deleted && b && !b.deleted)) lines.push(`+ ${this.path(after, id)}`);
      else if (!b || (b.deleted && !a.deleted)) lines.push(`- ${this.path(before, id)}`);
      else lines.push(`~ ${this.path(after, id)}: ${this.describe(a, b)}`);
    }
    return lines.sort((a, b) => a.slice(2).localeCompare(b.slice(2)));
  }

  private hashOf(root: string, id: string) {
    const key = `${root}/${id}`;
    let hash = this.held.get(key);
    if (hash === undefined) {
      hash = this.storage.entries(root).find((e) => e.name === id)?.hash ?? '';
      this.held.set(key, hash);
    }
    return hash;
  }

  /**
   * The versions of one document, newest first. Syncs from one device in quick succession count as
   * one version (the last of them), unless the gap between two is longer than `gapMs`. Syncs that
   * only noted something like the page last opened are not versions.
   */
  versions(id: string, limit = 100, gapMs = 5 * 60_000) {
    const states = this.states();
    const result: (State & { changes: string })[] = [];
    let previous: { time: number; device: string } | null = null;
    for (let i = 0; i < states.length; i++) {
      const state = states[i];
      const before = states[i + 1]?.hash ?? '';
      if (this.hashOf(state.hash, id) === this.hashOf(before, id)) continue;
      if (this.summary(before, state.hash, id) === 'changed') continue; // nothing to see
      const time = Date.parse(state.created);
      const last = result.at(-1);
      if (last && previous && state.device !== 'restore' && state.device !== 'import' && previous.device === state.device && previous.time - time <= gapMs) {
        // part of the same sitting: describe it from here to its end
        last.changes = this.summary(before, last.hash, id);
      } else {
        if (result.length === limit) break;
        result.push({ ...state, changes: this.summary(before, state.hash, id) });
      }
      previous = { time, device: state.device };
    }
    return result;
  }

  private summary(before: string, after: string, id: string) {
    const [line] = this.changes(before, after, id);
    if (!line) return 'no change overall';
    if (line.startsWith('+ ')) return 'created';
    if (line.startsWith('- ')) return 'deleted';
    return line.slice(line.indexOf(': ') + 2);
  }

  /** The newest states with their changes; with `id`, only the states that changed that document. */
  log(limit: number, id?: string) {
    const states = this.states();
    const result: (State & { changes: string[] })[] = [];
    for (let i = 0; i < states.length && result.length < limit; i++) {
      const changes = this.changes(states[i + 1]?.hash ?? '', states[i].hash, id);
      if (changes.length || !id) result.push({ ...states[i], changes });
    }
    return result;
  }

  /** The id of a document given by name, "folder/name" or the start of its id; searches all of history. */
  find(query: string): string {
    const wanted = query.toLowerCase();
    const found = new Map<string, string>();
    const seen = new Set<string>();
    for (const state of this.states()) {
      if (seen.has(state.hash)) continue;
      seen.add(state.hash);
      const tree = this.tree(state.hash);
      for (const doc of tree.values()) {
        const where = this.path(tree, doc.id);
        if (doc.id === query || (wanted.length >= 8 && doc.id.startsWith(wanted)) ||
            doc.name.toLowerCase() === wanted || where.toLowerCase() === wanted)
          if (!found.has(doc.id)) found.set(doc.id, where);
      }
    }
    if (found.size === 1) return [...found.keys()][0];
    if (!found.size) throw new Error(`no document called "${query}" in any state`);
    throw new Error(`"${query}" could be:\n${[...found].map(([id, p]) => `  ${id.slice(0, 8)}  ${p}`).join('\n')}`);
  }

  private store(data: Buffer) {
    const hash = sha256(data);
    this.storage.put(hash, data);
    return hash;
  }

  private storeIndex(entries: IndexEntry[], id: string) {
    const index = buildIndex(entries, this.schema, id);
    this.storage.put(index.hash, index.data);
    return index.hash;
  }

  /** A document entry made from `files`, with `edit` applied to its metadata. */
  private write(id: string, files: IndexEntry[], edit: (metadata: Record<string, unknown>) => void): IndexEntry {
    files = files.map((file) => {
      if (file.name !== `${id}.metadata`) return file;
      const metadata = JSON.parse(this.storage.get(file.hash).toString('utf8'));
      metadata.lastModified = String(Date.now()); // so clients see it as the newest edit
      edit(metadata);
      const data = Buffer.from(JSON.stringify(metadata, null, 4));
      return { ...file, hash: this.store(data), size: data.length };
    });
    return {
      hash: this.storeIndex(files, id), type: DOC_TYPE, name: id, sub: files.length,
      size: files.reduce((sum, f) => sum + f.size, 0),
    };
  }

  private publish(entries: IndexEntry[]) {
    const current = this.storage.root()!;
    const root = this.storage.setRoot(this.storeIndex(entries, '.'), current.generation, 'restore');
    if (!root) throw new Error('the library changed while restoring; run it again');
    return root;
  }

  /**
   * Brings a document back as it was. A folder brings back what it held and is gone now.
   * `copy` leaves the current one alone and adds the old one under a new id.
   * `page` brings back only the writing on that page (1 = first).
   */
  restore(when: string, id: string, options: { copy?: boolean; page?: number } = {}) {
    const state = this.state(when);
    const old = this.tree(state.hash);
    const wanted = old.get(id);
    if (!wanted || wanted.deleted) throw new Error('that document did not exist in that state');
    const now = this.tree(this.storage.root()!.hash);
    const entries = new Map([...now.values()].map((d) => [d.id, d.entry]));
    const alive = (docId: string) => { const d = now.get(docId); return !!d && !d.deleted && d.parent !== 'trash'; };
    const restored: string[] = [];

    const bring = (doc: Doc, parent = doc.parent) => {
      entries.set(doc.id, this.write(doc.id, this.files(doc.entry), (m) => { m.parent = parent; m.deleted = false; }));
      restored.push(this.path(old, doc.id));
    };
    /** Folders on the way that are gone come back too. */
    const parentOf = (doc: Doc, seen = new Set<string>()): string => {
      if (doc.parent === '' || doc.parent === 'trash' || alive(doc.parent)) return doc.parent;
      const folder = old.get(doc.parent);
      if (!folder || seen.has(folder.id)) return '';
      seen.add(folder.id);
      bring(folder, parentOf(folder, seen));
      return folder.id;
    };

    if (options.page !== undefined) {
      const current = now.get(id);
      if (!current || current.deleted) throw new Error('the document is gone now; restore all of it instead');
      const page = this.pageIds(wanted)[options.page - 1];
      if (!page) throw new Error(`there was no page ${options.page} in that state`);
      if (!this.pageIds(current).includes(page))
        throw new Error('that page has since been removed; use --copy to get the old document next to it');
      const ofPage = (f: IndexEntry) => f.name === `${id}/${page}.rm` || f.name === `${id}/${page}-metadata.json`;
      const files = this.files(current.entry).filter((f) => !ofPage(f)).concat(this.files(wanted.entry).filter(ofPage));
      entries.set(id, this.write(id, files, () => {}));
      restored.push(`${this.path(old, id)}, page ${options.page}`);
    } else if (options.copy) {
      if (wanted.folder) throw new Error('--copy works on documents, not folders');
      const copy = crypto.randomUUID();
      const files = this.files(wanted.entry).map((f) => ({ ...f, name: copy + f.name.slice(id.length) }));
      const name = `${wanted.name} (${new Date(state.created).toLocaleDateString('sv')})`;
      const parent = parentOf(wanted);
      entries.set(copy, this.write(copy, files, (m) => { m.visibleName = name; m.parent = parent; m.deleted = false; }));
      restored.push(name);
    } else {
      // a document that is in the trash now comes back to where it was
      bring(wanted, parentOf(wanted));
      if (wanted.folder) {
        const inside = (parent: string) => {
          for (const child of old.values()) {
            if (child.parent !== parent || child.deleted || alive(child.id)) continue;
            bring(child);
            if (child.folder) inside(child.id);
          }
        };
        inside(id);
      }
    }
    return { restored, from: state, ...this.publish([...entries.values()]) };
  }

  /** Writes a state (or one document of it) as a library folder, without touching the server. */
  export(when: string, folder: string, id?: string) {
    const state = this.state(when);
    const target = path.resolve(folder);
    if (fs.existsSync(target) && fs.readdirSync(target).length) throw new Error(`${target} is not empty`);
    fs.mkdirSync(target, { recursive: true });
    const docs = [...this.tree(state.hash).values()].filter((d) => !id || d.id === id);
    if (!docs.length) throw new Error('that document did not exist in that state');
    for (const doc of docs) {
      for (const file of this.files(doc.entry)) {
        const to = path.resolve(target, file.name);
        // names come from clients: stay inside the folder
        if (!to.startsWith(target + path.sep)) throw new Error(`refusing the file name ${file.name}`);
        fs.mkdirSync(path.dirname(to), { recursive: true });
        fs.writeFileSync(to, this.storage.get(file.hash));
      }
    }
    return { documents: docs.length, folder: target, from: state };
  }
}
