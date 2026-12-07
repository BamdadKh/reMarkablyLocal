#!/usr/bin/env node
// A small reMarkable sync v3/v4 server for testing the desktop app's sync without the real cloud.
// State lives on disk (re-read on every request), so tests can change the "server" between runs.
//
//   node mock_sync_server.js serve <dataDir> [port=8099] [schema=3]
//   node mock_sync_server.js seed  <xochitlDir> <dataDir> [schema=3]   build blobs + root from a library
//   node mock_sync_server.js dump  <dataDir>                          list documents on the server
//   node mock_sync_server.js rename <dataDir> <docId> <newName>       change a doc's visibleName server-side
//   node mock_sync_server.js remove <dataDir> <docId>                 remove a doc server-side
//
// Run the app against it with RM_CLOUD_HOST=http://127.0.0.1:8099 RM_TEST_USER_TOKEN=test.
// Rules enforced like the real service: root updates need the current generation (else 412),
// file blobs must hash to their name (sha256), index blobs must hash-of-hashes to their name,
// x-goog-hash crc32c must match when sent, GETs need an rm-filename with the stored file's extension (the real service checks the type, not the name). MOCK_RACE_ONCE=1 answers the first root update with 412.
'use strict';
const fs = require('fs');
const path = require('path');
const http = require('http');
const crypto = require('crypto');

const sha = (b) => crypto.createHash('sha256').update(b).digest('hex');
const hoh = (hashes) => sha(Buffer.concat(hashes.map((h) => Buffer.from(h, 'hex'))));

function crc32c(buf) {
  let crc = 0xffffffff;
  for (const b of buf) {
    crc ^= b;
    for (let k = 0; k < 8; k++) crc = crc & 1 ? (0x82f63b78 ^ (crc >>> 1)) : crc >>> 1;
  }
  const out = Buffer.alloc(4);
  out.writeUInt32BE((crc ^ 0xffffffff) >>> 0);
  return out.toString('base64');
}

function parseIndex(buf) {
  const lines = buf.toString('utf8').split('\n');
  const schema = lines[0];
  let i = 1;
  if (schema === '4') i = 2;
  else if (schema !== '3') return null;
  const out = [];
  for (; i < lines.length; i++) {
    if (!lines[i]) continue;
    const f = lines[i].split(':');
    if (f.length !== 5) return null;
    out.push({ hash: f[0], type: f[1], name: f[2], sub: +f[3], size: +f[4] });
  }
  return out;
}

function buildIndex(entries, schema, id) {
  entries = [...entries].sort((a, b) => (a.name < b.name ? -1 : a.name > b.name ? 1 : 0));
  let s = schema >= 4 ? `4\n0:${id}:${entries.length}:${entries.reduce((a, e) => a + e.size, 0)}\n` : '3\n';
  for (const e of entries) s += `${e.hash}:${e.type}:${e.name}:${e.sub}:${e.size}\n`;
  return { data: Buffer.from(s), hash: hoh(entries.map((e) => e.hash)), entries };
}

