// The HTTP surface the desktop app and the tablet talk to.
import http from 'node:http';
import type { IncomingMessage, ServerResponse } from 'node:http';
import { Auth, FailureLimit, WebLogin } from './auth.ts';
import type { Claims } from './auth.ts';
import type { Config } from './config.ts';
import { Notifier } from './notify.ts';
import { Search } from './search.ts';
import { Storage, isHash } from './storage.ts';
import { TimeMachine } from './timemachine.ts';
import { HttpError, SMALL_BODY, readBody, readJson } from './http.ts';
import { createSite } from './site.ts';
import { PdfPages } from './pdfrender.ts';
import { fileURLToPath } from 'node:url';
import path from 'node:path';
import { createScreenshare } from './screenshare.ts';
import { createIntegrations } from './integrations.ts';
import { createGentree } from './gentree.ts';
import { Library } from './library.ts';
import { FileManager } from './files.ts';
import { buildFile, manifestText, newest, sameKey, signingKey, tabletKey } from './updates.ts';
import { claudeRecognizer, draw, jiix, parseRequest, rawContent } from './handwriting.ts';
import type { Recognizer } from './handwriting.ts';
import { sendMail } from './mail.ts';
import type { Message } from './mail.ts';
import { SHARE_DAYS, Shares, emailFrom, pageFrom, parseForm } from './share.ts';

const CRC32C_TABLE = Uint32Array.from({ length: 256 }, (_, n) => {
  let c = n;
  for (let k = 0; k < 8; k++) c = c & 1 ? 0x82f63b78 ^ (c >>> 1) : c >>> 1;
  return c >>> 0;
});

export function crc32c(data: Buffer) {
  let crc = 0xffffffff;
  for (const byte of data) crc = CRC32C_TABLE[(crc ^ byte) & 255] ^ (crc >>> 8);
  const out = Buffer.alloc(4);
  out.writeUInt32BE((crc ^ 0xffffffff) >>> 0);
  return out.toString('base64');
}

/** OAuth bodies are form encoded; accept JSON too. */
async function readForm(req: IncomingMessage): Promise<Record<string, string>> {
  const text = (await readBody(req, SMALL_BODY)).toString('utf8');
  if (text.startsWith('{')) {
    try { return JSON.parse(text); } catch { throw new HttpError(400, 'invalid JSON'); }
  }
  return Object.fromEntries(new URLSearchParams(text));
}

function send(res: ServerResponse, status: number, body: unknown = '', type?: string) {
  const data = Buffer.isBuffer(body) ? body : Buffer.from(typeof body === 'string' ? body : JSON.stringify(body));
  res.writeHead(status, {
    'Content-Type': type ?? (Buffer.isBuffer(body) ? 'application/octet-stream'
      : typeof body === 'string' ? 'text/plain; charset=utf-8' : 'application/json'),
    'Content-Length': data.length,
    // the tablet refuses a sync reply (the root, a file) that comes without a checksum
    'x-goog-hash': `crc32c=${crc32c(data)}`,
  });
  res.end(data);
}

const bearer = (req: IncomingMessage) => /^Bearer (\S+)$/i.exec(req.headers.authorization ?? '')?.[1] ?? '';

