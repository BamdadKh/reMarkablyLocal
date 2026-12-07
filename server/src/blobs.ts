// The files on disk, named by hash. A file is kept in one of three forms:
//   <hash>     as received
//   <hash>.z   compressed
//   <hash>.d   the difference from another stored file ("base\nsha256 of base's bytes\n" + data)
// Nothing is ever deleted: packing only changes the form, after checking that it reads back identical.
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { compress, decompress } from './delta.ts';

export const sha256 = (data: Buffer | string) => crypto.createHash('sha256').update(data).digest('hex');
const CACHE_BYTES = 64 * 1024 * 1024;

export const isHash = (s: unknown): s is string => typeof s === 'string' && /^[0-9a-f]{64}$/.test(s);

/** Flushed to disk before it gets its name, because it may replace the only other copy. */
function writeDurably(target: string, data: Buffer) {
  const temp = `${target}.${process.pid}.${crypto.randomBytes(4).toString('hex')}.tmp`;
  const fd = fs.openSync(temp, 'wx');
  try {
    fs.writeFileSync(fd, data);
    fs.fsyncSync(fd);
  } finally {
    fs.closeSync(fd);
  }
  fs.renameSync(temp, target);
}

export class Blobs {
  readonly dir: string;

  constructor(dir: string) {
    this.dir = dir;
    fs.mkdirSync(dir, { recursive: true });
  }

  private file(hash: string, form: '' | '.z' | '.d' = '') {
    if (!isHash(hash)) throw new Error('bad hash');
    return path.join(this.dir, hash + form);
  }

  has(hash: string) {
    return fs.existsSync(this.file(hash)) || fs.existsSync(this.file(hash, '.z')) || fs.existsSync(this.file(hash, '.d'));
  }

  private readDelta(hash: string) {
    const stored = fs.readFileSync(this.file(hash, '.d'));
    return { base: stored.toString('latin1', 0, 64), baseSha: stored.toString('latin1', 65, 129), data: stored.subarray(130) };
  }

  /** The file a delta is made against, or null if this one stands alone. */
  baseOf(hash: string): string | null {
    return !fs.existsSync(this.file(hash)) && fs.existsSync(this.file(hash, '.d')) ? this.readDelta(hash).base : null;
  }

  // Recently unpacked files. Walking back through history needs each one as the base of the next.
  private recent = new Map<string, Buffer>();
  private recentBytes = 0;

  private remember(hash: string, data: Buffer) {
    this.forget(hash);
    this.recent.set(hash, data);
    this.recentBytes += data.length;
    for (const old of this.recent.keys()) {
      if (this.recentBytes <= CACHE_BYTES) break;
      this.forget(old);
    }
    return data;
  }

  private forget(hash: string) {
    this.recentBytes -= this.recent.get(hash)?.length ?? 0;
    this.recent.delete(hash);
  }

  /** A stored form of the file, or null if it is not kept that way. */
  private read(hash: string, form: '' | '.z' | '.d') {
    try {
      return fs.readFileSync(this.file(hash, form));
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code === 'ENOENT') return null;
      throw error;
    }
  }

  get(hash: string): Buffer {
    const known = this.recent.get(hash);
    if (known) return known;
    // in this order, a file being packed by another process is always found in one form or the other
    const full = this.read(hash, '');
    if (full) return full;
    const compressed = this.read(hash, '.z');
    if (compressed) return this.remember(hash, decompress(compressed));
    if (!this.read(hash, '.d')) return fs.readFileSync(this.file(hash));
    const { base, baseSha, data } = this.readDelta(hash);
    let from = this.get(base);
    // An index may have been rewritten under the same name; its earlier bytes were kept (see put).
    if (sha256(from) !== baseSha) from = this.get(baseSha);
    return this.remember(hash, decompress(data, from));
  }

  /** Stores data under hash. The caller has checked that the hash really names it. */
  put(hash: string, data: Buffer) {
    const isContent = sha256(data) === hash;
    if (this.has(hash)) {
      if (isContent) return;
      const old = this.get(hash);
      if (old.equals(data)) return;
      this.put(sha256(old), old); // deltas may be made against these bytes
    }
    writeDurably(this.file(hash), data);
    this.forget(hash);
    for (const form of ['.z', '.d'] as const) fs.rmSync(this.file(hash, form), { force: true });
  }

  /**
   * Rewrites a file that is stored as received into a smaller form: against `base` if that helps.
   * Returns the base used, '' if only compressed, null if left alone.
   */
  pack(hash: string, base?: string): string | null {
    if (!fs.existsSync(this.file(hash))) return null;
    const data = fs.readFileSync(this.file(hash));
    let form: '.z' | '.d' = '.z';
    let stored: Buffer | null = null;
    let used = '';

    // never make two files depend on each other
    let loops = false;
    for (let next: string | null = base ?? null; next; next = this.baseOf(next)) if (next === hash) loops = true;
    if (base && !loops && this.has(base)) {
      const from = this.get(base);
      const delta = compress(data, from);
      if (decompress(delta, from).equals(data)) {
        form = '.d';
        used = base;
        stored = Buffer.concat([Buffer.from(`${base}\n${sha256(from)}\n`), delta]);
      }
    }
    if (!stored || stored.length > data.length / 4) {
      const plain = compress(data);
      if ((!stored || plain.length < stored.length) && decompress(plain).equals(data)) {
        form = '.z';
        used = '';
        stored = plain;
      }
    }
    if (!stored || stored.length >= data.length * 0.95) return null; // e.g. already compressed
    writeDurably(this.file(hash, form), stored);
    fs.rmSync(this.file(hash));
    return used;
  }

  diskBytes() {
    let total = 0;
    for (const name of fs.readdirSync(this.dir)) total += fs.statSync(path.join(this.dir, name)).size;
    return total;
  }
}
