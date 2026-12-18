// Storage integrations: the tablet browses, imports from and exports to places named in config.json.
// The requests and field names come from the tablet's programs; see server/README.md.
import { createHash } from 'node:crypto';
import fs from 'node:fs/promises';
import path from 'node:path';
import type { IncomingMessage } from 'node:http';
import { HttpError, readBody } from './http.ts';

export interface IntegrationConfig {
  /** Shown on the tablet. */
  name: string;
  provider: 'folder';
  /** For "folder": an absolute path on the server machine. Nothing outside it is reachable. */
  path: string;
}

export interface Entry {
  id: string;
  /** For a file, without its extension. */
  name: string;
  modified: Date;
  size: number;
  /** Media type of a file; folders have none. */
  type?: string;
}

/** A place files live. Another service (Google Drive, Dropbox, OneDrive) is one more of these. */
export interface StorageProvider {
  /** What a folder holds, or null if there is no such folder. */
  list(folderId: string): Promise<Entry[] | null>;
  /** The ids from the top folder down to this one, both included. */
  chain(id: string): Promise<string[] | null>;
  get(id: string): Promise<Entry | null>;
  read(id: string): Promise<Buffer | null>;
  /** Stores a new file, never over an existing one. */
  add(folderId: string, name: string, extension: string, data: Buffer): Promise<Entry | null>;
}

const ROOT = 'root'; // the tablet's own name for the top folder

const TYPES: Record<string, string> = {
  pdf: 'application/pdf',
  epub: 'application/epub+zip',
  rmdoc: 'application/vnd.remarkable.rmdoc+zip',
};
const UPLOADS = new Set([...Object.keys(TYPES), 'png']);
const MAX_ENTRIES = 20_000;
const MAX_DEPTH = 4;

const digest = (text: string) => createHash('sha256').update(text).digest('hex').slice(0, 32);
const extensionOf = (name: string) => path.extname(name).slice(1).toLowerCase();

