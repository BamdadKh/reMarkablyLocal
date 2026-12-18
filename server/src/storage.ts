// The library: index formats, the root and its history. No HTTP here.
// Nothing is deleted and every root is recorded, so any earlier state can be restored.
// Earlier versions are stored as differences from newer ones (see compact).
import fs from 'node:fs';
import path from 'node:path';
import { DatabaseSync } from 'node:sqlite';
import { Blobs, isHash, sha256 } from './blobs.ts';

export { isHash, sha256 };

export interface IndexEntry { hash: string; type: string; name: string; sub: number; size: number }
export interface Root { hash: string; generation: number }

export const DOC_TYPE = '80000000';
const MAX_CHAIN = 50; // how many differences may have to be applied to read the oldest version

export function parseIndex(data: Buffer): IndexEntry[] | null {
  const lines = data.toString('utf8').split('\n');
  if (lines[0] !== '3' && lines[0] !== '4') return null;
  const entries: IndexEntry[] = [];
  for (const line of lines.slice(lines[0] === '4' ? 2 : 1)) {
    if (!line) continue;
    const f = line.split(':');
    if (f.length !== 5 || !isHash(f[0])) return null;
    entries.push({ hash: f[0], type: f[1], name: f[2], sub: Number(f[3]), size: Number(f[4]) });
  }
  return entries;
}

const byName = (a: IndexEntry, b: IndexEntry) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0);

/** The name of an index blob: sha256 over its children's binary hashes, sorted by child name. */
export const indexHash = (entries: IndexEntry[]) =>
  sha256(Buffer.concat([...entries].sort(byName).map((e) => Buffer.from(e.hash, 'hex'))));

export function buildIndex(entries: IndexEntry[], schema: number, id: string) {
  const sorted = [...entries].sort(byName);
  let text = schema >= 4 ? `4\n0:${id}:${sorted.length}:${sorted.reduce((a, e) => a + e.size, 0)}\n` : '3\n';
  for (const e of sorted) text += `${e.hash}:${e.type}:${e.name}:${e.sub}:${e.size}\n`;
  return { data: Buffer.from(text), hash: indexHash(sorted) };
}

/**
 * The lock on rearranging a data folder's files, held while packing and while backing up. Null if another
 * process has it. Call touch() during long work: a lock left alone for ten minutes counts as abandoned.
 */
export function lockData(dataDir: string) {
  const lock = path.join(dataDir, 'compact.lock');
  // left behind by a process that was stopped while holding it?
  if (fs.existsSync(lock)) {
    let running = true;
    try { process.kill(Number(fs.readFileSync(lock, 'utf8')), 0); } catch { running = false; }
    if (!running || Date.now() - fs.statSync(lock).mtimeMs > 10 * 60_000) fs.rmSync(lock, { force: true });
  }
  try {
    fs.writeFileSync(lock, String(process.pid), { flag: 'wx' });
  } catch {
    return null;
  }
  return {
    touch: () => fs.utimesSync(lock, new Date(), new Date()),
    release: () => fs.rmSync(lock, { force: true }),
  };
}

export class Storage {
  readonly db: DatabaseSync;
  readonly blobs: Blobs;
  private dataDir: string;
  private compacting: Promise<number> | null = null;

  constructor(dataDir: string) {
    this.dataDir = dataDir;
    this.blobs = new Blobs(path.join(dataDir, 'blobs'));
    this.db = new DatabaseSync(path.join(dataDir, 'server.db'));
    this.db.exec(`
      PRAGMA journal_mode = WAL;
      PRAGMA busy_timeout = 5000;
      CREATE TABLE IF NOT EXISTS roots (
        generation INTEGER PRIMARY KEY, hash TEXT NOT NULL, device TEXT, created TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS chains (hash TEXT PRIMARY KEY, height INTEGER NOT NULL);
      CREATE TABLE IF NOT EXISTS state (key TEXT PRIMARY KEY, value INTEGER NOT NULL);
    `);
  }

  close() { this.db.close(); }

  has(hash: string) { return this.blobs.has(hash); }
  get(hash: string) { return this.blobs.get(hash); }

