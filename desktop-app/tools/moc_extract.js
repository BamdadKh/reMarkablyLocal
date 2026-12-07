// Recover Qt 6 moc metadata (QMetaObject) from a PE x64 binary and emit
// reconstructed C++ class declarations (Q_OBJECT, Q_PROPERTY, signals, slots,
// Q_INVOKABLE, enums, Q_CLASSINFO / QML_ELEMENT).
// usage: node moc_extract.js <binary.exe> <outdir>
'use strict';
const fs = require('fs');
const path = require('path');

const [, , binPath, outDir] = process.argv;
const buf = fs.readFileSync(binPath);

// ---------- PE parsing ----------
const peOff = buf.readUInt32LE(0x3c);
const nSec = buf.readUInt16LE(peOff + 6);
const optSize = buf.readUInt16LE(peOff + 20);
const opt = peOff + 24;
const imageBase = Number(buf.readBigUInt64LE(opt + 24));
const dataDirs = opt + 112;
const secs = [];
for (let i = 0; i < nSec; i++) {
  const s = opt + optSize + i * 40;
  secs.push({
    name: buf.toString('latin1', s, s + 8).replace(/\0.*$/, ''),
    va: buf.readUInt32LE(s + 12), vsize: buf.readUInt32LE(s + 8),
    raw: buf.readUInt32LE(s + 20), rsize: buf.readUInt32LE(s + 16),
    chars: buf.readUInt32LE(s + 36),
  });
}
const rvaToOff = rva => {
  for (const s of secs) if (rva >= s.va && rva < s.va + Math.max(s.vsize, s.rsize)) {
    const o = rva - s.va; return o < s.rsize ? s.raw + o : -1;
  }
  return -1;
};
const vaToOff = va => (va < imageBase ? -1 : rvaToOff(va - imageBase));
const secOfVa = va => { const r = va - imageBase; return secs.find(s => r >= s.va && r < s.va + s.vsize); };
const isExec = va => { const s = secOfVa(va); return !!s && (s.chars & 0x20000000) !== 0; };
const isData = va => { const s = secOfVa(va); return !!s && (s.chars & 0x20000000) === 0; };

// imports: IAT rva -> "dll!name"
const imports = new Map();
{
  const impRva = buf.readUInt32LE(dataDirs + 8);
  let d = rvaToOff(impRva);
  while (d > 0 && buf.readUInt32LE(d + 12)) {
    const dll = buf.toString('latin1', rvaToOff(buf.readUInt32LE(d + 12))).replace(/\0.*$/s, '');
    let ilt = buf.readUInt32LE(d) || buf.readUInt32LE(d + 16);
    let iat = buf.readUInt32LE(d + 16);
    for (let i = 0; ; i++) {
      const o = rvaToOff(ilt + i * 8);
      const v = buf.readBigUInt64LE(o);
      if (!v) break;
      let name;
      if (v & 0x8000000000000000n) name = '#' + Number(v & 0xffffn);
      else { const no = rvaToOff(Number(v)); name = buf.toString('latin1', no + 2, no + 2 + 512).replace(/\0.*$/s, ''); }
      imports.set(iat + i * 8, dll + '!' + name);
    }
    d += 20;
  }
}

// ---------- Qt metatype ids (Qt 6) ----------
const BUILTIN = {
  0: 'void?', 1: 'bool', 2: 'int', 3: 'uint', 4: 'qlonglong', 5: 'qulonglong', 6: 'double', 7: 'QChar',
  8: 'QVariantMap', 9: 'QVariantList', 10: 'QString', 11: 'QStringList', 12: 'QByteArray', 13: 'QBitArray',
  14: 'QDate', 15: 'QTime', 16: 'QDateTime', 17: 'QUrl', 18: 'QLocale', 19: 'QRect', 20: 'QRectF',
  21: 'QSize', 22: 'QSizeF', 23: 'QLine', 24: 'QLineF', 25: 'QPoint', 26: 'QPointF', 28: 'QVariantHash',
  27: 'QRegularExpression', 29: 'QEasingCurve', 30: 'QUuid', 31: 'void*', 32: 'long', 33: 'short', 34: 'char',
  35: 'ulong', 36: 'ushort', 37: 'uchar', 38: 'float', 39: 'QObject*', 40: 'signed char', 41: 'QVariant',
  42: 'QModelIndex', 43: 'void', 44: 'QPersistentModelIndex', 45: 'QJsonValue', 46: 'QJsonObject',
  47: 'QJsonArray', 48: 'QJsonDocument', 49: 'QCborValue', 50: 'QCborArray', 51: 'QCborMap',
  52: 'QCborSimpleType', 53: 'QVariantPair', 54: 'std::nullptr_t', 55: 'char16_t', 56: 'char32_t', 57: 'QByteArrayList',
  58: 'qfloat16', 0x1000: 'QFont', 0x1001: 'QPixmap', 0x1002: 'QBrush', 0x1003: 'QColor', 0x1004: 'QPalette',
  0x1005: 'QIcon', 0x1006: 'QImage', 0x1007: 'QPolygon', 0x1008: 'QRegion', 0x1009: 'QBitmap', 0x100a: 'QCursor',
  0x100b: 'QKeySequence', 0x100c: 'QPen', 0x100d: 'QTextLength', 0x100e: 'QTextFormat', 0x100f: 'QTransform',
  0x1010: 'QMatrix4x4', 0x1011: 'QVector2D', 0x1012: 'QVector3D', 0x1013: 'QVector4D', 0x1014: 'QQuaternion',
  0x1015: 'QPolygonF', 0x1016: 'QColorSpace', 0x2000: 'QSizePolicy',
};

