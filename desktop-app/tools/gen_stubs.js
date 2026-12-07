// Generate a compilable, QML-compatible stub backend from recovered moc metadata.
// Every QObject class keeps its exact name, namespace, properties, enums, signals,
// slots and Q_INVOKABLEs; custom C++ types are erased to QVariant / QObject* so the
// whole interface compiles without the (unrecoverable) internal types.
// usage: node gen_stubs.js <metaobjects.json> <out dir>
'use strict';
const fs = require('fs');
const path = require('path');
const [, , jsonPath, outDir] = process.argv;
const classes = require(path.resolve(jsonPath));

const objects = classes.filter(c => c.kind === 'object');
const byName = new Map(classes.map(c => [c.name, c]));
const shortOf = n => n.split('::').pop();

// --- type erasure -----------------------------------------------------------
const KEEP = new Set(['void', 'bool', 'int', 'uint', 'double', 'float', 'qreal', 'qlonglong', 'qulonglong',
  'QString', 'QStringList', 'QByteArray', 'QUrl', 'QColor', 'QPointF', 'QPoint', 'QRectF', 'QRect', 'QSizeF',
  'QSize', 'QVariant', 'QVariantMap', 'QVariantList', 'QJSValue', 'QJsonObject', 'QJsonArray', 'QDateTime',
  'QTransform', 'QFont', 'QImage', 'QUuid', 'QList<int>', 'QList<qreal>', 'QList<QUrl>', 'QList<QRectF>',
  'QList<QRect>', 'QObject*', 'QQuickItem*', 'QRegion', 'uchar', 'qsizetype']);
const ALIAS = { 'qreal': 'double', 'uint32_t': 'uint', 'int64_t': 'qlonglong', 'size_t': 'qulonglong',
  'const QObject*': 'QObject*' };
// every enum name known (qualified + short) -> treated as int
const enumNames = new Set();
for (const c of classes) for (const e of c.enums) {
  for (const n of [e.name, e.alias]) if (n) {
    enumNames.add(n); enumNames.add(`${c.name}::${n}`); enumNames.add(`${shortOf(c.name)}::${n}`);
  }
}
['Qt::Orientation', 'Qt::Alignment', 'Qt::Key', 'Qt::KeyboardModifiers', 'Qt::Edge', 'Qt::Edges',
  'Qt::LayoutDirection', 'Qt::InputMethodHints', 'Qt::InputMethodQuery', 'Qt::InputMethodQueries',
  'QImage::Format', 'QKeySequence::StandardKey'].forEach(e => enumNames.add(e));
const objectShort = new Set(objects.map(c => shortOf(c.name)));
const objectFull = new Set(objects.map(c => c.name));

const gadgetFull = new Map();
for (const c of classes) if (c.kind === 'gadget' && c.properties.length) { gadgetFull.set(c.name, c.name); if (!gadgetFull.has(shortOf(c.name))) gadgetFull.set(shortOf(c.name), c.name); }
// resolve a (possibly partially qualified) class name to a unique stubbed QObject class
const shortCount = new Map();
for (const c of objects) shortCount.set(shortOf(c.name), (shortCount.get(shortOf(c.name)) || 0) + 1);
function resolveObject(n) {
  if (objectFull.has(n)) return n;
  const hits = objects.filter(c => c.name.endsWith('::' + n));
  if (hits.length === 1) return hits[0].name;
  if (!n.includes('::') && shortCount.get(n) === 1) return objects.find(c => shortOf(c.name) === n).name;
  return null;
}
function erase(t, allowGadget = true) {
  t = ALIAS[t] || t;
  if (KEEP.has(t)) return t;
  if (allowGadget && gadgetFull.has(t) && !process.env.RM_STUB_EXCLUDE?.includes(gadgetFull.get(t))) return '::' + gadgetFull.get(t);
  if (enumNames.has(t) && !objectShort.has(t)) return 'int';
  if (/\*$/.test(t)) {
    const base = t.replace(/^const\s+/, '').replace(/\*$/, '').trim();
    const full = resolveObject(base);
    if (full && !(process.env.RM_STUB_EXCLUDE || '').split(/[;,]/).includes(full)) return `::${full}*`;
    if (full || /^Q[A-Z]/.test(base)) return 'QObject*';
    return 'QVariant';
  }
  return 'QVariant';
}
const isRefType = t => !/^(void|bool|int|uint|double|float|qlonglong|qulonglong|uchar|qsizetype)$/.test(t) && !/\*$/.test(t);
const defval = t => (t.endsWith('*') ? 'nullptr' : `${t}{}`);
const param = (t, n) => `${isRefType(t) ? `const ${t} &` : t + ' '}${n}`;