  /**
   * Stores data under hash if the hash really names it (content hash, or index hash).
   * An index name covers only its children's hashes, so a newer text with the same name
   * (e.g. a changed size) replaces the older one.
   */
  put(hash: string, data: Buffer): boolean {
    if (sha256(data) !== hash) {
      const entries = parseIndex(data);
      if (!entries || indexHash(entries) !== hash) return false;
    }
    this.blobs.put(hash, data);
    return true;
  }

  /** The entries of an index blob; none for the empty library. */
  entries(hash: string): IndexEntry[] {
    if (hash === '') return [];
    const entries = parseIndex(this.get(hash));
    if (!entries) throw new Error(`not an index: ${hash}`);
    return entries;
  }

  root(): Root | null {
    const row = this.db.prepare('SELECT hash, generation FROM roots ORDER BY generation DESC LIMIT 1').get();
    return row ? { hash: String(row.hash), generation: Number(row.generation) } : null;
  }

  history() {
    return this.db.prepare('SELECT generation, hash, device, created FROM roots ORDER BY generation DESC').all();
  }

  /** What is missing to read the whole tree under a root index. Empty = complete. */
  missingFrom(rootHash: string): string[] {
    if (rootHash === '') return [];
    if (!this.has(rootHash)) return [rootHash];
    const docs = parseIndex(this.get(rootHash));
    if (!docs) return [rootHash];
    const missing: string[] = [];
    for (const doc of docs) {
      if (!this.has(doc.hash)) { missing.push(doc.hash); continue; }
      if (doc.type !== DOC_TYPE) continue;
      for (const file of parseIndex(this.get(doc.hash)) ?? []) if (!this.has(file.hash)) missing.push(file.hash);
    }
    return missing;
  }

  /**
   * Moves the root, only if `expected` is still the current generation. Generations are
   * microsecond-sized like the original service's, so they never go backwards on a client.
   */
  setRoot(hash: string, expected: number, device: string): Root | null {
    this.db.exec('BEGIN IMMEDIATE');
    try {
      const current = this.root()?.generation ?? 0;
      if (current !== expected) { this.db.exec('ROLLBACK'); return null; }
      const generation = Math.max(current + 1, Date.now() * 1000);
      this.db.prepare('INSERT INTO roots (generation, hash, device, created) VALUES (?, ?, ?, ?)')
        .run(generation, hash, device, new Date().toISOString());
      this.db.exec('COMMIT');
      return { hash, generation };
    } catch (error) {
      this.db.exec('ROLLBACK');
      throw error;
    }
  }

  // ---- storing earlier versions compactly ----

  /** Every hash the newest state refers to. These stay stored as received, so syncing is fast. */
  private current(): Set<string> {
    const root = this.root();
    const live = new Set<string>();
    if (!root?.hash) return live;
    live.add(root.hash);
    for (const doc of this.entries(root.hash)) {
      live.add(doc.hash);
      if (doc.type === DOC_TYPE) for (const file of this.entries(doc.hash)) live.add(file.hash);
    }
    return live;
  }

  private height(hash: string) {
    return Number(this.db.prepare('SELECT height FROM chains WHERE hash = ?').get(hash)?.height ?? 0);
  }

  private packOne(hash: string, base: string | undefined) {
    const height = this.height(hash);
    if (this.blobs.pack(hash, height < MAX_CHAIN ? base : undefined)) {
      const raise = this.db.prepare(`INSERT INTO chains (hash, height) VALUES (?, ?)
        ON CONFLICT(hash) DO UPDATE SET height = max(height, excluded.height)`);
      let next = base;
      for (let h = height + 1; next && h <= MAX_CHAIN; h++, next = this.blobs.baseOf(next) ?? undefined)
        raise.run(next, h);
    }
  }

  /**
   * Turns everything that is no longer current into differences from the version that replaced it.
   * Works through the history once; later calls only look at newer states.
   * Returns how many states it went through.
   */
  compact(): Promise<number> {
    this.compacting ??= this.runCompact().finally(() => { this.compacting = null; });
    return this.compacting;
  }