// ---------- find QMetaObjects ----------
// struct QMetaObject::Data { SuperData superdata; const uint *stringdata; const uint *data;
//   StaticMetacallFunction static_metacall; const SuperData *relatedMetaObjects;
//   const QtPrivate::QMetaTypeInterface *const *metaTypes; void *extradata; }
const metaObjects = [];
const readPtr = o => Number(buf.readBigUInt64LE(o));
for (const s of secs) {
  if (s.chars & 0x20000000) continue; // skip code
  for (let o = s.raw; o + 56 <= s.raw + s.rsize; o += 8) {
    const sd = readPtr(o + 8), dt = readPtr(o + 16), smc = readPtr(o + 24);
    if (!isData(sd) || !isData(dt)) continue;
    if (smc && !isExec(smc)) continue;
    const dOff = vaToOff(dt), sOff = vaToOff(sd);
    if (dOff < 0 || sOff < 0) continue;
    const rev = buf.readUInt32LE(dOff);
    if (rev < 9 || rev > 14) continue;
    // header sanity
    const h = i => buf.readUInt32LE(dOff + i * 4);
    if (h(1) !== 0) continue; // className index is always 0
    if (h(4) > 2000 || h(6) > 2000 || h(8) > 500 || h(2) > 100) continue;
    // string 0 offset/size must give a plausible identifier
    const off0 = buf.readUInt32LE(sOff), len0 = buf.readUInt32LE(sOff + 4);
    if (len0 < 1 || len0 > 300 || off0 > 1e6) continue;
    const nm = buf.toString('latin1', sOff + off0, sOff + off0 + len0);
    if (!/^[A-Za-z_][A-Za-z0-9_:]*$/.test(nm)) continue;
    if (buf[sOff + off0 + len0] !== 0) continue;
    metaObjects.push({ va: imageBase + s.va + (o - s.raw), off: o, sd: sOff, dt: dOff, superdata: readPtr(o), className: nm });
  }
}

// resolve superdata: in Qt6 Windows/DLL builds it is a getter fn ptr,
// either `lea rax,[rip+X]; ret` (local) or a thunk into the IAT (imported).
const moByVa = new Map(metaObjects.map(m => [m.va, m]));
function demangleStaticMO(sym) {
  // ?staticMetaObject@QObject@@2UQMetaObject@@B -> QObject
  const m = /\?staticMetaObject@([^@]+(?:@[^@]+)*)@@2U/.exec(sym);
  if (!m) return null;
  return m[1].split('@').reverse().join('::');
}
function resolveSuper(ptr) {
  if (!ptr) return null;
  if (moByVa.has(ptr)) return moByVa.get(ptr).className;
  if (!isExec(ptr)) {
    // could be a direct IAT slot pointer
    const imp = imports.get(ptr - imageBase);
    if (imp) return demangleStaticMO(imp) || imp;
    return null;
  }
  let o = vaToOff(ptr);
  for (let hop = 0; hop < 3 && o > 0; hop++) {
    // lea rax,[rip+disp32]; ret
    if (buf[o] === 0x48 && buf[o + 1] === 0x8d && buf[o + 2] === 0x05) {
      const tgt = ptr + 7 + buf.readInt32LE(o + 3);
      if (moByVa.has(tgt)) return moByVa.get(tgt).className;
      if (moByVa.has(tgt + 8)) return moByVa.get(tgt + 8).className; // Qt6 Windows SuperData = {direct, indirect}
      return null;
    }
    // mov rax,[rip+disp32] (IAT); ret
    if (buf[o] === 0x48 && buf[o + 1] === 0x8b && buf[o + 2] === 0x05) {
      const slot = ptr + 7 + buf.readInt32LE(o + 3);
      const imp = imports.get(slot - imageBase);
      if (imp) return demangleStaticMO(imp) || imp;
      return null;
    }
    // jmp rel32
    if (buf[o] === 0xe9) { ptr = ptr + 5 + buf.readInt32LE(o + 1); o = vaToOff(ptr); continue; }
    // jmp [rip+disp32] -> import
    if (buf[o] === 0xff && buf[o + 1] === 0x25) {
      const slot = ptr + 6 + buf.readInt32LE(o + 2);
      const imp = imports.get(slot - imageBase);
      if (imp) {
        // getter imported from Qt: ?staticMetaObject... or a qt_static getter function
        return demangleStaticMO(imp) || imp.replace(/^.*!/, '');
      }
      return null;
    }
    break;
  }
  return null;
}

