// Blobs, the root index and its history. No HTTP here.
// Blobs are never deleted and every root is recorded, so any earlier state can be restored.
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { DatabaseSync } from 'node:sqlite';

export const sha256 = (data: Buffer | string) => crypto.createHash('sha256').update(data).digest('hex');
export const isHash = (s: unknown): s is string => typeof s === 'string' && /^[0-9a-f]{64}$/.test(s);

export interface IndexEntry { hash: string; type: string; name: string; sub: number; size: number }
export interface Root { hash: string; generation: number }

const DOC_TYPE = '80000000';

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

export class Storage {
  readonly db: DatabaseSync;
  private blobDir: string;

  constructor(dataDir: string) {
    this.blobDir = path.join(dataDir, 'blobs');
    fs.mkdirSync(this.blobDir, { recursive: true });
    this.db = new DatabaseSync(path.join(dataDir, 'server.db'));
    this.db.exec(`
      PRAGMA journal_mode = WAL;
      PRAGMA busy_timeout = 5000;
      CREATE TABLE IF NOT EXISTS roots (
        generation INTEGER PRIMARY KEY, hash TEXT NOT NULL, device TEXT, created TEXT NOT NULL);
    `);
  }

  close() { this.db.close(); }

  private blobPath(hash: string) {
    if (!isHash(hash)) throw new Error('bad hash');
    return path.join(this.blobDir, hash);
  }
  has(hash: string) { return fs.existsSync(this.blobPath(hash)); }
  get(hash: string) { return fs.readFileSync(this.blobPath(hash)); }

  /**
   * Stores data under hash if the hash really names it (content hash, or index hash).
   * An index name covers only its children's hashes, so a newer text with the same name
   * (e.g. a changed size) replaces the older one.
   */
  put(hash: string, data: Buffer): boolean {
    const isContent = sha256(data) === hash;
    if (!isContent) {
      const entries = parseIndex(data);
      if (!entries || indexHash(entries) !== hash) return false;
    }
    if (isContent && this.has(hash)) return true;
    const target = this.blobPath(hash);
    const temp = `${target}.${process.pid}.${crypto.randomBytes(4).toString('hex')}.tmp`;
    fs.writeFileSync(temp, data);
    fs.renameSync(temp, target);
    return true;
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
        for (const p of fs.readdirSync(pages, { withFileTypes: true })) if (p.isFile()) names.push(`${id}/${p.name}`);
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