// a stub must not derive from a class replaced by a real implementation (it would derive from
// the real class instead); such stubs fall back to QObject
const EXCLUDED_BASES = new Set((process.env.RM_STUB_EXCLUDE || "").split(/[;,]/).filter(Boolean));
// --- base classes -----------------------------------------------------------
function baseOf(c) {
  const s = c.super;
  if (!s) return 'QObject';
  if (byName.has(s) && byName.get(s).kind === 'object' && !EXCLUDED_BASES.has(s)) return s;
  if (['QObject', 'QQuickItem', 'QQuickPaintedItem', 'QAbstractListModel', 'QThread', 'QTextDocument'].includes(s)) return s;
  return 'QObject';
}

// topological order so bases are declared first
const ordered = [];
const done = new Set();
function visit(c) {
  if (done.has(c.name)) return;
  done.add(c.name);
  const b = baseOf(c);
  if (byName.has(b)) visit(byName.get(b));
  ordered.push(c);
}
objects.forEach(visit);

// --- emit ------------------------------------------------------------------
const ucfirst = s => s.charAt(0).toUpperCase() + s.slice(1);
const CPP_KEYWORDS = new Set(['delete', 'new', 'default', 'register', 'export', 'union', 'class', 'template',
  'operator', 'auto', 'signals', 'slots', 'emit', 'explicit', 'friend', 'inline', 'mutable', 'namespace',
  'private', 'protected', 'public', 'this', 'throw', 'typename', 'using', 'virtual', 'volatile', 'asm']);
const safeArg = (n, i) => (!n || CPP_KEYWORDS.has(n) ? `a${i}` : n);

