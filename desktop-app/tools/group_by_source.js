// Regroup Ghidra's decompiled functions by the original source file.
// 1. A function that references a build path string (C:\a\xochitl\xochitl\src\foo.cpp,
//    used by qCDebug/assert/__FILE__) is assigned to that file.
// 2. MSVC emits each object file's functions contiguously, so unassigned functions
//    lying between two functions of the same file are assigned to it as well.
// 3. Functions Ghidra put in a C++ namespace/class (RTTI) keep that grouping.
// usage: node group_by_source.js <decompiled dir> <out dir> [metaobjects.json]
'use strict';
const fs = require('fs');
const path = require('path');
const [, , inDir, outDir, moJson] = process.argv;

const files = [];
(function walk(d) {
  for (const e of fs.readdirSync(d, { withFileTypes: true })) {
    const p = path.join(d, e.name);
    if (e.isDirectory()) walk(p); else if (e.name.endsWith('.c')) files.push(p);
  }
})(inDir);

const funcs = [];
const HDR = /^\/\/ ([0-9a-f]{8,16})  (.*)$/;
for (const f of files) {
  const rel = path.relative(inDir, f).replace(/\\/g, '/');
  const ns = rel.startsWith('_global/') ? null : rel.replace(/\.c$/, '');
  const lines = fs.readFileSync(f, 'utf8').split('\n');
  let cur = null;
  for (const line of lines) {
    const m = HDR.exec(line);
    if (m) {
      cur = { addr: parseInt(m[1], 16), name: m[2], ns, body: [line] };
      funcs.push(cur);
    } else if (cur) cur.body.push(line);
  }
}
funcs.sort((a, b) => a.addr - b.addr);

// moc: map qt_static_metacall addresses to class names when available
const metacall = new Map();
if (moJson && fs.existsSync(moJson)) {
  // metaobjects.json doesn't carry addresses; names only used for headers
}

const SRC = /xochitl\\+xochitl\\+((?:src|libs|modules|3rdparty|build)[\\/A-Za-z0-9_.+-]*?\.(?:cpp|h|hpp|cc|c))/g;
for (const fn of funcs) {
  const text = fn.body.join('\n');
  const counts = new Map();
  for (const m of text.matchAll(SRC)) {
    const p = m[1].replace(/\\+/g, '/');
    counts.set(p, (counts.get(p) || 0) + 1);
  }
  if (counts.size) fn.src = [...counts.entries()].sort((a, b) => b[1] - a[1])[0][0];
}
// propagate along address order between neighbours of the same file
let lastIdx = -1;
for (let i = 0; i < funcs.length; i++) {
  if (!funcs[i].src) continue;
  if (lastIdx >= 0 && funcs[lastIdx].src === funcs[i].src) {
    for (let k = lastIdx + 1; k < i; k++) if (!funcs[k].src && !funcs[k].ns) { funcs[k].src = funcs[i].src; funcs[k].inferred = true; }
  }
  lastIdx = i;
}

const groups = new Map();
for (const fn of funcs) {
  let key;
  if (fn.src) key = 'src/' + fn.src.replace(/^src\//, '') + '.decompiled.c';
  else if (fn.ns) key = 'namespaces/' + fn.ns + '.c';
  else key = 'unassigned/' + (fn.addr & ~0xffff).toString(16) + '.c';
  if (!groups.has(key)) groups.set(key, []);
  groups.get(key).push(fn);
}
let nSrc = 0, nInf = 0, nDirect = 0;
for (const [key, fns] of groups) {
  const out = path.join(outDir, key);
  fs.mkdirSync(path.dirname(out), { recursive: true });
  const head = key.startsWith('src/')
    ? `// Functions recovered for original source file: ${key.slice(4).replace(/\.decompiled\.c$/, '')}\n// [direct] = references this file's path string; [inferred] = sits between such functions in the binary.\n`
    : '';
  fs.writeFileSync(out, head + fns.map(f => {
    if (key.startsWith('src/')) { nSrc++; f.inferred ? nInf++ : nDirect++; }
    return (key.startsWith('src/') ? `\n// [${f.inferred ? 'inferred' : 'direct'}]` : '') + f.body.join('\n');
  }).join('\n'));
}
const idx = [...groups.keys()].filter(k => k.startsWith('src/')).sort()
  .map(k => `${String(groups.get(k).length).padStart(5)}  ${k}`).join('\n');
fs.writeFileSync(path.join(outDir, 'INDEX.txt'), `functions: ${funcs.length}\nassigned to source files: ${nSrc} (direct ${nDirect}, inferred ${nInf})\n\n${idx}\n`);
console.log(`functions ${funcs.length}; by source file ${nSrc} (direct ${nDirect}, inferred ${nInf}); files ${[...groups.keys()].filter(k => k.startsWith('src/')).length}`);