// ---------- decode ----------
const MethodFlags = { Private: 0, Protected: 1, Public: 2 };
function decode(mo) {
  const u = i => buf.readUInt32LE(mo.dt + i * 4);
  const str = i => {
    const off = buf.readUInt32LE(mo.sd + i * 8), len = buf.readUInt32LE(mo.sd + i * 8 + 4);
    return buf.toString('utf8', mo.sd + off, mo.sd + off + len);
  };
  const typeName = t => (t & 0x80000000) ? str(t & 0x7fffffff) : (BUILTIN[t] ?? `/*metatype ${t}*/QVariant`);
  const rev = u(0);
  const cls = {
    revision: rev, name: str(u(1)), super: resolveSuper(mo.superdata),
    classInfo: [], methods: [], properties: [], enums: [], constructors: [],
    flags: u(12), signalCount: u(13),
  };
  for (let i = 0; i < u(2); i++) { const b = u(3) + i * 2; cls.classInfo.push([str(u(b)), str(u(b + 1))]); }
  const readMethods = (count, idx, isCtor) => {
    const res = [];
    for (let i = 0; i < count; i++) {
      const b = idx + i * 6;
      const name = str(u(b)), argc = u(b + 1), params = u(b + 2), tag = u(b + 3), flags = u(b + 4);
      const ret = isCtor ? '' : typeName(u(params));
      const p0 = isCtor ? params : params + 1;
      const args = [];
      for (let a = 0; a < argc; a++) args.push({ type: typeName(u(p0 + a)), name: str(u(p0 + argc + a)) });
      const access = ['private', 'protected', 'public'][flags & 3];
      const kind = ['method', 'signal', 'slot', 'constructor'][(flags >> 2) & 3];
      res.push({ name, ret, args, access, kind, compat: !!(flags & 0x10), cloned: !!(flags & 0x20),
        scriptable: !!(flags & 0x40), revisioned: !!(flags & 0x80), isConst: !!(flags & 0x100), tag: tag ? str(tag) : '' });
    }
    return res;
  };
  cls.methods = readMethods(u(4), u(5), false);
  for (let i = 0; i < u(6); i++) {
    const b = u(7) + i * 5;
    const f = u(b + 2);
    cls.properties.push({ name: str(u(b)), type: typeName(u(b + 1)), flags: f, notify: u(b + 3), revision: u(b + 4) });
  }
  for (let i = 0; i < u(8); i++) {
    const b = u(9) + i * 5;
    const name = str(u(b)), alias = str(u(b + 1)), flags = u(b + 2), cnt = u(b + 3), data = u(b + 4);
    const keys = [];
    for (let k = 0; k < cnt; k++) keys.push([str(u(data + k * 2)), u(data + k * 2 + 1) | 0]);
    cls.enums.push({ name, alias, isFlag: !!(flags & 1), scoped: !!(flags & 2), keys });
  }
  cls.constructors = readMethods(u(10), u(11), true);
  return cls;
}

// property flags (Qt 6)
const PF = { Readable: 1, Writable: 2, Resettable: 4, EnumOrFlag: 8, Alias: 0x10, StdCppSet: 0x100,
  Constant: 0x400, Final: 0x800, Designable: 0x1000, Scriptable: 0x4000, Stored: 0x10000, User: 0x100000,
  Required: 0x1000000, Bindable: 0x2000000 };