export function createServer(config: Config, log: (line: string) => void = () => {},
  recognize: Recognizer | null = config.handwriting === 'claude'
    ? claudeRecognizer(config.claudePath, config.handwritingModel) : null) {
  let converting = 0;
  const storage = new Storage(config.dataDir);
  const auth = new Auth(storage.db, config);
  const notifier = new Notifier();
  const search = new Search(storage, log);
  const time = new TimeMachine(storage, config.schemaVersion);
  const shares = new Shares(config.dataDir);
  const scheme = /^(localhost|127\.0\.0\.1)(:|$)/.test(config.publicHost) ? 'http' : 'https';
  let sharing = 0;
  const integrations = createIntegrations(config, log, (message) => mail(message));
  const perClient = new FailureLimit(5);
  const everyone = new FailureLimit(50);

  // Behind a tunnel every connection is local, so the proxy's header names the real client.
  const clientOf = (req: IncomingMessage) =>
    String(req.headers['cf-connecting-ip'] ?? req.socket.remoteAddress);

  const web = new WebLogin(storage.db, auth);
  // a change made on the web site reaches the devices like one from any of them
  const changed = (root: { generation: number }) => {
    seen = root.generation;
    notifier.syncComplete('web');
    pack();
  };
  const library = new Library(storage, {
    assets: fileURLToPath(new URL('../../site/vendor/', import.meta.url)),
    pdfs: new PdfPages(path.join(config.dataDir, 'page-cache')),
  });
  const site = createSite(auth, web, library, new FileManager(storage, config.schemaVersion), changed,
    config.maxBodyBytes, clientOf, log);

  const screenshare = createScreenshare(notifier, config.iceServers, send, log);

  const gentree = config.gentree === true ? createGentree({
    storage, schemaVersion: config.schemaVersion, maxBodyBytes: config.maxBodyBytes, send, log,
    committed: (generation, device) => {
      seen = generation;
      notifier.syncComplete(device);
      pack();
    },
  }) : null;

  const require = (req: IncomingMessage, typ: Claims['typ']) => {
    const claims = auth.verify(bearer(req), typ);
    if (!claims) throw new HttpError(401, 'unauthorized');
    return claims;
  };

  // After a new state, older versions are packed in the background. States made on the command line
  // (restores) are also announced to the devices from here.
  let seen = storage.root()?.generation ?? 0;
  let packing: NodeJS.Timeout | undefined;
  const pack = () => {
    clearTimeout(packing);
    packing = setTimeout(() => storage.compact().catch((error) => log(`packing failed: ${error.stack}`)), 30_000);
    packing.unref();
  };
  pack();
  const watcher = setInterval(() => {
    const generation = storage.root()?.generation ?? 0;
    if (generation === seen) return;
    seen = generation;
    notifier.syncComplete('server');
    pack();
  }, 2000);
  watcher.unref();

  async function mail(message: Message) {
    if (!config.smtp) throw new HttpError(503, 'no mail account: run "node src/main.ts mail" on the server');
    try {
      await sendMail(config.smtp, message);
    } catch (error) {
      log(`mail failed: ${(error as Error).message}`);
      throw new HttpError(502, 'the mail could not be sent');
    }
  }

  async function route(req: IncomingMessage, res: ServerResponse) {
    const url = new URL(req.url ?? '/', 'http://local');
    const path = url.pathname;
    const method = req.method ?? 'GET';
    const is = (m: string, p: string) => method === m && path === p;

    // ---- no credentials needed ----
    if (is('GET', '/health')) return send(res, 200, 'ok');
    if (is('GET', '/discovery/v1/endpoints')) {
      const host = config.publicHost;
      return send(res, 200, { webapp: host, notifications: host, mqttbroker: host });
    }
    // A shared page: whoever has the link may see it, so the link is the secret.
    const shared = /^\/s\/([A-Za-z0-9_-]{24})$/.exec(path)?.[1];
    if (shared && (method === 'GET' || method === 'HEAD')) {
      const picture = shares.get(shared);
      if (!picture) return send(res, 404, 'This link has expired or was removed.');
      res.setHeader('X-Content-Type-Options', 'nosniff');
      res.setHeader('X-Robots-Tag', 'noindex');
      res.setHeader('Cache-Control', 'private, no-store');
      return send(res, 200, picture, 'image/png');
    }
    if (await site(req, res, path)) return;

    if (is('POST', '/token/json/2/device/new')) {
      const who = clientOf(req);
      if (perClient.blocked(who) || everyone.blocked('all')) throw new HttpError(429, 'too many attempts');
      const body = await readJson(req);
      const { code, deviceID, deviceDesc } = body;
      if (typeof code !== 'string' || typeof deviceID !== 'string' || !deviceID || deviceID.length > 100)
        throw new HttpError(400, 'code and deviceID are required');
      const token = auth.pair(code, deviceID, String(deviceDesc ?? '').slice(0, 100));
      if (!token) {
        perClient.fail(who);
        everyone.fail('all');
        throw new HttpError(400, 'Invalid One-time-code'); // the app looks for this text
      }
      log(`paired ${String(deviceDesc)} (${deviceID})`);
      return send(res, 200, token);
    }

    // OAuth, used by the tablet. Seen both with and without the /token prefix in its binaries.
    const oauth = /^(?:\/token)?\/oauth\/(device\/code|token|revoke)$/.exec(path)?.[1];
    if (method === 'POST' && oauth) {
      const form = await readForm(req);
      if (oauth === 'device/code') {
        const deviceId = String(form.device_id ?? form.client_id ?? 'tablet').slice(0, 100);
        const flow = auth.startDeviceFlow(deviceId);
        if (!flow) throw new HttpError(429, 'too many pending pairings');
        log(`device ${deviceId} asks to pair with code ${flow.user_code} (fields: ${Object.keys(form).join(', ')})`);
        return send(res, 200, flow);
      }
      if (oauth === 'revoke') {
        auth.revokeRefresh(String(form.token ?? ''));
        return send(res, 200);
      }
      const result = form.grant_type === 'urn:ietf:params:oauth:grant-type:device_code'
        ? auth.exchangeDeviceCode(String(form.device_code ?? ''))
        : form.grant_type === 'refresh_token' ? auth.refresh(String(form.refresh_token ?? ''))
        : { error: 'unsupported_grant_type' };
      if ('error' in result && result.error !== 'authorization_pending')
        log(`oauth token refused: ${result.error} (grant ${String(form.grant_type)})`);
      return send(res, 'error' in result ? 400 : 200, result);
    }

    // ---- device token ----
    if (is('POST', '/token/json/2/user/new'))
      return send(res, 200, auth.userToken(require(req, 'device')['device-id']));
    if (is('POST', '/token/json/3/device/delete')) {
      const claims = auth.verify(bearer(req), 'user') ?? require(req, 'device');
      auth.revoke(claims['device-id']);
      log(`unpaired ${claims['device-id']}`);
      return send(res, 204);
    }

    // ---- user token ----
    const user = () => require(req, 'user')['device-id'];

    // Newer builds of our own programs. The app shows its login; the tablet program, which has none, its key.
    const update = /^\/update\/v1\/(app|tablet)\/(manifest|[0-9a-f]{64})$/.exec(path);
    if (update && method === 'GET') {
      const kind = update[1] as 'app' | 'tablet';
      const key = String(req.headers['x-update-key'] ?? '');
      if (!(kind === 'tablet' && key && sameKey(key, tabletKey(config.dataDir)))) user();
      if (update[2] === 'manifest') {
        const manifest = newest(config.dataDir, kind);
        if (!manifest) return send(res, 404, { message: 'nothing published' });
        return send(res, 200, manifestText(manifest, signingKey(config.dataDir).privateKey));
      }
      const data = buildFile(config.dataDir, kind, update[2]);
      return data ? send(res, 200, data) : send(res, 404, { message: 'not found' });
    }

    if (method === 'GET' && (path === '/sync/v4/root' || path === '/sync/v3/root')) {
      user();
      const root = storage.root();
      if (!root) return send(res, 404, { message: 'root not found' });
      return send(res, 200, { ...root, schemaVersion: config.schemaVersion });
    }
    if (is('PUT', '/sync/v3/root') || is('PUT', '/sync/v4/root')) {
      const device = user();
      const { hash, generation, broadcast } = await readJson(req);
      if (typeof hash !== 'string' || (hash !== '' && !isHash(hash)) || typeof generation !== 'number')
        throw new HttpError(400, 'hash and generation are required');
      const missing = storage.missingFrom(hash);
      if (missing.length) {
        log(`refused root ${hash}: ${missing.length} blobs missing`);
        return send(res, 400, { message: 'incomplete tree', missing: missing.slice(0, 100) });
      }
      const root = storage.setRoot(hash, generation, device);
      if (!root) return send(res, 412, { message: 'precondition failed' });
      log(`root ${hash.slice(0, 12)} generation ${root.generation} by ${device}`);
      seen = root.generation;
      if (broadcast !== false) notifier.syncComplete(device);
      pack();
      return send(res, 200, { ...root, schemaVersion: config.schemaVersion });
    }

    const blob = /^\/sync\/v3\/files\/([0-9a-f]{64})$/.exec(path)?.[1];
    if (blob && (method === 'GET' || method === 'HEAD')) {
      user();
      if (!storage.has(blob)) return send(res, 404, { message: 'not found' });
      const data = storage.get(blob);
      return send(res, 200, data);
    }
    if (blob && method === 'PUT') {
      user();
      const data = await readBody(req, config.maxBodyBytes);
      const checksum = req.headers['x-goog-hash'];
      if (checksum && checksum !== `crc32c=${crc32c(data)}`) throw new HttpError(400, 'crc32c mismatch');
      if (!storage.put(blob, data)) throw new HttpError(400, 'hash mismatch');
      return send(res, 200);
    }

    // Reply shapes of these two come from field names in the tablet binaries; not yet seen live.
    if (is('POST', '/sync/v3/check-files')) {
      user();
      const body = await readJson(req, 4 * 1024 * 1024);
      const files = Array.isArray(body.files) ? body.files.filter(isHash) : [];
      log(`check-files: ${files.length} (${String(body.reason ?? '')})`);
      return send(res, 200, { missingFiles: files.filter((h) => !storage.has(h)) });
    }
    if (is('GET', '/sync/v3/missing')) {
      user();
      const root = storage.root();
      return send(res, 200, { hashes: root ? storage.missingFrom(root.hash) : [] });
    }

    if (path.startsWith('/integrations/v2/')) {
      user();
      const reply = await integrations(req, url);
      if (reply) return send(res, 200, reply);
    }

    // Version history, our own addition (used by the desktop app).
    const versionsOf = /^\/history\/v1\/documents\/([0-9a-zA-Z-]{1,64})$/.exec(path)?.[1];
    if (versionsOf && method === 'GET') {
      user();
      const names = new Map(auth.devices().map((d) => [String(d.id), String(d.description)]));
      return send(res, 200, {
        versions: time.versions(versionsOf).map((v) => ({
          generation: String(v.generation), created: v.created, device: names.get(v.device) ?? v.device,
          changes: v.changes, deleted: v.changes === 'deleted',
        })),
      });
    }
    const filesOf = /^\/history\/v1\/documents\/([0-9a-zA-Z-]{1,64})\/(\d{1,20})$/.exec(path);
    if (filesOf && method === 'GET') {
      user();
      let files;
      try {
        files = time.filesAt(filesOf[2], filesOf[1]);
      } catch (error) {
        throw new HttpError(409, (error as Error).message);
      }
      return send(res, 200, { files: files.map(({ name, hash, size }) => ({ name, hash, size })) });
    }
    if (is('POST', '/history/v1/restore')) {
      user();
      const { document, generation, copy } = await readJson(req);
      if (typeof document !== 'string' || typeof generation !== 'string' || !/^\d+$/.test(generation))
        throw new HttpError(400, 'document and generation are required');
      let result;
      try {
        result = time.restore(generation, document, { copy: copy === true });
      } catch (error) {
        throw new HttpError(409, (error as Error).message);
      }
      log(`restored ${document} from generation ${generation} by ${user()}`);
      seen = result.generation;
      notifier.syncComplete('server'); // every device, the asking one included
      pack();
      return send(res, 200, { generation: String(result.generation), restored: result.restored });
    }

    if (recognize && is('POST', '/convert/v1/handwriting')) {
      const device = user();
      const request = parseRequest(await readJson(req, 16 * 1024 * 1024));
      if (converting >= 2) throw new HttpError(429, 'busy');
      converting++;
      const started = Date.now();
      let text;
      try {
        text = await recognize(draw(request.strokes, request.dpi), request);
      } catch (error) {
        log(`handwriting conversion failed: ${(error as Error).message}`);
        throw new HttpError(502, 'conversion failed');
      } finally {
        converting--;
      }
      log(`converted ${request.strokes.length} strokes (${request.contentType}, ${request.lang}) ` +
        `for ${device} in ${Date.now() - started} ms`);
      if (/^text\/plain/.test(req.headers.accept ?? '')) return send(res, 200, text);
      const reply = request.contentType === 'Raw Content' ? rawContent(text, request) : jiix(text, request.contentType);
      return send(res, 200, reply, 'application/vnd.myscript.jiix');
    }

    if (is('POST', '/share/v1/email') || is('POST', '/share/v1/link')) {
      const device = user();
      // whole attachments are held in memory, so only a couple at a time
      if (sharing >= 2) throw new HttpError(429, 'busy');
      sharing++;
      try {
        const form = await parseForm(await readBody(req, config.maxBodyBytes), req.headers['content-type'] ?? '');
        if (path === '/share/v1/email') {
          const message = await emailFrom(form);
          await mail(message);
          log(`mailed ${message.attachments.length} files to ${message.to.length} recipients for ${device}`);
          return send(res, 200, {});
        }
        const { picture, mailTo } = await pageFrom(form);
        const link = `${scheme}://${config.publicHost}/s/${shares.add(picture)}`;
        if (mailTo.length && config.smtp)
          await mail({ to: mailTo, subject: 'A page shared from my reMarkable', attachments: [],
            html: `<p><a href="${link}">${link}</a></p><p>The link works for ${SHARE_DAYS} days.</p>` });
        log(`shared a page as a link for ${device}`);
        // the field the tablet reads could not be told from its program, so both likely names are sent
        return send(res, 200, { link, url: link });
      } finally {
        sharing--;
      }
    }

    if (await screenshare(req, res, path, user)) return;
    if (gentree && await gentree(req, res, url, user)) return;

    if (path.startsWith('/search/v1/')) {
      user();
      const reply = await search.handle(method, path, req.headers['if-none-match'], () => readJson(req));
      if (reply) return send(res, reply.status, reply.body);
    }

    // Telemetry: accepted so clients stop retrying, and thrown away.
    if (method === 'POST' && /^\/(sync\/reports\/v1|analytics\/)/.test(path)) {
      await readBody(req, 1024 * 1024);
      return send(res, 200);
    }

    // Anything else is something still to implement; note it (never the credentials).
    log(`not implemented: ${method} ${path} type=${req.headers['content-type'] ?? '-'} ` +
      `length=${req.headers['content-length'] ?? 0} agent=${req.headers['user-agent'] ?? '-'}`);
    return send(res, 404, { message: 'not implemented' });
  }

  const server = http.createServer((req, res) => {
    route(req, res).catch((error) => {
      const status = error instanceof HttpError ? error.status : 500;
      if (status === 500) log(`error on ${req.method} ${req.url}: ${error.stack}`);
      if (!res.headersSent && !res.destroyed) send(res, status, status === 500 ? 'internal error' : error.message);
    });
  });

  server.on('upgrade', (req, socket) => {
    const claims = req.url === '/notifications/ws/json/1' ? auth.verify(bearer(req), 'user') : null;
    if (!claims) return void socket.end('HTTP/1.1 401 Unauthorized\r\nConnection: close\r\n\r\n');
    notifier.accept(req, socket, claims['device-id']);
  });

  const close = () => new Promise<void>((resolve) => {
    clearInterval(watcher);
    clearTimeout(packing);
    notifier.close();
    server.closeAllConnections();
    server.close(async () => {
      await storage.compact().catch(() => 0); // let a running one finish before the database closes
      storage.close();
      resolve();
    });
  });

  return { server, storage, auth, web, close };
}