class Store {
  constructor(dir) {
    this.dir = dir;
    fs.mkdirSync(path.join(dir, 'blobs'), { recursive: true });
  }
  blobPath(h) { return path.join(this.dir, 'blobs', h); }
  has(h) { return fs.existsSync(this.blobPath(h)); }
  get(h) { return fs.readFileSync(this.blobPath(h)); }
  put(h, b, name) {
    fs.writeFileSync(this.blobPath(h), b);
    if (name) fs.writeFileSync(this.blobPath(h) + '.name', name);
  }
  nameOf(h) { try { return fs.readFileSync(this.blobPath(h) + '.name', 'utf8'); } catch { return null; } }
  root() {
    try { return JSON.parse(fs.readFileSync(path.join(this.dir, 'root.json'), 'utf8')); } catch { return null; }
  }
  setRoot(hash, generation) {
    fs.writeFileSync(path.join(this.dir, 'root.json'), JSON.stringify({ hash, generation }));
  }
  putIndex(entries, schema, id) {
    const idx = buildIndex(entries, schema, id);
    this.put(idx.hash, idx.data, id === '.' ? 'root.docSchema' : id + '.docSchema');
    return idx;
  }
  docs() {
    const r = this.root();
    if (!r || !r.hash) return [];
    return parseIndex(this.get(r.hash)).map((d) => ({ ...d, files: parseIndex(this.get(d.hash)) }));
  }
  publish(docs, schema) {
    const r = this.root() || { generation: 0 };
    const idx = this.putIndex(docs.map((d) => ({ hash: d.hash, type: '80000000', name: d.name, sub: d.files.length, size: d.files.reduce((a, f) => a + f.size, 0) })), schema, '.');
    this.setRoot(idx.hash, r.generation + 1);
    return idx.hash;
  }
  writeDoc(id, files, schema) { // files: [{name, data}]
    const entries = files.map((f) => {
      const h = sha(f.data);
      this.put(h, f.data, f.name);
      return { hash: h, type: '0', name: f.name, sub: 0, size: f.data.length };
    });
    const idx = this.putIndex(entries, schema, id);
    return { hash: idx.hash, name: id, files: idx.entries };
  }
}

function seed(src, dataDir, schema) {
  const st = new Store(dataDir);
  const docs = [];
  for (const f of fs.readdirSync(src)) {
    if (!f.endsWith('.metadata')) continue;
    const id = f.slice(0, -9);
    const md = JSON.parse(fs.readFileSync(path.join(src, f), 'utf8'));
    if (md.deleted) continue;
    const files = [];
    for (const ext of ['.metadata', '.content', '.pagedata', '.pdf', '.epub'])
      if (fs.existsSync(path.join(src, id + ext))) files.push({ name: id + ext, data: fs.readFileSync(path.join(src, id + ext)) });
    const pd = path.join(src, id);
    if (fs.existsSync(pd))
      for (const p of fs.readdirSync(pd)) if (p.endsWith('.rm')) files.push({ name: `${id}/${p}`, data: fs.readFileSync(path.join(pd, p)) });
    docs.push(st.writeDoc(id, files, schema));
  }
  const h = st.publish(docs, schema);
  console.log(`seeded ${docs.length} documents, root ${h}`);
}