const lateDefs = [];
function emitClass(c) {
  const L = [];
  const short = shortOf(c.name);
  const base = baseOf(c);
  const usedNames = new Set([short]);
  L.push(`class ${short} : public ${base}`, '{', '    Q_OBJECT');
  // properties
  const propDecl = [], accessors = [];
  const signalsOut = [];
  const sigSeen = new Set();
  const signals = c.methods.filter(m => m.kind === 'signal' && !m.cloned);
  const sigSig = m => `${m.name}(${m.args.map(a => erase(a.type)).join(',')})`;
  for (const m of signals) {
    const k = sigSig(m);
    if (sigSeen.has(k)) continue;
    sigSeen.add(k);
    usedNames.add(m.name);
    signalsOut.push(`    void ${m.name}(${m.args.map((a, i) => param(erase(a.type), safeArg(a.name, i))).join(', ')});`);
  }
  for (const p of c.properties) {
    const t = erase(p.type);
    const readable = p.flags & 1, writable = p.flags & 2, constant = p.flags & 0x400;
    let notify = null;
    if (p.notify !== 0xffffffff && c.methods[p.notify] && c.methods[p.notify].kind === 'signal') notify = c.methods[p.notify];
    const parts = [`${t} ${p.name} READ ${p.name}`];
    const setter = `set${ucfirst(p.name)}`;
    if (writable) parts.push(`WRITE ${setter}`);
    if (notify) parts.push(`NOTIFY ${notify.name}`);
    else if (constant || !writable) parts.push('CONSTANT');
    else {
      const gen = `${p.name}Changed`;
      if (!usedNames.has(gen)) { signalsOut.push(`    void ${gen}();`); usedNames.add(gen); }
      parts.push(`NOTIFY ${gen}`);
      notify = { name: gen, args: [] };
    }
    propDecl.push(`    Q_PROPERTY(${parts.join(' ')})`);
    usedNames.add(p.name);
    if (t.startsWith('::') && t.endsWith('*')) {
      // pointer to another stubbed QObject: create a stub instance on first access so
      // QML grouped properties (e.g. keyHandler.flavor: ...) have an object to bind to
      const cls = t.slice(0, -1);
      accessors.push(`    ${t} ${p.name}() const;`);
      lateDefs.push(`inline ${t} ::${c.name}::${p.name}() const\n{\n    auto *o = rmstub::get<${t}>(m_props, "${p.name}");\n` +
        `    if (!o) {\n        o = new ${cls}(const_cast<::${c.name} *>(this));\n` +
        `        const_cast<QVariantMap &>(m_props).insert(QStringLiteral("${p.name}"), QVariant::fromValue(o));\n    }\n    return o;\n}\n`);
    } else {
      accessors.push(`    ${t} ${p.name}() const { return rmstub::get<${t}>(m_props, "${p.name}"); }`);
    }
    if (writable) {
      usedNames.add(setter);
      const emitArgs = notify ? notify.args.map(a => (erase(a.type) === t ? 'v' : defval(erase(a.type)))).join(', ') : '';
      accessors.push(`    void ${setter}(${param(t, 'v')}) { m_props.insert(QStringLiteral("${p.name}"), QVariant::fromValue(v));${notify ? ` Q_EMIT ${notify.name}(${emitArgs});` : ''} }`);
    }
  }
  L.push(...propDecl, '');
  // enums
  if (c.enums.length) {
    L.push('public:');
    const enumSeen = new Set();
    for (const e of c.enums) {
      const n = e.alias && e.alias !== e.name ? e.alias : e.name;
      if (enumSeen.has(n)) continue;
      enumSeen.add(n);
      L.push(`    enum ${e.scoped ? 'class ' : ''}${n} {`);
      for (const [k, v] of e.keys) L.push(`        ${k} = ${v},`);
      L.push('    };', `    Q_ENUM(${n})`);
      usedNames.add(n);
    }
    L.push('');
  }
  L.push('public:');
  L.push(`    Q_INVOKABLE explicit ${short}(QObject *parent = nullptr) : ${base}(${base === 'QObject' || byName.has(base) ? 'parent' : 'qobject_cast<QQuickItem*>(parent)'}) { rmstub::applyOverrides("${c.name}", m_props); }`);
  if (base === 'QQuickPaintedItem') L.push('    void paint(QPainter *) override {}');
  if (base === 'QAbstractListModel') {
    L.push('    int rowCount(const QModelIndex &) const override { return 0; }');
    L.push('    QVariant data(const QModelIndex &, int) const override { return {}; }');
  }
  L.push(...accessors);
  // invokables & slots
  const seen = new Set();
  for (const m of c.methods.filter(m => m.kind !== 'signal' && !m.cloned)) {
    const ret = m.ret === 'void?' ? 'void' : erase(m.ret);
    const k = `${m.name}(${m.args.map(a => erase(a.type)).join(',')})`;
    if (seen.has(k) || sigSeen.has(k) || (usedNames.has(m.name) && !seen.has(m.name + '#'))) {
      if (seen.has(k) || sigSeen.has(k) || c.properties.some(p => p.name === m.name || `set${ucfirst(p.name)}` === m.name)) continue;
    }
    seen.add(k); seen.add(m.name + '#');
    const args = m.args.map((a, i) => param(erase(a.type), safeArg(a.name, i))).join(', ');
    // a getter with a "defaultValue"-style argument returns that default rather than an empty value
    const defIdx = m.args.findIndex(a => /^default/i.test(a.name || '') && erase(a.type) === ret);
    const retExpr = defIdx >= 0 ? safeArg(m.args[defIdx].name, defIdx) : defval(ret);
    const body = ret === 'void' ? `rmstub::trace("${c.name}::${m.name}");` : `rmstub::trace("${c.name}::${m.name}"); return ${retExpr};`;
    const prefix = m.kind === 'slot' ? '' : 'Q_INVOKABLE ';
    const section = m.kind === 'slot' ? 'public Q_SLOTS:' : 'public:';
    L.push(section, `    ${prefix}${ret} ${m.name}(${args}) { ${body} }`);
  }
  if (signalsOut.length) L.push('', 'Q_SIGNALS:', ...signalsOut);
  L.push('', 'protected:', '    QVariantMap m_props;', '};', '');
  return L.join('\n');
}

