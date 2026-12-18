// The web site, for the owner only, behind a password set on the server machine (node src/main.ts password):
// the library (browse folders, read notebooks and PDFs; new folders, import, rename, move, trash) and pairing (codes, approving tablets, unpairing).
// The pages are in the top-level site/ folder; it is our own page, laid out like reMarkable's web app and account pages.
import fs from 'node:fs';
import type { IncomingMessage, ServerResponse } from 'node:http';
import { FailureLimit, WebLogin } from './auth.ts';
import type { Auth } from './auth.ts';
import { FileError } from './files.ts';
import type { FileManager } from './files.ts';
import { HttpError, readBody, readJson } from './http.ts';
import type { Library } from './library.ts';
import type { Root } from './storage.ts';

const COOKIE = 'rml_session';
// Addresses the page answers to. The /device ones are those of reMarkable's account site, which the apps link to.
const PAGES = /^\/(|pair|myfiles|favorites|trash|folder\/[\w-]{1,64}|document\/[\w-]{1,64}|device(\/(remarkable|apps|desktop|browser)(\/connect)?)?)$/;
const FILES: Record<string, string> = { '/site/site.js': 'text/javascript', '/site/site.css': 'text/css' };
const TYPES: Record<string, string> = { woff2: 'font/woff2', woff: 'font/woff', ttf: 'font/ttf', otf: 'font/otf' };
const folder = new URL('../../site/', import.meta.url);
const read = (name: string) => fs.readFileSync(new URL(name, folder));
const ID = '[0-9a-zA-Z-]{1,64}';
// types no HTML form can send, so another site cannot make a browser send one without asking first
const UPLOADS = /^application\/(pdf|epub\+zip|octet-stream)\b/;

const HEADERS = {
  'Content-Security-Policy': "default-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'self'",
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer', // a pairing link carries a code
  'Cache-Control': 'no-store',
};

function reply(res: ServerResponse, status: number, body: unknown, type = 'application/json', extra = {}) {
  const data = Buffer.isBuffer(body) ? body : Buffer.from(typeof body === 'string' ? body : JSON.stringify(body));
  res.writeHead(status, { ...HEADERS, 'Content-Type': type, 'Content-Length': data.length, ...extra });
  res.end(data);
}

const cookieOf = (req: IncomingMessage) =>
  /(?:^|;\s*)rml_session=([^;]+)/.exec(req.headers.cookie ?? '')?.[1] ?? '';

/** Only a local address may get a cookie without Secure; through a tunnel the page is always https. */
const local = (req: IncomingMessage) =>
  !req.headers['cf-connecting-ip'] && /^(localhost|127\.0\.0\.1|\[::1\])(:\d+)?$/.test(req.headers.host ?? '');

function cookie(req: IncomingMessage, value: string, maxAge: number) {
  return `${COOKIE}=${value}; Path=/; HttpOnly; SameSite=Strict; Max-Age=${maxAge}${local(req) ? '' : '; Secure'}`;
}