  private async runCompact() {
    const lock = lockData(this.dataDir);
    if (!lock) return 0; // another process is at it
    try {
      const done = Number(this.db.prepare("SELECT value FROM state WHERE key = 'compacted'").get()?.value ?? 0);
      const roots = this.db.prepare(`SELECT generation, hash FROM roots WHERE generation >=
        coalesce((SELECT max(generation) FROM roots WHERE generation <= ?), 0) ORDER BY generation`).all(done);
      const live = this.current();
      const pause = () => new Promise((resolve) => setImmediate(resolve));
      for (let i = 1; i < roots.length; i++) {
        const before = String(roots[i - 1].hash);
        const after = String(roots[i].hash);
        const newDocs = new Map(this.entries(after).map((e) => [e.name, e]));
        const work: [string, string | undefined][] = [];
        for (const doc of this.entries(before)) {
          const next = newDocs.get(doc.name);
          if (next?.hash === doc.hash) continue;
          if (doc.type === DOC_TYPE) {
            const files = new Map((next ? this.entries(next.hash) : []).map((e) => [e.name, e.hash]));
            for (const file of this.entries(doc.hash)) work.push([file.hash, files.get(file.name)]);
          }
          work.push([doc.hash, next?.hash]);
        }
        if (before && before !== after) work.push([before, after || undefined]);
        for (const [hash, base] of work) {
          if (hash === base || live.has(hash)) continue;
          this.packOne(hash, base);
          await pause(); // keep serving requests
          lock.touch();
        }
        this.db.prepare(`INSERT INTO state (key, value) VALUES ('compacted', ?)
          ON CONFLICT(key) DO UPDATE SET value = excluded.value`).run(roots[i].generation);
      }
      return Math.max(0, roots.length - 1);
    } finally {
      lock.release();
    }
  }

  /** Publishes an earlier root again as the newest one. */
  restore(generation: number): Root {
    const row = this.db.prepare('SELECT hash FROM roots WHERE generation = ?').get(generation);
    if (!row) throw new Error(`no root with generation ${generation}`);
    return this.setRoot(String(row.hash), this.root()!.generation, 'restore')!;
  }

  /** Fills an empty server from a folder in xochitl format (tablet or desktop library). */
  importLibrary(source: string, schema: number, force = false) {
    if (this.root() && !force) throw new Error('the server already has a library (use --force to replace it)');
    const docs: IndexEntry[] = [];
    const storeIndex = (entries: IndexEntry[], id: string) => {
      const index = buildIndex(entries, schema, id);
      this.put(index.hash, index.data);
      return index.hash;
    };
    for (const name of fs.readdirSync(source)) {
      if (!name.endsWith('.metadata')) continue;
      const id = name.slice(0, -'.metadata'.length);
      if (JSON.parse(fs.readFileSync(path.join(source, name), 'utf8')).deleted) continue;
      const names = ['.metadata', '.content', '.pagedata', '.pdf', '.epub']
        .map((ext) => id + ext).filter((n) => fs.existsSync(path.join(source, n)));
      const pages = path.join(source, id);
      if (fs.existsSync(pages))
        for (const p of fs.readdirSync(pages, { withFileTypes: true })) {
          if (p.isFile()) names.push(`${id}/${p.name}`);
          else if (p.isDirectory()) // the pictures inserted on a page
            for (const f of fs.readdirSync(path.join(pages, p.name), { withFileTypes: true }))
              if (f.isFile()) names.push(`${id}/${p.name}/${f.name}`);
        }
      const files = names.map((n) => {
        const data = fs.readFileSync(path.join(source, n));
        const hash = sha256(data);
        this.put(hash, data);
        return { hash, type: '0', name: n, sub: 0, size: data.length };
      });
      docs.push({
        hash: storeIndex(files, id), type: DOC_TYPE, name: id, sub: files.length,
        size: files.reduce((a, f) => a + f.size, 0),
      });
    }
    if (!docs.length) throw new Error(`no documents found in ${source}`);
    const root = this.setRoot(storeIndex(docs, '.'), this.root()?.generation ?? 0, 'import')!;
    return { documents: docs.length, ...root };
  }
}