const H = [];
H.push('// GENERATED by tools/gen_stubs.js from moc metadata recovered from reMarkable.exe.',
  '// Do not edit: copy a class into src/backend/ and implement it there instead,',
  '// then add its name to RM_STUB_EXCLUDE in CMakeLists.txt.',
  '#pragma once', '#include <QObject>', '#include <QQuickItem>', '#include <QQuickPaintedItem>', '#include <QAbstractListModel>',
  '#include <QThread>', '#include <QTextDocument>', '#include <QJSValue>', '#include <QJsonObject>', '#include <QJsonArray>',
  '#include <QColor>', '#include <QFont>', '#include <QImage>', '#include <QTransform>', '#include <QRegion>', '#include <QUrl>',
  '#include <QUuid>', '#include <QDateTime>', '#include <QVariant>', '#include <QtQml/qqmlregistration.h>', '#include "rmstub.h"', '');
const excluded = new Set((process.env.RM_STUB_EXCLUDE || '').split(/[;,]/).filter(Boolean));
let curNs = null;
const nsOpen = ns => {
  if (ns === curNs) return;
  if (curNs) H.push(`} // namespace ${curNs}`, '');
  if (ns) H.push(`namespace ${ns} {`, '');
  curNs = ns;
};
// forward declarations so pointer types can stay precise
for (const c of objects) {
  if (excluded.has(c.name)) continue;
  const parts = c.name.split('::');
  const leaf = parts.pop();
  nsOpen(parts.join('::') || null);
  H.push(`class ${leaf};`);
}
H.push('');
// Q_NAMESPACE enums
for (const c of classes.filter(c => c.kind === 'namespace')) {
  const parts = c.name.split('::');
  const leaf = parts.pop();
  nsOpen(parts.join('::') || null);
  H.push(`namespace ${leaf} {`, 'Q_NAMESPACE');
  for (const e of c.enums) {
    H.push(`enum ${e.scoped ? 'class ' : ''}${e.name} {`, ...e.keys.map(([k, v]) => `    ${k} = ${v},`), '};', `Q_ENUM_NS(${e.name})`);
  }
  H.push(`} // namespace ${leaf}`, '');
}
// Hand-written members of value types the QML calls methods on (the metadata gives no bodies).
const GADGET_EXTRA = {
  'scene::ParagraphStyle': [
    '    Type m_type = Type::Paragraph;',
    '    ParagraphStyle() = default;',
    '    ParagraphStyle(Type t) : m_type(t) {}',
    '    // .rm paragraph codes: 0 basic, 1 plain, 2 heading, 3 bold, 4 bullet, 5 bullet2, 6/7 checkbox, 10 numbered',
    '    static Type fromFileCode(int c) { switch (c) { case 2: return Type::Title; case 3: return Type::Subheading; case 4: return Type::Bulletpoint; case 5: return Type::BulletpointIndented; case 6: return Type::CheckboxUnchecked; case 7: return Type::CheckboxChecked; case 10: return Type::NumberedList; default: return Type::Paragraph; } }',
    '    int fileCode() const { switch (m_type) { case Type::Title: return 2; case Type::Subheading: case Type::Subheading2: return 3; case Type::Bulletpoint: return 4; case Type::BulletpointIndented: return 5; case Type::CheckboxUnchecked: case Type::CheckboxUncheckedIndented: return 6; case Type::CheckboxChecked: case Type::CheckboxCheckedIndented: return 7; case Type::NumberedList: case Type::NumberedListIndented: return 10; default: return 1; } }',
    '    Q_INVOKABLE bool isNone() const { return false; }',
    '    Q_INVOKABLE bool isText() const { return m_type != Type::ImageBlock; }',
    '    Q_INVOKABLE bool isImageBlock() const { return m_type == Type::ImageBlock; }',
    '    Q_INVOKABLE bool isCheckbox() const { return m_type >= Type::CheckboxUnchecked && m_type <= Type::CheckboxCheckedIndented; }',
    '    Q_INVOKABLE bool isBulletpoint() const { return m_type == Type::Bulletpoint || m_type == Type::BulletpointIndented; }',
    '    Q_INVOKABLE bool isNumberedList() const { return m_type == Type::NumberedList || m_type == Type::NumberedListIndented; }',
    '    Q_INVOKABLE bool isListItem() const { return isCheckbox() || isBulletpoint() || isNumberedList(); }',
    '    Q_INVOKABLE bool isIndentable() const { return isListItem(); }',
    '    Q_INVOKABLE bool isVisuallyIndented() const { return m_type == Type::BulletpointIndented || m_type == Type::CheckboxUncheckedIndented || m_type == Type::CheckboxCheckedIndented || m_type == Type::NumberedListIndented; }',
    '    Q_INVOKABLE bool matchesButtonStyle(Type b) const { if (b == m_type) return true; if (b == Type::Bulletpoint) return isBulletpoint(); if (b == Type::CheckboxUnchecked) return isCheckbox(); if (b == Type::NumberedList) return isNumberedList(); if (b == Type::Subheading) return m_type == Type::Subheading2; return false; }',
    '    Q_INVOKABLE uchar indentLevel() const { return isVisuallyIndented() ? 1 : 0; }',
    '    Q_INVOKABLE uchar visualIndentLevel() const { return indentLevel(); }',
    '    Q_INVOKABLE uchar maxIndentLevel() const { return 1; }',
    '    Q_INVOKABLE bool isChecked() const { return m_type == Type::CheckboxChecked || m_type == Type::CheckboxCheckedIndented; }',
    '    Q_INVOKABLE bool isCheckboxChecked() const { return isChecked(); }',
    '    Q_INVOKABLE bool isPartiallyChecked() const { return false; }',
    '    Q_INVOKABLE bool isImplicitlyChecked() const { return false; }',
    '    Q_INVOKABLE bool isUnchecked() const { return m_type == Type::CheckboxUnchecked || m_type == Type::CheckboxUncheckedIndented; }',
    '    Q_INVOKABLE int fontSize() const { return m_type == Type::Title ? 2 : 0; }',
  ],
};
// Q_GADGET value types (only those with properties are useful to QML)
const gadgets = classes.filter(c => c.kind === 'gadget' && (c.properties.length || c.enums.length) && !excluded.has(c.name));
for (const c of gadgets) {
  const parts = c.name.split('::');
  const short = parts.pop();
  nsOpen(parts.join('::') || null);
  H.push(`class ${short}`, '{', '    Q_GADGET');
  for (const p of c.properties) H.push(`    Q_PROPERTY(${erase(p.type, false)} ${p.name} MEMBER m_${p.name})`);
  H.push('public:');
  const genSeen = new Set();
  for (const e of c.enums) {
    const n = e.alias && e.alias !== e.name ? e.alias : e.name;
    if (genSeen.has(n)) continue;
    genSeen.add(n);
    H.push(`    enum ${e.scoped ? 'class ' : ''}${n} {`, ...e.keys.map(([k, v]) => `        ${k} = ${v},`), '    };', `    Q_ENUM(${n})`);
  }
  for (const p of c.properties) H.push(`    ${erase(p.type, false)} m_${p.name} = ${defval(erase(p.type, false))};`);
  if (GADGET_EXTRA[c.name]) H.push(...GADGET_EXTRA[c.name]);
  H.push(`    bool operator==(const ${short} &) const = default;`, '};', '');
}
// QML value-type names that the original registers from C++ (QML_VALUE_TYPE / foreign)
const VALUE_TYPES = [['ark::controls::ArkImageInfo', 'arkImageInfo', 'ark.controls']];
nsOpen(null);
H.push('namespace rmstub_foreign {');
for (const [cls, qmlName] of VALUE_TYPES) {
  if (!gadgets.some(g => g.name === cls)) continue;
  H.push(`struct ${cls.replace(/::/g, '_')} { Q_GADGET QML_FOREIGN(${cls}) QML_VALUE_TYPE(${qmlName}) };`);
}
H.push('} // namespace rmstub_foreign', '');
const emitted = [];
for (const c of ordered) {
  if (excluded.has(c.name)) continue;
  const parts = c.name.split('::');
  parts.pop();
  nsOpen(parts.join('::') || null);
  H.push(emitClass(c));
  emitted.push(c);
}
nsOpen(null);
H.push('// ---- out-of-line lazy pointer getters ----', ...lateDefs);
fs.mkdirSync(outDir, { recursive: true });
fs.writeFileSync(path.join(outDir, 'stubs.h'), H.join('\n'));

