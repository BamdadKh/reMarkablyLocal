#!/usr/bin/env python3
"""
moc_extract_elf.py - recover Qt 6 moc metadata (QMetaObject) from a stripped
AArch64/x86-64 ELF PIE (e.g. reMarkable xochitl) and emit reconstructed C++
class declarations: Q_OBJECT/Q_GADGET, Q_PROPERTY, signals, slots,
Q_INVOKABLE, enums, Q_CLASSINFO/QML_ELEMENT.

ELF port of tools/moc_extract.js (desktop/PE version). Pointers in PIE data are
resolved through .rela.dyn (RELATIVE -> local address, ABS64/GLOB_DAT -> symbol).

usage: python3 -I moc_extract_elf.py <binary> <outdir>
"""
import json, os, re, struct, sys

buf = open(sys.argv[1], 'rb').read()
outdir = sys.argv[2]
u32 = lambda o: struct.unpack_from('<I', buf, o)[0]
u64 = lambda o: struct.unpack_from('<Q', buf, o)[0]

# ---------- ELF ----------
assert buf[:4] == b'\x7fELF' and buf[4] == 2, 'need ELF64'
e_phoff, e_shoff = u64(0x20), u64(0x28)
e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHHHH', buf, 0x36)
loads = []
for i in range(e_phnum):
    p = e_phoff + i * e_phentsize
    p_type, p_flags, p_off, p_vaddr, _, p_filesz, p_memsz = struct.unpack_from('<IIQQQQQ', buf, p)
    if p_type == 1:
        loads.append((p_vaddr, p_memsz, p_off, p_filesz, p_flags))
secs = []
for i in range(e_shnum):  # noqa: E741 (section headers)
    s = e_shoff + i * e_shentsize
    name, typ, flags, addr, off, size, link, info, align, entsize = struct.unpack_from('<IIQQQQIIQQ', buf, s)
    secs.append(dict(name=name, type=typ, flags=flags, addr=addr, off=off, size=size, link=link, entsize=entsize))
shstr = secs[e_shstrndx]
for s in secs:
    o = shstr['off'] + s['name']
    s['name'] = buf[o:buf.index(b'\0', o)].decode()
sec = {s['name']: s for s in secs}


def va2off(va):
    for v, msz, off, fsz, fl in loads:
        if v <= va < v + fsz:
            return off + (va - v)
    return -1


def _sec_of(va):
    for s in secs:
        if s['flags'] & 2 and s['addr'] <= va < s['addr'] + s['size']:
            return s
    return None


# classify by SECTION (rodata often lives in the R+X segment, so segment flags are useless)
def is_exec(va):
    s = _sec_of(va)
    return bool(s and s['flags'] & 4)


def is_data(va):
    s = _sec_of(va)
    return bool(s and not s['flags'] & 4)


def cstr(o):
    return buf[o:buf.index(b'\0', o)].decode('utf-8', 'replace')