function ucfirst(s) { return s.charAt(0).toUpperCase() + s.slice(1); }
function argList(m) { return m.args.map(a => `${constRef(a.type)}${a.name ? ' ' + a.name : ''}`).join(', '); }
function constRef(t) {
  if (/\*$/.test(t) || /^(bool|int|uint|double|float|qreal|qint\d+|quint\d+|qlonglong|qulonglong|long|short|char|uchar|ushort|ulong)$/.test(t)) return t;
  if (/^[A-Z][A-Za-z0-9_:]*$/.test(t) && !/^(Q[A-Z])/.test(t) && !t.includes('::')) return t; // probably an enum
  return `const ${t} &`;
}

function emitHeader(c) {
  const L = [];
  const guard = c.name.replace(/::/g, '_').toUpperCase() + '_H';
  L.push(`// Reconstructed from moc metadata in reMarkable.exe (revision ${c.revision}).`);
  L.push('// Signatures are exact; member variables and implementation are not recoverable from metadata.');
  L.push(`#pragma once`, '', '#include <QObject>', '#include <QtQml/qqmlregistration.h>', '#include <QtCore>', '');
  const parts = c.name.split('::');
  const short = parts.pop();
  const kind = c.kind; // 'object' | 'gadget' | 'namespace'
  if (parts.length) L.push(`namespace ${parts.join('::')} {`, '');
  if (kind === 'namespace') {
    // the metaobject belongs to a namespace itself: emit Q_NAMESPACE + enums
    L.push(`namespace ${short} {`, 'Q_NAMESPACE');
    for (const [k, v] of c.classInfo) L.push(`Q_CLASSINFO(${JSON.stringify(k)}, ${JSON.stringify(v)})`);
    for (const e of c.enums) {
      L.push(`enum ${e.scoped ? 'class ' : ''}${e.name} {`);
      for (const [k, v] of e.keys) L.push(`    ${k} = ${v},`);
      L.push('};', `Q_ENUM_NS(${e.name})`);
    }
    L.push(`} // namespace ${short}`, '');
    if (parts.length) L.push(`} // namespace ${parts.join('::')}`, '');
    return L.join('\n');
  }
  const sup = kind === 'gadget' ? null : (c.super ? c.super.replace(/^.*!/, '') : 'QObject');
  L.push(sup ? `class ${short} : public ${sup}` : `class ${short}`, '{');
  L.push(kind === 'gadget' ? '    Q_GADGET' : '    Q_OBJECT');
  c.short = short; c.nsParts = parts;
  for (const [k, v] of c.classInfo) {
    if (k === 'QML.Element') L.push(v === 'auto' ? '    QML_ELEMENT' : `    QML_NAMED_ELEMENT(${v})`);
    else if (k === 'QML.Singleton' && v === 'true') L.push('    QML_SINGLETON');
    else if (k === 'QML.Creatable' && v === 'false') L.push('    QML_UNCREATABLE("")');
    else if (k === 'QML.UncreatableReason') L.push(`    // QML.UncreatableReason: ${JSON.stringify(v)}`);
    else if (k === 'QML.Attached') L.push(`    QML_ATTACHED(${v})`);
    else if (k === 'QML.Foreign') L.push(`    QML_FOREIGN(${v})`);
    else L.push(`    Q_CLASSINFO(${JSON.stringify(k)}, ${JSON.stringify(v)})`);
  }
  for (const p of c.properties) {
    const parts = [`${p.type} ${p.name}`];
    if (p.flags & PF.Readable) parts.push(`READ ${p.name}`);
    if (p.flags & PF.Writable) parts.push(`WRITE set${ucfirst(p.name)}`);
    if (p.flags & PF.Resettable) parts.push(`RESET reset${ucfirst(p.name)}`);
    if (p.notify !== 0xffffffff && p.notify < c.methods.length && !(p.flags & PF.Constant)) {
      const sig = c.methods[p.notify]; if (sig) parts.push(`NOTIFY ${sig.name}`);
    }
    if (p.revision) parts.push(`REVISION(${p.revision >> 8}, ${p.revision & 0xff})`);
    if (p.flags & PF.Constant) parts.push('CONSTANT');
    if (p.flags & PF.Final) parts.push('FINAL');
    if (p.flags & PF.Required) parts.push('REQUIRED');
    L.push(`    Q_PROPERTY(${parts.join(' ')})`);
  }
  L.push('');
  if (c.enums.length) {
    L.push('public:');
    for (const e of c.enums) {
      L.push(`    enum ${e.scoped ? 'class ' : ''}${e.alias && e.alias !== e.name ? e.alias : e.name} {`);
      for (const [k, v] of e.keys) L.push(`        ${k} = ${v},`);
      L.push('    };');
      if (e.isFlag) L.push(`    Q_DECLARE_FLAGS(${e.name}, ${e.alias || e.name})`, `    Q_FLAG(${e.name})`);
      else L.push(`    Q_ENUM(${e.name})`);
    }
    L.push('');
  }
  L.push('public:');
  for (const k of c.constructors) L.push(`    Q_INVOKABLE explicit ${short}(${argList(k)});`);
  if (!c.constructors.length) L.push(kind === 'gadget' ? `    ${short}();` : `    explicit ${short}(QObject *parent = nullptr);`);
  L.push(kind === 'gadget' ? `    ~${short}();` : `    ~${short}() override;`, '');
  // property accessors
  for (const p of c.properties) {
    if (p.flags & PF.Readable) L.push(`    ${p.type} ${p.name}() const;`);
    if (p.flags & PF.Writable) L.push(`    void set${ucfirst(p.name)}(${constRef(p.type)} value);`);
  }
  const seen = new Set();
  const group = (kind, access) => c.methods.filter(m => m.kind === kind && m.access === access && !m.cloned);
  const emitM = (ms, prefix) => {
    for (const m of ms) {
      const sig = `${m.name}(${argList(m)})`;
      if (seen.has(sig)) continue; seen.add(sig);
      L.push(`    ${prefix}${m.ret === 'void?' ? 'void' : m.ret} ${sig}${m.isConst ? ' const' : ''};`);
    }
  };
  for (const acc of ['public', 'protected', 'private']) {
    const inv = group('method', acc);
    if (inv.length) { L.push('', `${acc}:`); emitM(inv, 'Q_INVOKABLE '); }
  }
  const sigs = c.methods.filter(m => m.kind === 'signal' && !m.cloned);
  if (sigs.length) { L.push('', 'Q_SIGNALS:'); emitM(sigs, ''); }
  for (const acc of ['public', 'protected', 'private']) {
    const sl = group('slot', acc);
    if (sl.length) { L.push('', `${acc} Q_SLOTS:`); emitM(sl, ''); }
  }
  L.push('};', '');
  if (parts.length) L.push(`} // namespace ${parts.join('::')}`, '');
  return L.join('\n');
}