// registration: every class into a URI derived from its namespace
const uriOf = c => {
  const p = c.name.split('::'); p.pop();
  if (!p.length) return 'com.remarkable';
  if (p[0] === 'xofm' && p[1] === 'libs') return p.slice(0, 3).join('.'); // xofm.libs.<lib>
  if (p[0] === 'ark') return p.slice(0, 2).join('.');
  return 'com.remarkable';
};
const R = ['// GENERATED by tools/gen_stubs.js', '#include "stubs.h"', '#include <QtQml>', '', '#include <QSet>', '', '// skip: QML names registered elsewhere (singleton instances, real backend classes)', 'static bool isGlobalUri(const char *u) { return !qstrcmp(u, "com.remarkable") || !qstrcmp(u, "xofm.libs.library"); }', '', 'void registerStubTypes(const QSet<QString> &skip)', '{'];
const seenReg = new Set();
// QML singletons: QML.Singleton classinfo, plus types the QML calls statically
const FORCE_SINGLETON = new Set(['ark::controls::ArkImageDataProvider']);
const isSingleton = c => FORCE_SINGLETON.has(c.name) || c.classInfo.some(([k, v]) => k === 'QML.Singleton' && v === 'true');
const qmlNameOf = c => {
  const q = (c.classInfo.find(([k]) => k === 'QML.Element') || [])[1];
  return q && q !== 'auto' && q !== 'anonymous' ? q : shortOf(c.name);
};
const reg = (c, uri) => {
  const name = qmlNameOf(c);
  const key = uri + '/' + name;
  if (seenReg.has(key)) return;
  seenReg.add(key);
  if (isSingleton(c))
    R.push(`    if (!(isGlobalUri("${uri}") && skip.contains(QStringLiteral("${name}")))) qmlRegisterSingletonType<${c.name}>("${uri}", 1, 0, "${name}", [](QQmlEngine *, QJSEngine *) -> QObject * { return new ${c.name}; });`);
  else
    R.push(`    if (!(isGlobalUri("${uri}") && skip.contains(QStringLiteral("${name}")))) qmlRegisterType<${c.name}>("${uri}", 1, 0, "${name}");`);
};
for (const c of emitted) reg(c, uriOf(c));
// the app's QML imports com.remarkable as an umbrella module: expose namespaced types there too
for (const c of emitted) if (!isSingleton(c)) reg(c, 'com.remarkable');
// gadgets carrying enums the QML reads (e.g. Page.StatusCode values)
for (const g of gadgets.filter(g => g.enums.length)) {
  const key = 'com.remarkable/' + shortOf(g.name);
  if (seenReg.has(key)) continue;
  seenReg.add(key);
  R.push(`    qmlRegisterUncreatableMetaObject(${g.name}::staticMetaObject, "com.remarkable", 1, 0, "${shortOf(g.name)}", QStringLiteral("value type"));`);
}
for (const [cls, , uri] of VALUE_TYPES) {
  if (gadgets.some(g => g.name === cls)) R.push(`    qmlRegisterTypesAndRevisions<rmstub_foreign::${cls.replace(/::/g, '_')}>("${uri}", 1);`);
}
R.push('}', '');
fs.writeFileSync(path.join(outDir, 'stubs_register.cpp'), R.join('\n'));
fs.writeFileSync(path.join(outDir, 'stub_classes.txt'), emitted.map(c => `${c.name}\t${uriOf(c)}`).join('\n') + '\n');
console.log(`stubbed ${emitted.length} QObject classes, ${classes.filter(c => c.kind === 'namespace').length} namespaces`);