/** A file name that is safe on Windows too, without its extension. */
export function safeName(name: string) {
  const clean = name.replace(/[<>:"/\\|?*\u0000-\u001f]/g, ' ').replace(/\s+/g, ' ')
    .slice(0, 120).replace(/^[. ]+|[. ]+$/g, '');
  if (!clean) return 'Untitled';
  return /^(con|prn|aux|nul|com\d|lpt\d)(\.|$)/i.test(clean) ? `_${clean}` : clean;
}

/**
 * A folder on the server machine. Ids are hashes of paths found by reading the folder, so a client
 * can only ever name something that is in it. Links are not followed.
 */
export class FolderProvider implements StorageProvider {
  #root: string;
  #known = new Map<string, string>(); // id -> path below the root, with "/"

  constructor(root: string) { this.#root = path.resolve(root); }

  #id(relative: string) { return relative ? digest(relative) : ROOT; }

  /** The real path of an entry, only if it is still inside the folder. */
  async #locate(relative: string) {
    try {
      const base = await fs.realpath(this.#root);
      const real = await fs.realpath(path.join(base, relative));
      const inside = path.relative(base, real);
      if (inside === '..' || inside.startsWith(`..${path.sep}`) || path.isAbsolute(inside)) return null;
      return { real, stat: await fs.stat(real) };
    } catch {
      return null;
    }
  }

  async #children(relative: string) {
    const here = await this.#locate(relative);
    if (!here?.stat.isDirectory()) return null;
    const entries: (Entry & { relative: string })[] = [];
    for (const item of await fs.readdir(here.real, { withFileTypes: true })) {
      if (item.name.startsWith('.') || !(item.isDirectory() || item.isFile())) continue;
      const type = item.isFile() ? TYPES[extensionOf(item.name)] : undefined;
      if (item.isFile() && !type) continue;
      const child = relative ? `${relative}/${item.name}` : item.name;
      const entry = await this.#entry(child);
      if (!entry) continue;
      this.#known.set(entry.id, child);
      entries.push({ ...entry, relative: child });
    }
    return entries.sort((a, b) => a.name.localeCompare(b.name));
  }

  async #entry(relative: string): Promise<Entry | null> {
    const found = await this.#locate(relative);
    if (!found) return null;
    const file = found.stat.isFile();
    const base = path.posix.basename(relative);
    return {
      id: this.#id(relative),
      name: file ? base.slice(0, base.length - path.extname(base).length) : base,
      modified: found.stat.mtime,
      size: file ? found.stat.size : 0,
      type: file ? TYPES[extensionOf(base)] : undefined,
    };
  }

  /** The path behind an id. After a restart, or a change on disk, the folder is read again. */
  async #find(id: string) {
    if (id === ROOT) return '';
    const known = this.#known.get(id);
    if (known !== undefined && await this.#locate(known)) return known;
    this.#known.clear();
    const folders = [''];
    for (let i = 0; i < folders.length && this.#known.size < MAX_ENTRIES; i++)
      for (const child of await this.#children(folders[i]).catch(() => null) ?? [])
        if (!child.type) folders.push(child.relative);
    return this.#known.get(id) ?? null;
  }

  async list(folderId: string) {
    const relative = await this.#find(folderId);
    const children = relative === null ? null : await this.#children(relative);
    return children?.map(({ relative: _, ...entry }) => entry) ?? null;
  }

  async chain(id: string) {
    const relative = await this.#find(id);
    if (relative === null) return null;
    const parts = relative ? relative.split('/') : [];
    return [ROOT, ...parts.map((_, i) => this.#id(parts.slice(0, i + 1).join('/')))];
  }

  async get(id: string) {
    const relative = await this.#find(id);
    return relative === null ? null : this.#entry(relative);
  }

  async read(id: string) {
    const relative = await this.#find(id);
    const found = relative === null ? null : await this.#locate(relative);
    return found?.stat.isFile() && TYPES[extensionOf(found.real)] ? fs.readFile(found.real) : null;
  }

  async add(folderId: string, name: string, extension: string, data: Buffer) {
    const relative = await this.#find(folderId);
    const folder = relative === null ? null : await this.#locate(relative);
    if (!folder?.stat.isDirectory()) return null;
    let stem = safeName(name);
    if (extensionOf(stem) === extension) stem = safeName(stem.slice(0, -extension.length - 1));
    for (let n = 1; n <= 100; n++) {
      const file = `${stem}${n > 1 ? ` (${n})` : ''}.${extension}`;
      try {
        await fs.writeFile(path.join(folder.real, file), data, { flag: 'wx' });
      } catch (error) {
        if ((error as NodeJS.ErrnoException).code === 'EEXIST') continue;
        throw error;
      }
      const child = relative ? `${relative}/${file}` : file;
      const entry = await this.#entry(child);
      if (entry) this.#known.set(entry.id, child);
      return entry;
    }
    throw new HttpError(409, 'too many files with that name');
  }
}

const fileReply = (entry: Entry) => ({
  id: entry.id,
  name: entry.name,
  dateChanged: entry.modified.toISOString(),
  providedFileType: entry.type,
  size: entry.size,
  supportedFileTypes: [entry.type], // what the tablet offers to import it as
  restrictedFileTypes: [],
});

interface FolderReply {
  id: string;
  name: string;
  /** null means "not read yet", and the tablet asks when it needs it. An empty list means empty. */
  subFolders: FolderReply[] | null;
  files: ReturnType<typeof fileReply>[] | null;
}

/** A folder read `depth` levels down. The folders in `open` are read as well, however deep. */
async function folderReply(provider: StorageProvider, id: string, name: string, depth: number,
  open = new Set<string>()): Promise<FolderReply | null> {
  if (depth < 1 && !open.has(id)) return { id, name, subFolders: null, files: null };
  const entries = await provider.list(id);
  if (!entries) return null;
  const subFolders: FolderReply[] = [];
  for (const entry of entries.filter((e) => !e.type))
    subFolders.push(await folderReply(provider, entry.id, entry.name, depth - 1, open)
      ?? { id: entry.id, name: entry.name, subFolders: null, files: null });
  return { id, name, subFolders, files: entries.filter((e) => e.type).map(fileReply) };
}

/**
 * Answers /integrations/v2/instances and /integrations/v2/storage/…. Returns the body to send, or
 * null for a request it does not know.
 */
export function createIntegrations(config: { integrations: IntegrationConfig[]; maxBodyBytes: number },
  log: (line: string) => void = () => {}) {
  const instances = new Map<string, { name: string; added: string; provider: StorageProvider }>();
  const added = new Date().toISOString();
  for (const entry of config.integrations ?? []) {
    if (entry?.provider !== 'folder' || !entry.name || !path.isAbsolute(String(entry.path ?? ''))) {
      log(`integration ${String(entry?.name)} ignored: it needs a name, "provider": "folder" and an absolute path`);
      continue;
    }
    instances.set(digest(`folder:${entry.name}`), { name: entry.name, added, provider: new FolderProvider(entry.path) });
  }

  const missing = () => new HttpError(404, 'not found');

  return async (req: IncomingMessage, url: URL): Promise<object | Buffer | null> => {
    const method = req.method ?? 'GET';
    if (url.pathname === '/integrations/v2/instances' && method === 'GET') {
      return {
        integrations: [...instances].map(([id, { name, added }]) => ({
          id, name, added, issues: [],
          provider: 'localfs',
          providerType: 'Storage', // the tablet compares this exactly
        })),
      };
    }

    const match = /^\/integrations\/v2\/storage\/([0-9a-f]{32})\/(folders|tree|files)\/([0-9a-f]{32}|root)(\/metadata)?$/
      .exec(url.pathname);
    if (!match) return null;
    const [, instanceId, what, id, metadata] = match;
    const instance = instances.get(instanceId);
    if (!instance) throw missing();
    const { provider, name } = instance;

    if (what === 'files' && !metadata && (method === 'POST' || method === 'PUT')) {
      const extension = String(url.searchParams.get('fileType') ?? '').toLowerCase();
      if (!UPLOADS.has(extension)) throw new HttpError(400, 'unsupported file type');
      const data = await readBody(req, config.maxBodyBytes);
      if (!data.length) throw new HttpError(400, 'empty file');
      const entry = await provider.add(id, url.searchParams.get('name') ?? '', extension, data);
      if (!entry) throw missing();
      log(`integration ${name}: received a ${extension} file of ${data.length} bytes`);
      return { id: entry.id, name: entry.name };
    }
    if (method !== 'GET' || (metadata && what !== 'files')) return null;

    if (what === 'folders') {
      const depth = Math.min(Math.max(Number(url.searchParams.get('folderDepth')) || 1, 1), MAX_DEPTH);
      const folder = id === ROOT ? { name } : await provider.get(id);
      const reply = folder && await folderReply(provider, id, folder.name, depth);
      if (!reply) throw missing();
      return reply;
    }
    if (what === 'tree') { // the folders leading to an entry, from the top
      const chain = await provider.chain(id);
      const reply = chain && await folderReply(provider, ROOT, name, 1, new Set(chain));
      if (!reply) throw missing();
      return reply;
    }
    if (metadata) {
      const entry = id === ROOT ? { id, name } : await provider.get(id);
      if (!entry) throw missing();
      // the tablet wants both keys; we draw no thumbnails
      return { id, name: entry.name, thumbnail: '' };
    }
    const data = await provider.read(id);
    if (!data) throw missing();
    log(`integration ${name}: sent a file of ${data.length} bytes`);
    return data;
  };
}