# dynamic symbols + relocations
dynsym, dynstr = sec['.dynsym'], sec['.dynstr']
syms = []
for i in range(dynsym['size'] // 24):
    o = dynsym['off'] + i * 24
    st_name, st_info, st_other, st_shndx, st_value, st_size = struct.unpack_from('<IBBHQQ', buf, o)
    syms.append((cstr(dynstr['off'] + st_name), st_value))
reloc = {}  # va -> ('rel', target) | ('sym', name)
RELATIVE = {1027, 8}      # R_AARCH64_RELATIVE, R_X86_64_RELATIVE
SYMBOLIC = {257, 1025, 1, 6}  # ABS64, GLOB_DAT (aarch64 / x86-64)
for s in secs:
    if s['type'] != 4:  # SHT_RELA
        continue
    for i in range(s['size'] // 24):
        r_off, r_info, r_add = struct.unpack_from('<QQq', buf, s['off'] + i * 24)
        t, si = r_info & 0xffffffff, r_info >> 32
        if t in RELATIVE:
            reloc[r_off] = ('rel', r_add)
        elif t in SYMBOLIC and si < len(syms):
            nm, val = syms[si]
            reloc[r_off] = ('rel', val + r_add) if val and not nm else ('sym', nm)


def ptr(va):
    r = reloc.get(va)
    if r is None:
        o = va2off(va)
        return ('rel', u64(o)) if o >= 0 else ('rel', 0)
    return r


# ---------- metatypes ----------
BUILTIN = {0: 'void', 1: 'bool', 2: 'int', 3: 'uint', 4: 'qlonglong', 5: 'qulonglong', 6: 'double', 7: 'QChar',
           8: 'QVariantMap', 9: 'QVariantList', 10: 'QString', 11: 'QStringList', 12: 'QByteArray', 13: 'QBitArray',
           14: 'QDate', 15: 'QTime', 16: 'QDateTime', 17: 'QUrl', 18: 'QLocale', 19: 'QRect', 20: 'QRectF',
           21: 'QSize', 22: 'QSizeF', 23: 'QLine', 24: 'QLineF', 25: 'QPoint', 26: 'QPointF', 27: 'QRegularExpression',
           28: 'QVariantHash', 29: 'QEasingCurve', 30: 'QUuid', 31: 'void*', 32: 'long', 33: 'short', 34: 'char',
           35: 'ulong', 36: 'ushort', 37: 'uchar', 38: 'float', 39: 'QObject*', 40: 'signed char', 41: 'QVariant',
           42: 'QModelIndex', 43: 'void', 44: 'QPersistentModelIndex', 45: 'QJsonValue', 46: 'QJsonObject',
           47: 'QJsonArray', 48: 'QJsonDocument', 49: 'QCborValue', 50: 'QCborArray', 51: 'QCborMap',
           52: 'QCborSimpleType', 53: 'QVariantPair', 54: 'std::nullptr_t', 55: 'char16_t', 56: 'char32_t',
           57: 'QByteArrayList', 58: 'qfloat16', 0x1000: 'QFont', 0x1001: 'QPixmap', 0x1002: 'QBrush', 0x1003: 'QColor',
           0x1004: 'QPalette', 0x1005: 'QIcon', 0x1006: 'QImage', 0x1007: 'QPolygon', 0x1008: 'QRegion',
           0x1009: 'QBitmap', 0x100a: 'QCursor', 0x100b: 'QKeySequence', 0x100c: 'QPen', 0x100d: 'QTextLength',
           0x100e: 'QTextFormat', 0x100f: 'QTransform', 0x1010: 'QMatrix4x4', 0x1011: 'QVector2D',
           0x1012: 'QVector3D', 0x1013: 'QVector4D', 0x1014: 'QQuaternion', 0x1015: 'QPolygonF',
           0x1016: 'QColorSpace', 0x2000: 'QSizePolicy'}


def demangle_mo(sym):
    """_ZN7QObject16staticMetaObjectE -> QObject"""
    m = re.match(r'_ZN((?:\d+\w+?)+)16staticMetaObjectE$', sym)
    if not m:
        return sym
    s, parts = m.group(1), []
    while s:
        n = re.match(r'\d+', s).group(0)
        s = s[len(n):]
        parts.append(s[:int(n)])
        s = s[int(n):]
    return '::'.join(parts)


# ---------- find QMetaObjects ----------
# struct QMetaObject::Data { superdata; stringdata; data; static_metacall; relatedMetaObjects; metaTypes; extradata; }
metaobjects = []
for s in secs:
    if s['type'] != 1 or s['flags'] & 4 or not s['flags'] & 2:  # PROGBITS, alloc, not exec
        continue
    for va in range(s['addr'] - s['addr'] % 8, s['addr'] + s['size'] - 56, 8):
        k1, sd = ptr(va + 8)
        k2, dt = ptr(va + 16)
        if k1 != 'rel' or k2 != 'rel' or not is_data(sd) or not is_data(dt):
            continue
        k3, smc = ptr(va + 24)
        if k3 == 'rel' and smc and not is_exec(smc):
            continue
        do, so = va2off(dt), va2off(sd)
        if do < 0 or so < 0:
            continue
        h = lambda i: u32(do + i * 4)
        if not 9 <= h(0) <= 14 or h(1) != 0 or h(4) > 3000 or h(6) > 3000 or h(8) > 500 or h(2) > 100:
            continue
        off0, len0 = u32(so), u32(so + 4)
        if not 1 <= len0 <= 300 or off0 > 1_000_000:
            continue
        nm = buf[so + off0:so + off0 + len0]
        if not re.fullmatch(rb'[A-Za-z_][A-Za-z0-9_:]*', nm) or buf[so + off0 + len0] != 0:
            continue
        metaobjects.append(dict(va=va, sd=so, dt=do, sup=ptr(va), smc=smc if k3 == 'rel' else 0, name=nm.decode()))
by_va = {m['va']: m for m in metaobjects}


def resolve_super(p):
    kind, v = p
    if kind == 'sym':
        return demangle_mo(v)
    if not v:
        return None
    return by_va[v]['name'] if v in by_va else None


def decode(mo):
    u = lambda i: u32(mo['dt'] + i * 4)

    def s(i):
        off, ln = u32(mo['sd'] + i * 8), u32(mo['sd'] + i * 8 + 4)
        return buf[mo['sd'] + off:mo['sd'] + off + ln].decode('utf-8', 'replace')

    tn = lambda t: s(t & 0x7fffffff) if t & 0x80000000 else BUILTIN.get(t, f'/*metatype {t}*/QVariant')
    c = dict(revision=u(0), name=s(u(1)), super=resolve_super(mo['sup']), classInfo=[], methods=[],
             properties=[], enums=[], constructors=[], flags=u(12), signalCount=u(13))
    for i in range(u(2)):
        b = u(3) + i * 2
        c['classInfo'].append([s(u(b)), s(u(b + 1))])

    def methods(count, idx, ctor):
        res = []
        for i in range(count):
            b = idx + i * 6
            name, argc, params, tag, flags = s(u(b)), u(b + 1), u(b + 2), u(b + 3), u(b + 4)
            if argc > 40:
                raise ValueError
            ret = '' if ctor else tn(u(params))
            p0 = params if ctor else params + 1
            args = [dict(type=tn(u(p0 + a)), name=s(u(p0 + argc + a))) for a in range(argc)]
            res.append(dict(name=name, ret=ret, args=args, access=['private', 'protected', 'public', '?'][flags & 3],
                            kind=['method', 'signal', 'slot', 'constructor'][(flags >> 2) & 3],
                            cloned=bool(flags & 0x20), isConst=bool(flags & 0x100), tag=s(tag) if tag else ''))
        return res

    c['methods'] = methods(u(4), u(5), False)
    for i in range(u(6)):
        b = u(7) + i * 5
        c['properties'].append(dict(name=s(u(b)), type=tn(u(b + 1)), flags=u(b + 2), notify=u(b + 3), revision=u(b + 4)))
    for i in range(u(8)):
        b = u(9) + i * 5
        name, alias, flags, cnt, data = s(u(b)), s(u(b + 1)), u(b + 2), u(b + 3), u(b + 4)
        keys = [[s(u(data + k * 2)), struct.unpack('<i', struct.pack('<I', u(data + k * 2 + 1)))[0]] for k in range(cnt)]
        c['enums'].append(dict(name=name, alias=alias, isFlag=bool(flags & 1), scoped=bool(flags & 2), keys=keys))
    c['constructors'] = methods(u(10), u(11), True)
    return c


PF = dict(Readable=1, Writable=2, Resettable=4, Constant=0x400, Final=0x800, Required=0x1000000)
SCALAR = re.compile(r'^(bool|int|uint|double|float|qreal|qint\d+|quint\d+|qlonglong|qulonglong|long|short|char|uchar|ushort|ulong)$')


def cref(t):
    if t.endswith('*') or SCALAR.match(t):
        return t
    if re.match(r'^[A-Z][A-Za-z0-9_]*$', t) and not re.match(r'^Q[A-Z]', t):
        return t  # probably an enum
    return f'const {t} &'


def arglist(m):
    return ', '.join(f"{cref(a['type'])}{' ' + a['name'] if a['name'] else ''}" for a in m['args'])


def header(c, binname):
    L = [f'// Reconstructed from moc metadata in {binname} (QMetaObject revision {c["revision"]}).',
         '// Signatures are exact; member variables and method bodies are NOT in the metadata -',
         '// see tablet/decompiled/<binary>/ for the pseudo-C of each method.',
         '#pragma once', '', '#include <QObject>', '#include <QtCore>', '#include <QtQml/qqmlregistration.h>', '']
    parts = c['name'].split('::')
    short = parts.pop()
    if parts:
        L += [f'namespace {"::".join(parts)} {{', '']
    if c['kind'] == 'namespace':
        L += [f'namespace {short} {{', 'Q_NAMESPACE']
        for k, v in c['classInfo']:
            L.append(f'Q_CLASSINFO({json.dumps(k)}, {json.dumps(v)})')
        for e in c['enums']:
            L.append(f"enum {'class ' if e['scoped'] else ''}{e['name']} {{")
            L += [f'    {k} = {v},' for k, v in e['keys']]
            L += ['};', f"Q_ENUM_NS({e['name']})"]
        L.append(f'}} // namespace {short}')
    else:
        gadget = c['kind'] == 'gadget'
        sup = None if gadget else (c['super'] or 'QObject')
        L += [f'class {short} : public {sup}' if sup else f'class {short}', '{', '    Q_GADGET' if gadget else '    Q_OBJECT']
        for k, v in c['classInfo']:
            if k == 'QML.Element':
                L.append('    QML_ELEMENT' if v == 'auto' else f'    QML_NAMED_ELEMENT({v})')
            elif k == 'QML.Singleton' and v == 'true':
                L.append('    QML_SINGLETON')
            elif k == 'QML.Creatable' and v == 'false':
                L.append('    QML_UNCREATABLE("")')
            elif k == 'QML.Foreign':
                L.append(f'    QML_FOREIGN({v})')
            elif k == 'QML.Attached':
                L.append(f'    QML_ATTACHED({v})')
            else:
                L.append(f'    Q_CLASSINFO({json.dumps(k)}, {json.dumps(v)})')
        for p in c['properties']:
            cap = p['name'][:1].upper() + p['name'][1:]
            bits = [f"{p['type']} {p['name']}"]
            if p['flags'] & PF['Readable']:
                bits.append(f"READ {p['name']}")
            if p['flags'] & PF['Writable']:
                bits.append(f'WRITE set{cap}')
            if p['flags'] & PF['Resettable']:
                bits.append(f'RESET reset{cap}')
            if p['notify'] != 0xffffffff and p['notify'] < len(c['methods']) and not p['flags'] & PF['Constant']:
                bits.append(f"NOTIFY {c['methods'][p['notify']]['name']}")
            for f in ('Constant', 'Final', 'Required'):
                if p['flags'] & PF[f]:
                    bits.append(f.upper())
            L.append(f"    Q_PROPERTY({' '.join(bits)})")
        if c['enums']:
            L += ['', 'public:']
            for e in c['enums']:
                nm = e['alias'] if e['alias'] and e['alias'] != e['name'] else e['name']
                L.append(f"    enum {'class ' if e['scoped'] else ''}{nm} {{")
                L += [f'        {k} = {v},' for k, v in e['keys']]
                L.append('    };')
                L += [f"    Q_DECLARE_FLAGS({e['name']}, {nm})", f"    Q_FLAG({e['name']})"] if e['isFlag'] else [f"    Q_ENUM({e['name']})"]
        L += ['', 'public:']
        for k in c['constructors']:
            L.append(f'    Q_INVOKABLE explicit {short}({arglist(k)});')
        if not c['constructors']:
            L.append(f'    {short}();' if gadget else f'    explicit {short}(QObject *parent = nullptr);')
        for p in c['properties']:
            cap = p['name'][:1].upper() + p['name'][1:]
            if p['flags'] & PF['Readable']:
                L.append(f"    {p['type']} {p['name']}() const;")
            if p['flags'] & PF['Writable']:
                L.append(f"    void set{cap}({cref(p['type'])} value);")
        seen = set()

        def emit(ms, prefix):
            for m in ms:
                sig = f"{m['name']}({arglist(m)})"
                if sig in seen:
                    continue
                seen.add(sig)
                L.append(f"    {prefix}{m['ret']} {sig}{' const' if m['isConst'] else ''};")
        for acc in ('public', 'protected', 'private'):
            inv = [m for m in c['methods'] if m['kind'] == 'method' and m['access'] == acc and not m['cloned']]
            if inv:
                L += ['', f'{acc}:']
                emit(inv, 'Q_INVOKABLE ')
        sigs = [m for m in c['methods'] if m['kind'] == 'signal' and not m['cloned']]
        if sigs:
            L += ['', 'Q_SIGNALS:']
            emit(sigs, '')
        for acc in ('public', 'protected', 'private'):
            sl = [m for m in c['methods'] if m['kind'] == 'slot' and m['access'] == acc and not m['cloned']]
            if sl:
                L += ['', f'{acc} Q_SLOTS:']
                emit(sl, '')
        L += ['};']
    if parts:
        L += ['', f'}} // namespace {"::".join(parts)}']
    return '\n'.join(L) + '\n'


classes, names = [], set()
for mo in metaobjects:
    try:
        c = decode(mo)
    except Exception:  # noqa
        continue
    if c['name'] in names:
        continue
    c['va'] = hex(mo['va'])
    c['static_metacall'] = hex(mo['smc'])
    names.add(c['name'])
    classes.append(c)
for c in classes:
    if c['super']:
        c['kind'] = 'object'
    elif not c['methods'] and not c['properties'] and any(o['name'].startswith(c['name'] + '::') for o in classes):
        c['kind'] = 'namespace'
    else:
        c['kind'] = 'gadget'
os.makedirs(os.path.join(outdir, 'headers'), exist_ok=True)
json.dump(classes, open(os.path.join(outdir, 'metaobjects.json'), 'w'), indent=1)
binname = os.path.basename(sys.argv[1])
for c in classes:
    open(os.path.join(outdir, 'headers', c['name'].replace('::', '_') + '.h'), 'w').write(header(c, binname))
qml = [dict(cls=c['name'], info=dict(c['classInfo'])) for c in classes if any(k.startswith('QML.') for k, _ in c['classInfo'])]
json.dump(qml, open(os.path.join(outdir, 'qml_types.json'), 'w'), indent=1)
print(f'{binname}: metaobjects={len(metaobjects)} classes={len(classes)} qml-registered={len(qml)}')
