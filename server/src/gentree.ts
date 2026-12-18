// The "generation tree" sync protocol (/gentree/v1): a second view of the same library. Every write ends
// as an ordinary new root, so /sync/v3 clients, history and restore see nothing new. Off unless
// config.json says "gentree": true. The protocol was read out of reMarkable's programs and has never been
// seen on the wire; tablet/docs/gentree.md says what is known and what is guessed.
import crypto from 'node:crypto';
import type { IncomingMessage, ServerResponse } from 'node:http';
import { HttpError, readBody, readJson } from './http.ts';
import { DOC_TYPE, buildIndex, isHash, parseIndex, sha256 } from './storage.ts';
import type { IndexEntry, Storage } from './storage.ts';

const UUID = /^\{?([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12})\}?$/i;
const SESSION_TTL = 60 * 60_000;
const MAX_SESSIONS = 100;
const MAX_OPS = 10_000;

/**
 * A gentree hash of a set of hashes: each is read as four big-endian 64-bit numbers, which are added
 * lane by lane without carry. Order does not matter.
 */
export function rollingSum(hashes: string[]) {
  const lanes = [0n, 0n, 0n, 0n];
  for (const hash of hashes)
    for (let i = 0; i < 4; i++) lanes[i] = BigInt.asUintN(64, lanes[i] + BigInt(`0x${hash.slice(i * 16, i * 16 + 16)}`));
  return lanes.map((lane) => lane.toString(16).padStart(16, '0')).join('');
}

interface Row { uuid: string; doc: string | null; hash: string; size: number; generation: number; deleted: string | null }
interface Op { path: string; hash: string; op: number }
interface Session {
  id: string; uuid: string; created: number;
  /** The document's index hash when the session started; null for a new document. */
  base: string | null;
  /** The document's files once every upload has arrived, by path. */
  files: Map<string, string>;
  uploads: Map<string, string>;
  done: boolean;
}

interface Options {
  storage: Storage;
  schemaVersion: number;
  maxBodyBytes: number;
  send: (res: ServerResponse, status: number, body?: unknown) => void;
  /** Called after a new root, to tell the other devices. */
  committed: (generation: number, device: string) => void;
  log: (line: string) => void;
}

