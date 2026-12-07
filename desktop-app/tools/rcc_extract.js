// Qt rcc resource extractor: finds every qt_resource_struct / qt_resource_name /
// qt_resource_data triple compiled into a PE binary and dumps the files.
// usage: node rcc_extract.js <binary> <outdir>
'use strict';
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const [, , binPath, outDir] = process.argv;
if (!binPath || !outDir) { console.error('usage: node rcc_extract.js <binary> <outdir>'); process.exit(1); }
const buf = fs.readFileSync(binPath);
const N = buf.length;

function qtHash(codes) {
  let h = 0;
  for (const c of codes) {
    h = ((h << 4) + c) >>> 0;
    h = (h ^ ((h & 0xf0000000) >>> 23)) >>> 0;
    h = (h & 0x0fffffff) >>> 0;
  }
  return h;
}

// 1. find all valid rcc name records: u16 len, u32 hash, utf16be name
function nameAt(p) {
  if (p < 0 || p + 6 > N) return null;
  const len = buf.readUInt16BE(p);
  if (len < 1 || len > 255 || p + 6 + len * 2 > N) return null;
  const codes = [];
  for (let i = 0; i < len; i++) codes.push(buf.readUInt16BE(p + 6 + i * 2));
  if (codes.some(c => c < 0x20)) return null;
  if (qtHash(codes) !== buf.readUInt32BE(p + 2)) return null;
  return String.fromCharCode(...codes);
}

// 2. find tree roots: entry 0 = name 0, flags 2 (dir), count, first child 1
const ENTRY = { 2: 22, 3: 22, 1: 14 };
function parseTree(t, esz) {
  const ent = i => {
    const p = t + i * esz;
    if (p + esz > N) return null;
    const nameOff = buf.readUInt32BE(p), flags = buf.readUInt16BE(p + 4);
    if (flags & 2) return { dir: true, nameOff, flags, count: buf.readUInt32BE(p + 6), first: buf.readUInt32BE(p + 10) };
    return { dir: false, nameOff, flags, dataOff: buf.readUInt32BE(p + 10) };
  };
  return ent;
}

const roots = [];
for (let p = 0; p + 22 <= N; p++) {
  // root entry: 00000000 0002 <count> 00000001
  if (buf[p] || buf[p + 1] || buf[p + 2] || buf[p + 3] || buf[p + 4] || buf[p + 5] !== 2) continue;
  if (buf.readUInt32BE(p + 10) !== 1) continue;
  const cnt = buf.readUInt32BE(p + 6);
  if (cnt < 1 || cnt > 4096) continue;
  roots.push(p);
}

