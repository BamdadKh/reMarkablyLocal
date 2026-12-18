// Copies of the data folder, made while the server runs, and the way back from one.
//
// A backup is a folder that is itself a data folder: <destination>/backup-<time>/. A file that has not
// changed since the backup before is a hard link to it, so another generation costs little more than what
// is new. The databases are snapshotted first: the server stores files before the state that names them,
// so everything a snapshot refers to is there to be copied afterwards.
import fs from 'node:fs';
import path from 'node:path';
import { DatabaseSync } from 'node:sqlite';
import { Blobs, sha256 } from './blobs.ts';
import { DOC_TYPE, indexHash, lockData, parseIndex } from './storage.ts';

export interface BackupSettings {
  /** Folder to keep backups in: another disk or machine. It will hold every secret of the server. */
  to: string;
  /** How many backups to keep. */
  keep?: number;
  /** Allow a folder that looks public or synced to a cloud service. */
  allowSynced?: boolean;
}

const KEEP = 7;
const NAME = /^backup-\d{4}-\d\d-\d\dT\d\d-\d\d-\d\d-\d{3}Z$/;
/** Written last into a backup, so a folder that has it is complete. */
const MARK = 'backup.json';
const SYNCED = /^(onedrive( - .*)?|dropbox|google ?drive|my drive|icloud ?drive|nextcloud|public)$/i;

/** The path with links and junctions followed, as far as it exists. */
function real(target: string): string {
  const full = path.resolve(target);
  try {
    return fs.realpathSync.native(full);
  } catch {
    const parent = path.dirname(full);
    return parent === full ? full : path.join(real(parent), path.basename(full));
  }
}

const inside = (child: string, parent: string) => {
  const relative = path.relative(parent, child);
  return !relative.startsWith('..') && !path.isAbsolute(relative);
};

function destination(dataDir: string, settings: BackupSettings | undefined) {
  if (!settings?.to) throw new Error('no backup destination: set "backup": { "to": "<folder>" } in config.json');
  if (!path.isAbsolute(settings.to)) throw new Error(`backup.to must be a full path, not ${settings.to}`);
  const keep = settings.keep ?? KEEP;
  if (!Number.isInteger(keep) || keep < 1) throw new Error('backup.keep must be a whole number, 1 or more');
  const to = real(settings.to);
  const data = real(dataDir);
  if (inside(to, data) || inside(data, to)) throw new Error('the backup folder and the data folder must be apart');
  if (!settings.allowSynced && to.split(path.sep).some((part) => SYNCED.test(part)))
    throw new Error(`${to} looks public or synced, and a backup holds every secret of the server ` +
      '(set backup.allowSynced to use it anyway)');
  return { to, keep };
}

/** Every file below a folder, as paths relative to it. */
function filesIn(dir: string, below = ''): string[] {
  return fs.readdirSync(path.join(dir, below), { withFileTypes: true }).flatMap((entry) => {
    const relative = path.join(below, entry.name);
    return entry.isDirectory() ? filesIn(dir, relative) : [relative];
  });
}

const statOf = (file: string) => fs.statSync(file, { throwIfNoEntry: false });
const same = (a: fs.Stats, b: fs.Stats | undefined) => !!b && a.size === b.size && Math.abs(a.mtimeMs - b.mtimeMs) < 2;

const isDatabase = (file: string) => file.endsWith('.db') && !file.includes(path.sep);
const passing = (file: string) => file === 'compact.lock' || /\.(tmp|db-wal|db-shm|db-journal)$/.test(file);

function flush(file: string) {
  const fd = fs.openSync(file, 'r+');
  try { fs.fsyncSync(fd); } finally { fs.closeSync(fd); }
}

/** A complete copy of a database as of one moment, taken without stopping whoever is writing to it. */
function snapshot(source: string, target: string) {
  const db = new DatabaseSync(source);
  try {
    db.exec('PRAGMA busy_timeout = 30000');
    db.prepare('VACUUM INTO ?').run(target);
  } finally {
    db.close();
  }
  flush(target);
}

/**
 * Brings `target` up to date with the data folder, linking to `previous` where nothing changed.
 * Returns how many files disappeared while being copied, which calls for another pass.
 */
function copyPass(dataDir: string, target: string, previous: string | undefined, tick: () => void) {
  let vanished = 0;
  for (const file of filesIn(dataDir)) {
    if (isDatabase(file) || passing(file)) continue;
    tick();
    const source = path.join(dataDir, file);
    const copy = path.join(target, file);
    try {
      const now = fs.statSync(source);
      const held = statOf(copy);
      if (same(now, held)) continue;
      // never write into an existing copy: it may be shared with an older backup
      if (held) fs.rmSync(copy);
      fs.mkdirSync(path.dirname(copy), { recursive: true });
      const old = previous && path.join(previous, file);
      if (old && same(now, statOf(old))) {
        try { fs.linkSync(old, copy); continue; } catch { /* no hard links there: copy */ }
      }
      fs.copyFileSync(source, copy);
      fs.utimesSync(copy, now.atimeMs / 1000, now.mtimeMs / 1000);
      flush(copy);
    } catch (error) {
      if ((error as NodeJS.ErrnoException).code !== 'ENOENT' || fs.existsSync(source)) throw error;
      vanished++;
    }
  }
  return vanished;
}

/** The complete backups in a folder, oldest first. */
export function backups(to: string): string[] {
  if (!fs.existsSync(to)) return [];
  return fs.readdirSync(to).filter((name) => NAME.test(name) && fs.existsSync(path.join(to, name, MARK))).sort();
}