export function createGentree({ storage, schemaVersion, maxBodyBytes, send, committed, log }: Options) {
  const sessions = new Map<string, Session>();
  storage.db.exec(`CREATE TABLE IF NOT EXISTS gentree (
    uuid TEXT PRIMARY KEY, doc TEXT, hash TEXT NOT NULL, size INTEGER NOT NULL, generation INTEGER NOT NULL,
    deleted TEXT)`);

  const rows = (where: string, ...values: (string | number)[]) =>
    storage.db.prepare(`SELECT * FROM gentree WHERE ${where} ORDER BY uuid`).all(...values) as unknown as Row[];
  const row = (uuid: string) => rows('uuid = ?', uuid)[0] as Row | undefined;
  const live = (uuid: string) => { const found = row(uuid); return found && !found.deleted ? found : undefined; };

  /**
   * Brings the table up to the newest root. It holds what sync15 does not: the generation at which each
   * document last changed, and which documents have gone.
   */
  function refresh() {
    const root = storage.root();
    if (!root) return;
    const seen = storage.db.prepare("SELECT value FROM state WHERE key = 'gentree'").get()?.value;
    if (Number(seen) === root.generation) return;
    const upsert = storage.db.prepare(`INSERT INTO gentree (uuid, doc, hash, size, generation, deleted)
      VALUES (?, ?, ?, ?, ?, NULL) ON CONFLICT(uuid) DO UPDATE SET
      doc = excluded.doc, hash = excluded.hash, size = excluded.size, generation = excluded.generation, deleted = NULL`);
    const known = new Map(rows('1').map((r) => [r.uuid, r]));
    storage.db.exec('BEGIN IMMEDIATE');
    try {
      for (const doc of storage.entries(root.hash)) {
        // the client parses these as UUIDs, and one bad entry would fail its whole reply
        if (UUID.exec(doc.name)?.[1] !== doc.name) continue;
        const old = known.get(doc.name);
        known.delete(doc.name);
        if (old && old.doc === doc.hash) continue;
        const files = parseIndex(storage.get(doc.hash));
        if (!files) continue;
        upsert.run(doc.name, doc.hash, rollingSum(files.map((f) => f.hash)),
          files.reduce((a, f) => a + f.size, 0), root.generation);
      }
      const gone = storage.db.prepare('UPDATE gentree SET doc = NULL, generation = ?, deleted = ? WHERE uuid = ?');
      for (const old of known.values())
        if (!old.deleted) gone.run(root.generation, new Date().toISOString(), old.uuid);
      storage.db.prepare(`INSERT INTO state (key, value) VALUES ('gentree', ?)
        ON CONFLICT(key) DO UPDATE SET value = excluded.value`).run(root.generation);
      storage.db.exec('COMMIT');
    } catch (error) {
      storage.db.exec('ROLLBACK');
      throw error;
    }
  }

  const library = () => ({
    generation: storage.root()?.generation ?? 0,
    hash: rollingSum(rows('deleted IS NULL').map((r) => r.hash)),
  });

  const entry = (r: Row) => r.deleted
    ? { uuid: r.uuid, generation: r.generation, deletedAt: r.deleted }
    : { uuid: r.uuid, generation: r.generation, hash: r.hash, sizeBytes: r.size };

  const payload = (body: Record<string, unknown>) => ({ payload: body });
  const entries = (list: unknown[]) => payload({ entries: list, library: library(), lastPurgeGeneration: 0 });
  const session = (s: Session) =>
    payload({ session: { id: s.id, state: s.done ? 'completed' : 'pending' }, library: library() });

  /** Publishes a new root with one document replaced, or removed (files = null). */
  function publish(uuid: string, files: IndexEntry[] | null, device: string) {
    const root = storage.root();
    const docs = storage.entries(root?.hash ?? '').filter((d) => d.name !== uuid);
    if (files) {
      const index = buildIndex(files, schemaVersion, uuid);
      if (!storage.put(index.hash, index.data)) throw new Error('built a bad document index');
      docs.push({
        hash: index.hash, type: DOC_TYPE, name: uuid, sub: files.length,
        size: files.reduce((a, f) => a + f.size, 0),
      });
    }
    const index = buildIndex(docs, schemaVersion, '.');
    if (!storage.put(index.hash, index.data)) throw new Error('built a bad root index');
    const next = storage.setRoot(index.hash, root?.generation ?? 0, device);
    if (!next) throw new HttpError(412, 'precondition failed');
    refresh();
    log(`gentree: ${files ? 'wrote' : 'deleted'} ${uuid}, generation ${next.generation} by ${device}`);
    committed(next.generation, device);
  }

  /** Commits a session once every file it names is here. */
  function complete(s: Session, device: string) {
    if (s.done || [...s.files.values()].some((hash) => !storage.has(hash))) return;
    refresh();
    if ((live(s.uuid)?.doc ?? null) !== s.base) {
      sessions.delete(s.id);
      throw new HttpError(412, 'precondition failed');
    }
    const files = [...s.files].map(([name, hash]) => ({ hash, type: '0', name, sub: 0, size: storage.get(hash).length }));
    publish(s.uuid, files, device);
    s.done = true;
  }

  function uuidOf(value: unknown) {
    const uuid = typeof value === 'string' ? UUID.exec(value)?.[1] : undefined;
    if (!uuid) throw new HttpError(400, 'a document uuid is required');
    return uuid.toLowerCase();
  }

  /** A path may only name a file of its own document; ':' and newlines would break the index format. */
  function checkPath(uuid: string, file: unknown): asserts file is string {
    if (typeof file !== 'string' || !(file.startsWith(`${uuid}.`) || file.startsWith(`${uuid}/`))
      || /[:\\\x00-\x1f]/.test(file) || file.split('/').some((part) => part === '' || part === '.' || part === '..'))
      throw new HttpError(400, 'invalid file path');
  }

  function unchanged(uuid: string, expected: unknown) {
    const current = live(uuid);
    if (typeof expected !== 'number' || expected !== (current?.generation ?? 0)) {
      // a client that creates a document again after deleting it may still hold the deleted generation
      if (!(expected === row(uuid)?.generation && !current)) throw new HttpError(412, 'precondition failed');
    }
    return current;
  }

  /**
   * The files a document ends up with. What the integers in `op` mean could not be read from the
   * programs, so every reading of them ("put this file" or "remove it") is tried, and the one that yields
   * the hash the client announced is used. No match, or two different ones: nothing is written.
   */
  function apply(before: Map<string, string>, ops: Op[], expected: string) {
    const kinds = [...new Set(ops.map((o) => o.op))];
    if (kinds.length > 4) throw new HttpError(400, 'unknown operations');
    const matches = new Map<string, { files: Map<string, string>; puts: Set<number> }>();
    for (let mask = 0; mask < 1 << kinds.length; mask++) {
      const puts = new Set(kinds.filter((_, i) => mask & (1 << i)));
      const files = new Map(before);
      for (const o of ops) if (puts.has(o.op)) files.set(o.path, o.hash); else files.delete(o.path);
      if (rollingSum([...files.values()]) !== expected) continue;
      matches.set(JSON.stringify([...files].sort()), { files, puts });
    }
    if (matches.size !== 1) {
      log(`gentree: refused operations ${kinds.join(',')}: ${matches.size} readings give the announced hash`);
      throw new HttpError(400, 'the operations do not give postEntryHash');
    }
    const [match] = matches.values();
    log(`gentree: operations ${kinds.map((k) => `${k}=${match.puts.has(k) ? 'put' : 'remove'}`).join(' ')}`);
    return match;
  }

  async function startSession(req: IncomingMessage, device: string) {
    const body = await readJson(req, 4 * 1024 * 1024);
    const uuid = uuidOf(body.uuid);
    const { postEntryHash, ops } = body;
    if (!isHash(postEntryHash) || !Array.isArray(ops) || !ops.length || ops.length > MAX_OPS)
      throw new HttpError(400, 'postEntryHash and ops are required');
    const list = ops.map((o: Record<string, unknown>): Op => {
      checkPath(uuid, o?.path);
      if (!Number.isInteger(o.op) || typeof o.hash !== 'string' || (o.hash !== '' && !isHash(o.hash)))
        throw new HttpError(400, 'invalid operation');
      return { path: o.path as string, hash: o.hash, op: o.op as number };
    });
    refresh();
    const current = unchanged(uuid, body.preEntryGeneration);
    const before = new Map((current?.doc ? storage.entries(current.doc) : []).map((f) => [f.name, f.hash]));
    const { files, puts } = apply(before, list, postEntryHash);
    // a document with no files is what DeleteEntry is for
    if (!files.size) throw new HttpError(400, 'the document would be empty');
    if ([...files.values()].some((hash) => !isHash(hash))) throw new HttpError(400, 'invalid operation');

    for (const [id, old] of sessions) if (Date.now() - old.created > SESSION_TTL) sessions.delete(id);
    while (sessions.size >= MAX_SESSIONS) sessions.delete(sessions.keys().next().value!);
    const s: Session = {
      id: crypto.randomUUID(), uuid, created: Date.now(), base: current?.doc ?? null, files, done: false,
      uploads: new Map(list.filter((o) => puts.has(o.op)).map((o) => [o.path, o.hash])),
    };
    sessions.set(s.id, s);
    complete(s, device);
    return s;
  }

  /** Returns false if the request is not a gentree one. */
  return async function gentree(req: IncomingMessage, res: ServerResponse, url: URL, user: () => string) {
    const call = /^\/gentree\/v1\/(\w+)$/.exec(url.pathname)?.[1];
    const is = (method: string, name: string) => req.method === method && call === name;
    const query = (name: string) => url.searchParams.get(name) ?? '';

    if (is('GET', 'GetEntries')) {
      user();
      const since = query('generation') || '0';
      if (!/^\d{1,19}$/.test(since)) throw new HttpError(400, 'invalid generation');
      refresh();
      // a client starting from nothing has no use for what was deleted
      const list = Number(since) ? rows('generation > ?', Number(since)) : rows('deleted IS NULL');
      send(res, 200, entries(list.map(entry)));
    } else if (is('GET', 'GetFiles')) {
      user();
      const uuid = uuidOf(query('entryUuid'));
      refresh();
      const found = row(uuid);
      if (!found) throw new HttpError(404, 'not found');
      const files = found.doc ? storage.entries(found.doc).map((f) =>
        ({ path: f.name, hash: f.hash, generation: found.generation, sizeBytes: f.size })) : [];
      send(res, 200, entries([{ ...entry(found), files }]));
    } else if (is('GET', 'GetFile')) {
      user();
      const hash = query('fileHash');
      if (!isHash(hash) || !storage.has(hash)) throw new HttpError(404, 'not found');
      send(res, 200, storage.get(hash));
    } else if (is('PUT', 'PutFile')) {
      const device = user();
      const s = sessions.get(query('sessionId'));
      if (!s) throw new HttpError(404, 'no such session');
      const hash = s.uploads.get(query('filePath'));
      if (!hash) throw new HttpError(400, 'the session does not expect this file');
      const data = await readBody(req, maxBodyBytes);
      if (sha256(data) !== hash || !storage.put(hash, data)) throw new HttpError(400, 'hash mismatch');
      complete(s, device);
      send(res, 200, session(s));
    } else if (is('POST', 'EntrySession')) {
      send(res, 200, session(await startSession(req, user())));
    } else if (is('POST', 'DeleteEntry')) {
      const device = user();
      const body = await readJson(req);
      const uuid = uuidOf(body.uuid);
      refresh();
      // deleting what is already gone succeeds, so a repeated request does no harm
      if (live(uuid)) {
        unchanged(uuid, body.preEntryGeneration);
        publish(uuid, null, device);
      }
      send(res, 200, payload({ library: library() }));
    } else {
      return false;
    }
    return true;
  };
}
