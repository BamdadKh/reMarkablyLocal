// Updates for your own devices: the desktop app and the tablet program ask for the newest build and fetch only
// the files that changed. The builds are made on the server machine (server/deploy/build.ps1) and published into
// <data>/updates/. They contain reMarkable's files, so they are only ever given to a paired device:
//   <data>/updates/<kind>.json     what is in the newest build, signed
//   <data>/updates/files/<sha256>  its files
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

export type Kind = 'app' | 'tablet';
export interface BuildFile { path: string; sha256: string; size: number }
export interface Manifest { kind: Kind; version: number; files: BuildFile[] }

const folder = (dataDir: string) => path.join(dataDir, 'updates');
const read = (file: string) => { try { return fs.readFileSync(file); } catch { return null; } };

/** The key builds are signed with, made on first use. The tablet is given the public half. */
export function signingKey(dataDir: string) {
  const file = path.join(folder(dataDir), 'signing.pem');
  if (!fs.existsSync(file)) {
    fs.mkdirSync(folder(dataDir), { recursive: true });
    const { privateKey } = crypto.generateKeyPairSync('ed25519');
    fs.writeFileSync(file, privateKey.export({ type: 'pkcs8', format: 'pem' }), { mode: 0o600 });
  }
  const privateKey = crypto.createPrivateKey(fs.readFileSync(file));
  // the last 32 bytes of the encoded public key are the key itself
  const publicKey = crypto.createPublicKey(privateKey).export({ type: 'spki', format: 'der' }).subarray(-32);
  return { privateKey, publicKey: publicKey.toString('hex') };
}

/** What a tablet sends to show it may have the builds. Made on first use. */
export function tabletKey(dataDir: string) {
  const file = path.join(folder(dataDir), 'tablet.key');
  if (!fs.existsSync(file)) {
    fs.mkdirSync(folder(dataDir), { recursive: true });
    fs.writeFileSync(file, crypto.randomBytes(32).toString('hex'), { mode: 0o600 });
  }
  return fs.readFileSync(file, 'utf8').trim();
}

export function sameKey(a: string, b: string) {
  const [x, y] = [Buffer.from(a), Buffer.from(b)];
  return x.length === y.length && crypto.timingSafeEqual(x, y);
}

/**
 * The manifest as sent: one line per fact, easy to read without a JSON parser, then the signature over
 * everything above it.
 */
export function manifestText(manifest: Manifest, privateKey: crypto.KeyObject) {
  const body = [`kind ${manifest.kind}`, `version ${manifest.version}`,
    ...manifest.files.map((f) => `file ${f.sha256} ${f.size} ${f.path}`)].join('\n') + '\n';
  return body + `signature ${crypto.sign(null, Buffer.from(body), privateKey).toString('hex')}\n`;
}

/** Makes the files under `source` the newest build of this kind. Older files nothing lists are removed. */
export function publish(dataDir: string, kind: Kind, source: string, version: number) {
  const files = path.join(folder(dataDir), 'files');
  fs.mkdirSync(files, { recursive: true });
  const list: BuildFile[] = [];
  for (const entry of fs.readdirSync(source, { recursive: true, withFileTypes: true })) {
    if (!entry.isFile()) continue;
    const full = path.join(entry.parentPath, entry.name);
    const data = fs.readFileSync(full);
    const sha256 = crypto.createHash('sha256').update(data).digest('hex');
    if (!fs.existsSync(path.join(files, sha256))) fs.writeFileSync(path.join(files, sha256), data);
    list.push({ path: path.relative(source, full).replaceAll('\\', '/'), sha256, size: data.length });
  }
  if (!list.length) throw new Error(`nothing to publish in ${source}`);
  list.sort((a, b) => a.path.localeCompare(b.path));
  const manifest: Manifest = { kind, version, files: list };
  const target = path.join(folder(dataDir), `${kind}.json`);
  fs.writeFileSync(`${target}.new`, JSON.stringify(manifest, null, 1));
  fs.renameSync(`${target}.new`, target);
  const listed = new Set((['app', 'tablet'] as Kind[]).flatMap((k) => newest(dataDir, k)?.files.map((f) => f.sha256) ?? []));
  for (const name of fs.readdirSync(files)) if (!listed.has(name)) fs.rmSync(path.join(files, name));
  return manifest;
}

export function newest(dataDir: string, kind: Kind): Manifest | null {
  const text = read(path.join(folder(dataDir), `${kind}.json`));
  return text && JSON.parse(text.toString('utf8'));
}

/** A file of the newest build of this kind, or null: nothing else in the folder can be asked for. */
export function buildFile(dataDir: string, kind: Kind, sha256: string) {
  if (!newest(dataDir, kind)?.files.some((f) => f.sha256 === sha256)) return null;
  return read(path.join(folder(dataDir), 'files', sha256));
}