function serve(dataDir, port, schema) {
  const st = new Store(dataDir);
  const log = (...a) => console.log(new Date().toISOString().slice(11, 19), ...a);
  http.createServer((req, res) => {
    const chunks = [];
    req.on('data', (c) => chunks.push(c));
    req.on('end', () => {
      const body = Buffer.concat(chunks);
      const send = (code, data, type = 'application/json') => {
        res.writeHead(code, { 'Content-Type': type });
        res.end(typeof data === 'string' || Buffer.isBuffer(data) ? data : JSON.stringify(data));
        log(req.method, req.url, code, body.length ? `(${body.length} B in)` : '');
      };
      if (!/^Bearer \S+/.test(req.headers.authorization || '')) return send(401, { message: 'no token' });
      const u = new URL(req.url, 'http://x');
      if (u.pathname === '/convert/v1/handwriting' && req.method === 'POST') {
        // Stand-in for the handwriting service: checks the request shape and answers with a fixed JIIX text.
        let q;
        try { q = JSON.parse(body.toString('utf8')); } catch (e) { return send(400, 'Bad Request'); }
        const strokes = (((q.strokeGroups || [])[0] || {}).strokes) || [];
        const ok = q.contentType === 'Raw Content' && q.xDPI === 2280 && q.configuration && q.configuration.lang &&
          q.configuration.export.jiix.text.words === true && strokes.length && Number.isInteger(strokes[0].x[0]);
        if (!ok) return send(400, 'Bad Request');
        const label = `mock text from ${strokes.length} strokes`;
        return send(200, { type: 'Raw Content', elements: [{ type: 'Text', label, words: [{ label }] }], label },
          'application/vnd.myscript.jiix');
      }
      if (u.pathname === '/sync/v4/root' && req.method === 'GET') {
        const r = st.root();
        if (!r) return send(404, { message: 'root not found' });
        return send(200, { hash: r.hash, generation: r.generation, schemaVersion: schema });
      }
      if (u.pathname === '/sync/v3/root' && req.method === 'PUT') {
        const q = JSON.parse(body.toString('utf8'));
        const r = st.root() || { hash: '', generation: 0 };
        if (process.env.MOCK_RACE_ONCE && !serve.raced) { // another client wins the race once
          serve.raced = true;
          st.setRoot(r.hash, r.generation + 1);
          return send(412, { message: 'generation changed' });
        }
        if (q.generation !== r.generation) return send(412, { message: 'wrong generation' });
        if (q.hash && !st.has(q.hash)) return send(400, { message: 'root blob missing' });
        st.setRoot(q.hash, r.generation + 1);
        return send(200, { hash: q.hash, generation: r.generation + 1 });
      }
      const m = u.pathname.match(/^\/sync\/v3\/files\/([0-9a-f]{64})$/);
      if (m) {
        const h = m[1];
        // like the real service: rm-filename must have the stored file's extension (root.docSchema, <id>.docSchema, <id>.content...)
        const ext = (n) => (n || '').replace(/^.*\./, '');
        if (req.method === 'GET' && st.has(h) && st.nameOf(h) !== null && ext(req.headers['rm-filename']) !== ext(st.nameOf(h)))
          return send(400, { message: "unexpected 'rm-filename' http header" });
        if (req.method === 'GET') return st.has(h) ? send(200, st.get(h), 'application/octet-stream') : send(404, { message: 'not found' });
        if (req.method === 'PUT') {
          const gh = req.headers['x-goog-hash'];
          if (gh && gh !== `crc32c=${crc32c(body)}`) return send(400, { message: 'crc32c mismatch' });
          if (sha(body) !== h) {
            const idx = parseIndex(body);
            if (!idx || hoh([...idx].sort((a, b) => (a.name < b.name ? -1 : 1)).map((e) => e.hash)) !== h)
              return send(400, { message: 'hash mismatch' });
            for (const e of idx) if (!st.has(e.hash)) return send(400, { message: `index refers to missing ${e.name}` });
          }
          st.put(h, body, req.headers['rm-filename']);
          return send(200, '');
        }
      }
      send(404, { message: 'unknown' });
    });
  }).listen(port, '127.0.0.1', () => log(`mock sync server on http://127.0.0.1:${port}, data ${dataDir}, schema ${schema}`));
}

const [cmd, a, b, c] = process.argv.slice(2);
if (cmd === 'serve') serve(a, +(b || 8099), +(c || 3));
else if (cmd === 'seed') seed(a, b, +(c || 3));
else if (cmd === 'dump') {
  for (const d of new Store(a).docs()) {
    const md = d.files.find((f) => f.name.endsWith('.metadata'));
    const name = md ? JSON.parse(new Store(a).get(md.hash)).visibleName : '?';
    console.log(d.name, d.files.length, 'files', JSON.stringify(name));
  }
  console.log('root', JSON.stringify(new Store(a).root()));
} else if (cmd === 'rename' || cmd === 'remove') {
  const st = new Store(a);
  const schema = +(process.env.SCHEMA || 3);
  const docs = st.docs().filter((d) => cmd === 'rename' || d.name !== b);
  if (cmd === 'rename') {
    const d = docs.find((x) => x.name === b);
    const files = d.files.map((f) => ({ name: f.name, data: st.get(f.hash) }));
    const md = files.find((f) => f.name.endsWith('.metadata'));
    const j = JSON.parse(md.data);
    j.visibleName = c;
    j.lastModified = String(Date.now());
    md.data = Buffer.from(JSON.stringify(j, null, 4));
    Object.assign(d, st.writeDoc(b, files, schema));
  }
  console.log('new root', st.publish(docs, schema));
} else {
  console.log('usage: serve|seed|dump|rename|remove (see the header)');
  process.exit(1);
}