const results = [];
for (const t of roots) {
  for (const esz of [22, 14]) {
    const ent = parseTree(t, esz);
    // collect entries reachable
    const entries = [];
    const seen = new Set();
    let ok = true;
    (function walk(i, depth) {
      if (!ok || depth > 64 || seen.has(i) || seen.size > 100000) { ok = ok && !seen.has(i) && depth <= 64; return; }
      seen.add(i);
      const e = ent(i);
      if (!e) { ok = false; return; }
      e.idx = i;
      entries.push(e);
      if (e.dir) {
        if (e.count > 100000 || e.first <= i) { if (i !== 0 || e.first !== 1) { ok = false; return; } }
        for (let k = 0; k < e.count; k++) walk(e.first + k, depth + 1);
      }
    })(0, 0);
    if (!ok || entries.length < 2) continue;
    // find names base: try candidates near the tree first
    const nonRoot = entries.filter(e => e.idx !== 0);
    const probe = nonRoot[0];
    let namesBase = -1;
    const tryBase = b => nonRoot.every(e => nameAt(b + e.nameOff) !== null);
    // names array is usually right before the tree; scan outward
    for (let d = 0; d < 4 * 1024 * 1024 && namesBase < 0; d++) {
      for (const b of [t - d, t + d]) {
        if (b < 0) continue;
        if (nameAt(b + probe.nameOff) !== null && tryBase(b)) { namesBase = b; break; }
      }
    }
    if (namesBase < 0) continue;
    const files = nonRoot.filter(e => !e.dir);
    // find data base
    const plausible = (b, e) => {
      const p = b + e.dataOff;
      if (p < 0 || p + 4 > N) return false;
      const len = buf.readUInt32BE(p);
      if (len > N || p + 4 + len > N) return false;
      if (e.flags & 1) { // zlib: u32 uncompressed size + zlib stream
        return len >= 6 && buf[p + 8] === 0x78;
      }
      if (e.flags & 4) return len >= 4 && buf.readUInt32LE(p + 4) === 0xfd2fb528;
      return true;
    };
    // rcc writes the blobs back to back: each offset must equal prev + 4 + len (+ small padding)
    const offs = [...new Set(files.map(e => e.dataOff))].sort((a, b) => a - b);
    const chained = b => {
      for (let i = 0; i + 1 < offs.length; i++) {
        const end = offs[i] + 4 + buf.readUInt32BE(b + offs[i]);
        if (offs[i + 1] < end || offs[i + 1] - end > 16) return false;
      }
      return true;
    };
    let dataBase = -1;
    const first = files.reduce((a, e) => (a && a.dataOff < e.dataOff ? a : e), null);
    if (first) {
      // strict pass: rcc emits data immediately followed by the name table,
      // so the last blob must end at namesBase (allowing a few pad bytes)
      const last = offs[offs.length - 1];
      for (let pad = 0; pad <= 16 && dataBase < 0; pad++) {
        const end = namesBase - pad;
        // solve base from last blob: base + last + 4 + len(base+last) == end
        for (let b = Math.max(0, end - 64 * 1024 * 1024); b < end; b++) {
          const p = b + last;
          if (p + 4 > N) break;
          if (p + 4 + buf.readUInt32BE(p) !== end) continue;
          if (plausible(b, first) && files.every(e => plausible(b, e)) && chained(b)) { dataBase = b; break; }
        }
      }
      for (let d = 0; d < 32 * 1024 * 1024 && dataBase < 0; d++) {
        for (const b of [namesBase - d, namesBase + d]) {
          if (b < 0 || b >= N) continue;
          if (plausible(b, first) && files.every(e => plausible(b, e)) && chained(b)) { dataBase = b; break; }
        }
      }
    }
    if (t % 8 !== 0 || dataBase === namesBase) {
      console.log(`skip false-positive tree@${t.toString(16)}`);
      break;
    }
    console.log(`tree@${t.toString(16)} names@${namesBase.toString(16)} data@${dataBase.toString(16)} files=${files.length} sample=${files.slice(0,3).map(e=>nameAt(namesBase+e.nameOff)).join(",")} flags=${[...new Set(files.map(e=>e.flags))]}`);
    results.push({ t, esz, entries, ent, namesBase, dataBase });
    break;
  }
}

console.log(`found ${results.length} resource trees`);
let total = 0;
const manifest = [];
for (const r of results) {
  const byIdx = new Map(r.entries.map(e => [e.idx, e]));
  (function walk(i, prefix) {
    const e = byIdx.get(i);
    const name = i === 0 ? '' : nameAt(r.namesBase + e.nameOff);
    const rel = i === 0 ? '' : (prefix ? prefix + '/' + name : name);
    if (e.dir) { for (let k = 0; k < e.count; k++) walk(e.first + k, rel); return; }
    if (r.dataBase < 0) { manifest.push({ path: rel, error: 'no data base' }); return; }
    const p = r.dataBase + e.dataOff;
    const len = buf.readUInt32BE(p);
    let data = buf.subarray(p + 4, p + 4 + len);
    let comp = 'none';
    try {
      if (e.flags & 1) { data = zlib.inflateSync(data.subarray(4)); comp = 'zlib'; }
      else if (e.flags & 4) { data = zlib.zstdDecompressSync(data); comp = 'zstd'; }
    } catch (err) { manifest.push({ path: rel, error: String(err) }); return; }
    const out = path.join(outDir, rel.replace(/[:*?"<>|]/g, '_'));
    fs.mkdirSync(path.dirname(out), { recursive: true });
    fs.writeFileSync(out, data);
    manifest.push({ path: rel, size: data.length, comp });
    total++;
  })(0, '');
}
fs.mkdirSync(outDir, { recursive: true });
fs.writeFileSync(path.join(outDir, '_manifest.json'), JSON.stringify(manifest, null, 1));
console.log(`extracted ${total} files, ${manifest.filter(m => m.error).length} errors`);