// ---------- run ----------
if (process.env.DUMP_SUPER) { for (const mo of metaObjects) { const c = resolveSuper(mo.superdata); if (!c) { const o = isExec(mo.superdata) ? vaToOff(mo.superdata) : -1; console.log(mo.className.padEnd(40), mo.superdata.toString(16), isExec(mo.superdata) ? "X" : (mo.superdata ? "D" : "0"), o > 0 ? buf.subarray(o, o + 16).toString("hex") : ""); } } }
const classes = [];
const byName = new Map();
for (const mo of metaObjects) {
  try {
    const c = decode(mo);
    if (byName.has(c.name)) continue;
    byName.set(c.name, c); classes.push(c);
  } catch (e) { /* not a real metaobject */ }
}
// classify: a metaobject without a superclass is a Q_GADGET, or a Q_NAMESPACE when
// other classes live inside its name and it has no methods/properties
for (const c of classes) {
  if (c.super) c.kind = 'object';
  else if (!c.methods.length && !c.properties.length && classes.some(o => o.name.startsWith(c.name + '::'))) c.kind = 'namespace';
  else c.kind = 'gadget';
}
fs.mkdirSync(outDir, { recursive: true });
fs.writeFileSync(path.join(outDir, 'metaobjects.json'), JSON.stringify(classes, null, 1));
const hdrDir = path.join(outDir, 'headers');
fs.mkdirSync(hdrDir, { recursive: true });
for (const c of classes) fs.writeFileSync(path.join(hdrDir, c.name.replace(/::/g, '_') + '.h'), emitHeader(c));
// QML registration summary
const qml = classes.filter(c => c.classInfo.some(([k]) => k.startsWith('QML.')))
  .map(c => ({ cls: c.name, info: Object.fromEntries(c.classInfo) }));
fs.writeFileSync(path.join(outDir, 'qml_types.json'), JSON.stringify(qml, null, 1));
console.log(`metaobjects found: ${metaObjects.length}, unique classes: ${classes.length}, QML-registered: ${qml.length}`);