export function createSite(auth: Auth, web: WebLogin, library: Library, files: FileManager,
  changed: (root: Root) => void, maxUpload: number, clientOf: (req: IncomingMessage) => string,
  log: (line: string) => void) {
  const pages = { html: read('index.html'), js: read('site.js'), css: read('site.css') };
  const perClient = new FailureLimit(5);
  const everyone = new FailureLimit(30);
  let uploading = 0;

  /** Makes a change to the library and tells the devices; a change that found nothing to do tells no one. */
  function change<T extends Root | null>(what: () => T): T {
    let root: T;
    try {
      root = what();
    } catch (error) {
      if (error instanceof FileError) throw new HttpError(error.status, error.message);
      throw error;
    }
    if (root) changed(root);
    return root;
  }

  /** A PDF or EPUB as the request body; its name and folder come in headers. */
  async function upload(req: IncomingMessage) {
    if (Number(req.headers['content-length'] ?? 0) > maxUpload) throw new HttpError(413, 'That file is too large.');
    // whole files are held in memory, so only a couple at a time
    if (uploading >= 2) throw new HttpError(429, 'Busy with other imports. Try again in a moment.');
    uploading++;
    try {
      let name: string;
      try { name = decodeURIComponent(String(req.headers['x-file-name'] ?? '')); }
      catch { throw new HttpError(400, 'bad file name'); }
      const parent = String(req.headers['x-folder'] ?? '');
      const data = await readBody(req, maxUpload);
      const { id } = change(() => files.import(name, parent, data));
      log(`imported ${data.length} bytes on the web site as ${id}`);
      return { id };
    } finally {
      uploading--;
    }
  }

  /** Handles the request if it belongs to the site; false otherwise. */
  return async function site(req: IncomingMessage, res: ServerResponse, path: string): Promise<boolean> {
    const method = req.method ?? 'GET';
    if (method === 'GET' && PAGES.test(path)) return reply(res, 200, pages.html, 'text/html; charset=utf-8'), true;
    if (method === 'GET' && FILES[path])
      return reply(res, 200, path.endsWith('.js') ? pages.js : pages.css, `${FILES[path]}; charset=utf-8`), true;
    // Fonts copied from your own desktop app by tools/setup-site.js (never committed); the page falls back without.
    const vendor = /^\/site\/vendor\/([\w.-]{1,80})\.(woff2|woff|ttf|otf)$/.exec(path);
    if (method === 'GET' && vendor) {
      let data: Buffer;
      try { data = read(`vendor/${vendor[1]}.${vendor[2]}`); }
      // Without this Cloudflare has browsers remember a missing font for hours.
      catch { return reply(res, 404, 'not found', 'text/plain', { 'Cache-Control': 'no-store' }), true; }
      return reply(res, 200, data, TYPES[vendor[2]], { 'Cache-Control': 'max-age=86400' }), true;
    }
    if (!path.startsWith('/site/api/')) return false;

    const action = path.slice('/site/api/'.length);
    const signedIn = web.check(cookieOf(req));

    if (method === 'GET' && action === 'state') {
      if (!signedIn) return reply(res, 200, { signedIn: false, passwordSet: web.hasPassword() }), true;
      return reply(res, 200, {
        signedIn: true,
        waiting: auth.waiting(),
        devices: auth.devices().map((d) => ({
          id: String(d.id), description: String(d.description), paired: String(d.paired), revoked: !!d.revoked,
        })),
      }), true;
    }

    if (method === 'GET') {
      if (!signedIn) throw new HttpError(401, 'Sign in first.');
      const missing = (error: unknown) => new HttpError(404, (error as Error).message);
      if (action === 'library') return reply(res, 200, { items: library.items() }), true;
      const doc = new RegExp(`^documents/(${ID})$`).exec(action);
      if (doc) {
        try { return reply(res, 200, library.document(doc[1])), true; } catch (error) { throw missing(error); }
      }
      const page = new RegExp(`^documents/(${ID})/pages/(${ID})\\.(svg|png)$`).exec(action);
      if (page) {
        let data: string | Buffer | null;
        try {
          data = page[3] === 'svg' ? await library.pageSvg(page[1], page[2]) : library.thumbnail(page[1], page[2]);
        } catch (error) { throw missing(error); }
        if (!data) throw new HttpError(404, 'no thumbnail');
        return reply(res, 200, data, page[3] === 'svg' ? 'image/svg+xml' : 'image/png', { 'Cache-Control': 'private, max-age=60' }), true;
      }
      const original = new RegExp(`^documents/(${ID})/original$`).exec(action);
      if (original) {
        let file;
        try { file = library.original(original[1]); } catch (error) { throw missing(error); }
        if (!file) throw new HttpError(404, 'This document has no PDF or EPUB.');
        const name = encodeURIComponent(`${file.name}.${file.kind}`);
        // shown by the browser's own PDF viewer, which a strict content policy would stop
        const headers = { 'Content-Disposition': `${file.kind === 'pdf' ? 'inline' : 'attachment'}; filename*=UTF-8''${name}`,
          'Content-Security-Policy': "frame-ancestors 'self'" };
        return reply(res, 200, file.data, file.kind === 'pdf' ? 'application/pdf' : 'application/epub+zip', headers), true;
      }
      throw new HttpError(404, 'not found');
    }

    if (method !== 'POST') throw new HttpError(405, 'method not allowed');
    // A form on another site cannot send JSON or a file type, and a fetch from one is stopped by the Origin check.
    const importing = action === 'import';
    if (!(importing ? UPLOADS : /^application\/json\b/).test(req.headers['content-type'] ?? ''))
      throw new HttpError(415, importing ? 'PDF or EPUB only' : 'JSON only');
    const origin = req.headers.origin;
    if (origin && new URL(origin).host !== req.headers.host) throw new HttpError(403, 'wrong origin');
    if (importing) {
      if (!signedIn) throw new HttpError(401, 'Sign in first.');
      return reply(res, 200, await upload(req)), true;
    }
    const body = await readJson(req);

    if (action === 'login') {
      const who = clientOf(req);
      if (perClient.blocked(who) || everyone.blocked('all')) throw new HttpError(429, 'Too many attempts. Wait ten minutes.');
      const token = typeof body.password === 'string' ? web.login(body.password) : null;
      if (!token) {
        perClient.fail(who);
        everyone.fail('all');
        log(`web sign-in refused for ${who}`);
        throw new HttpError(401, 'Wrong password.');
      }
      log(`web sign-in from ${who}`);
      return reply(res, 200, {}, 'application/json', { 'Set-Cookie': cookie(req, token, 7 * 24 * 3600) }), true;
    }
    if (action === 'logout')
      return reply(res, 200, {}, 'application/json', { 'Set-Cookie': cookie(req, '', 0) }), true;

    if (!signedIn) throw new HttpError(401, 'Sign in first.');
    if (action === 'approve') {
      if (typeof body.code !== 'string' || !auth.approve(body.code))
        throw new HttpError(404, 'No device is waiting with that code. Codes last ten minutes.');
      log(`approved ${body.code} on the web site`);
      return reply(res, 200, {}), true;
    }
    if (action === 'code') {
      log('desktop pairing code made on the web site');
      return reply(res, 200, { code: auth.newCode(), expiresIn: 600 }), true;
    }
    if (action === 'folders') {
      if (typeof body.parent !== 'string') throw new HttpError(400, 'parent is required');
      const { id } = change(() => files.createFolder(body.name, body.parent as string));
      log(`new folder ${id} on the web site`);
      return reply(res, 200, { id }), true;
    }
    const edit = new RegExp(`^documents/(${ID})/(rename|move|trash|restore)$`).exec(action);
    if (edit) {
      const [, id, what] = edit;
      if (what === 'move' && typeof body.parent !== 'string') throw new HttpError(400, 'parent is required');
      const root = change(() => what === 'rename' ? files.rename(id, body.name)
        : what === 'move' ? files.move(id, body.parent as string)
        : what === 'trash' ? files.trash(id) : files.restore(id));
      if (root) log(`${what} ${id} on the web site`);
      return reply(res, 200, {}), true;
    }
    if (action === 'revoke') {
      if (typeof body.id !== 'string' || !auth.revoke(body.id)) throw new HttpError(404, 'No such device.');
      log(`unpaired ${body.id} on the web site`);
      return reply(res, 200, {}), true;
    }
    throw new HttpError(404, 'not found');
  };
}