/**
 * Reads a data folder (a backup or a restored one) without changing it, and throws if something is
 * missing or damaged. `history` reads every recorded state, not only the newest.
 */
export function check(dir: string, history = false): { states: number; files: number } {
  for (const name of fs.readdirSync(dir).filter((n) => n.endsWith('.db'))) {
    const db = new DatabaseSync(path.join(dir, name), { readOnly: true });
    try {
      const result = db.prepare('PRAGMA integrity_check').get()?.integrity_check;
      if (result !== 'ok') throw new Error(`${name} is damaged: ${result}`);
    } finally {
      db.close();
    }
  }

  const db = new DatabaseSync(path.join(dir, 'server.db'), { readOnly: true });
  let roots: string[];
  try {
    roots = db.prepare('SELECT hash FROM roots ORDER BY generation DESC').all().map((r) => String(r.hash));
  } finally {
    db.close();
  }

  const blobs = new Blobs(path.join(dir, 'blobs'));
  const seen = new Set<string>();
  const read = (hash: string) => {
    seen.add(hash);
    let data: Buffer;
    try {
      data = blobs.get(hash);
    } catch (error) {
      throw new Error(`file ${hash} cannot be read: ${(error as Error).message}`);
    }
    const entries = sha256(data) === hash ? null : parseIndex(data);
    if (sha256(data) !== hash && (!entries || indexHash(entries) !== hash)) throw new Error(`file ${hash} is damaged`);
    return data;
  };
  const index = (hash: string) => {
    const entries = parseIndex(read(hash));
    if (!entries) throw new Error(`file ${hash} is not an index`);
    return entries;
  };
  for (const root of history ? roots : roots.slice(0, 1)) {
    if (!root || seen.has(root)) continue;
    for (const doc of index(root)) {
      if (seen.has(doc.hash)) continue;
      if (doc.type !== DOC_TYPE) { read(doc.hash); continue; }
      for (const file of index(doc.hash)) if (!seen.has(file.hash)) read(file.hash);
    }
  }
  return { states: roots.length, files: seen.size };
}

/** Makes a new backup, checks it, and removes the oldest beyond the number to keep. */
export async function backup(dataDir: string, settings: BackupSettings | undefined, log: (line: string) => void) {
  const { to, keep } = destination(dataDir, settings);
  if (!fs.existsSync(path.join(dataDir, 'server.db'))) throw new Error(`no server data in ${dataDir}`);
  if (path.parse(to).root.toLowerCase() === path.parse(real(dataDir)).root.toLowerCase() && process.platform === 'win32')
    log('warning: the backup is on the same drive as the data, so it will not survive the drive failing');
  fs.mkdirSync(to, { recursive: true, mode: 0o700 });

  // Packing renames files as it goes, so it must not run meanwhile. This also keeps two backups apart.
  let lock = lockData(dataDir);
  for (let waited = 0; !lock && waited < 600; waited += 5) {
    await new Promise((resolve) => setTimeout(resolve, 5000));
    lock = lockData(dataDir);
  }
  if (!lock) throw new Error('the server has been packing for ten minutes; try again later');

  try {
    for (const name of fs.readdirSync(to))
      if (name.endsWith('.partial') && NAME.test(name.slice(0, -'.partial'.length)))
        fs.rmSync(path.join(to, name), { recursive: true, force: true });
    const last = backups(to).at(-1);
    const previous = last && path.join(to, last);
    const name = `backup-${new Date().toISOString().replace(/[:.]/g, '-')}`;
    const partial = path.join(to, `${name}.partial`);
    fs.mkdirSync(partial, { mode: 0o700 });

    for (const file of fs.readdirSync(dataDir).filter(isDatabase))
      snapshot(path.join(dataDir, file), path.join(partial, file));
    // The second pass picks up what the server wrote during the first.
    copyPass(dataDir, partial, previous, lock.touch);
    let passes = 0;
    while (copyPass(dataDir, partial, previous, lock.touch))
      if (++passes === 5) throw new Error('files keep disappearing from the data folder');

    const found = check(partial);
    fs.writeFileSync(path.join(partial, MARK), JSON.stringify({ made: new Date().toISOString(), ...found }) + '\n');
    fs.renameSync(partial, path.join(to, name));
    log(`backed up to ${path.join(to, name)} (${found.states} states, ${found.files} files in the newest checked)`);

    for (const old of backups(to).slice(0, -keep)) {
      fs.rmSync(path.join(to, old), { recursive: true, force: true });
      log(`removed the old ${old}`);
    }
    return path.join(to, name);
  } finally {
    lock.release();
  }
}

/** Copies a backup into an empty or new data folder, and reads all of its history to prove it is whole. */
export function recover(from: string, dataDir: string) {
  if (!fs.existsSync(path.join(from, MARK)))
    throw new Error(`${from} is not a complete backup (give one backup-<time> folder, which has ${MARK})`);
  if (fs.existsSync(dataDir) && fs.readdirSync(dataDir).length)
    throw new Error(`${dataDir} is not empty. Stop the server and move the folder aside first`);
  fs.mkdirSync(dataDir, { recursive: true, mode: 0o700 });
  // real copies, not links: the server must not be able to change the backup
  for (const file of filesIn(from)) {
    if (file === MARK) continue;
    fs.mkdirSync(path.dirname(path.join(dataDir, file)), { recursive: true });
    fs.copyFileSync(path.join(from, file), path.join(dataDir, file), fs.constants.COPYFILE_EXCL);
  }
  return check(dataDir, true);
}
