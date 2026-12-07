#!/usr/bin/env python3
"""
group_by_source.py - regroup Ghidra pseudo-C (DecompileAll.java output) of a stripped
Linux binary into the ORIGINAL source files, so the decompiled tree mirrors the real repo.

  1. A function whose body references a build path (/home/runner/work/xochitl/xochitl/src/x.cpp,
     left by qCDebug/Q_ASSERT/__FILE__) is assigned to that file.
  2. The linker lays out each object file's .text contiguously, so unassigned functions between
     two functions of the same file are assigned to it too (gap fill).
  3. moc metadata names each class's qt_static_metacall; those functions are renamed
     Class::qt_static_metacall and placed in that class's file when known.
Everything left goes to _unattributed/<namespace or address range>.c

  4. With --elf <binary>: Ghidra labels such as PTR_s_crates_cli_src_cli_rs_00385338 (Rust panic
     Location structs: a relocated pointer to a path that is NOT NUL-terminated, so Ghidra
     truncates it) are resolved through the ELF's R_AARCH64_RELATIVE relocations to the full
     path. Needed for Rust binaries; also helps C++ where Ghidra did not inline the string.

usage: python3 -I group_by_source.py <decompiled dir> <out dir> [metaobjects.json] [--base 0x100000]
                                     [--elf <binary>] [--repo <name for relative crate paths>]
"""
import json, os, re, struct, sys
from collections import defaultdict

args = sys.argv[1:]


def opt(name, default=None):
    if name in args:
        i = args.index(name)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    return default


base = int(opt('--base', '0x100000'), 0)
elf_path = opt('--elf')
in_dir, out_dir = args[0], args[1]
mo_json = args[2] if len(args) > 2 else None
repo_name = opt('--repo') or os.path.basename(os.path.normpath(in_dir))

SRC_EXT = r'\.(?:cpp|cc|c|h|hpp|rs)'
ANYPATH = re.compile(rb'[A-Za-z0-9_./+-]{3,240}' + SRC_EXT.encode())


def norm_path(p):
    """Map a build path to (key, weight). key is repo/relpath; weight favours the project's own code."""
    m = re.search(r'/home/runner/work/([^/]+)/[^/]+/(.+)$', p)
    if m:
        return f'{m.group(1)}/{m.group(2)}', 100
    m = re.search(r'buildtrees/([^/]+)/src/[^/]+/(.+)$', p)
    if m:
        return f'vcpkg-{m.group(1)}/{m.group(2)}', 100
    m = re.search(r'(?:registry/src/[^/]+|rust/deps|vendor)/([^/]+)/(.+)$', p)
    if m:
        return f'_deps/{m.group(1)}/{m.group(2)}', 1
    m = re.search(r'(?:^|/)(library/.+)$', p)
    if m and ('rustc' in p or p.startswith('library/')):
        return f'_rust-std/{m.group(1)}', 1
    if p.startswith('crates/') or p.startswith('src/'):
        return f'{repo_name}/{p}', 100
    return None, 0


def elf_label_paths(path):
    """vaddr (Ghidra address) -> source path, for path strings and relocated pointers to them."""
    b = open(path, 'rb').read()
    assert b[:4] == b'\x7fELF' and b[4] == 2
    phoff, shoff = struct.unpack_from('<QQ', b, 0x20)
    phentsize, phnum, shentsize, shnum = struct.unpack_from('<HHHH', b, 0x36)
    loads = []
    for i in range(phnum):
        t, _, off, va, _, fsz = struct.unpack_from('<IIQQQQ', b, phoff + i * phentsize)
        if t == 1:
            loads.append((va, off, fsz))

    def v2o(va):
        for s, o, n in loads:
            if s <= va < s + n:
                return o + va - s
        return None

    def o2v(fo):
        for s, o, n in loads:
            if o <= fo < o + n:
                return s + fo - o
        return None

    out = {}
    for m in ANYPATH.finditer(b):
        va = o2v(m.start())
        if va is not None:
            out[va + base] = m.group(0).decode('ascii', 'replace')
    strs = {va - base: p for va, p in out.items()}
    for i in range(shnum):
        _, st, _, _, off, size, _, _, _, ent = struct.unpack_from('<IIQQQQIIQQ', b, shoff + i * shentsize)
        if st != 4 or ent != 24:  # SHT_RELA
            continue
        for k in range(0, size, 24):
            r_off, r_info, r_add = struct.unpack_from('<QQq', b, off + k)
            if r_info & 0xffffffff == 1027 and r_add in strs:  # R_AARCH64_RELATIVE -> path string
                out[r_off + base] = strs[r_add]
    return out


label_path = elf_label_paths(elf_path) if elf_path else {}
LABEL = re.compile(r'\b(?:PTR|DAT|s|PTR_s)_[A-Za-z0-9_]*?([0-9a-f]{8})\b')

HDR = re.compile(r'^// ([0-9a-f]{8,16})  (.*)$')
PATH = re.compile(r'/home/runner/(?:work/([^/]+)/[^/]+|\.cache/rm-build/vcpkg/[^/]+/buildtrees/([^/]+)/src/[^/]+)/([A-Za-z0-9_./+-]+\.(?:cpp|cc|c|h|hpp|rs))')

funcs = []
for dp, _, fns in os.walk(in_dir):
    for fn in fns:
        if not fn.endswith('.c'):
            continue
        rel = os.path.relpath(os.path.join(dp, fn), in_dir).replace(os.sep, '/')
        ns = None if rel.startswith('_global/') else rel[:-2]
        cur = None
        for line in open(os.path.join(dp, fn), encoding='utf-8', errors='replace'):
            m = HDR.match(line.rstrip('\n'))
            if m:
                cur = dict(addr=int(m.group(1), 16), name=m.group(2), ns=ns, body=[line])
                funcs.append(cur)
            elif cur:
                cur['body'].append(line)
funcs.sort(key=lambda f: f['addr'])

# (3) moc names
metacall = {}
if mo_json and os.path.exists(mo_json):
    for c in json.load(open(mo_json)):
        smc = int(c.get('static_metacall', '0x0'), 16)
        if smc:
            metacall[smc + base] = c['name']
for f in funcs:
    if f['addr'] in metacall:
        f['name'] = metacall[f['addr']] + '::qt_static_metacall'
        f['cls'] = metacall[f['addr']]

# (1) direct path references (a function citing several files: take the most cited)
for f in funcs:
    hits = defaultdict(int)
    text = ''.join(f['body'])
    for m in PATH.finditer(text):
        repo = m.group(1) or ('vcpkg-' + m.group(2))
        rel = m.group(3)
        if rel.startswith('build/'):      # installed third-party headers (fmt, xostd...): inlined, not the owner
            continue
        # a .cpp citation identifies the owning translation unit; header hits are usually inlined code
        hits[f'{repo}/{rel}'] += 100 if not rel.endswith(('.h', '.hpp')) else 1
    if label_path:
        for m in LABEL.finditer(text):
            p = label_path.get(int(m.group(1), 16))
            if p:
                key, w = norm_path(p)
                if key and '/build/' not in key:
                    hits[key] += w if not key.endswith(('.h', '.hpp')) else 1
    if hits:
        f['src'] = max(hits, key=hits.get)
        f['how'] = 'direct'

# (2) gap fill between two functions of the same file (max 400 functions apart)
last_idx = {}
for i, f in enumerate(funcs):
    s = f.get('src')
    if not s or f.get('how') != 'direct':
        continue
    j = last_idx.get(s)
    if j is not None and i - j <= 400:
        between = funcs[j + 1:i]
        if all(not g.get('src') or g['src'] == s for g in between):
            for g in between:
                if not g.get('src'):
                    g['src'], g['how'] = s, 'gap'
    last_idx[s] = i

# class -> file (from the qt_static_metacall's neighbours)
cls_file = {}
for i, f in enumerate(funcs):
    if f.get('cls') and f.get('src'):
        cls_file.setdefault(f['cls'], f['src'])

out = defaultdict(list)
for f in funcs:
    if f.get('src'):
        key = f['src']
    elif f['ns']:
        key = '_unattributed/namespaces/' + f['ns'] + '.c'
    else:
        key = '_unattributed/by-address/%06x.c' % (f['addr'] & ~0xffff)
    out[key].append(f)

def short_path(key, seg_max=40, total_max=150):
    """Keep generated paths clone-able on Windows (MAX_PATH 260 incl. the clone dir): long C++ template
    namespaces become <prefix>~<hash>. The full name stays in the file header and INDEX.txt."""
    import hashlib
    def h(s):
        return hashlib.sha1(s.encode()).hexdigest()[:8]
    parts = key.split('/')
    parts = [p if len(p) <= seg_max else p[:seg_max - 9] + '~' + h(p) for p in parts]
    out_key = '/'.join(parts)
    if len(out_key) > total_max:
        head = '/'.join(parts[:3])
        out_key = head + '/' + parts[-1][:40] + '~' + h(key)
    return re.sub(r'[<>:"|?*\\]', '_', out_key)


os.makedirs(out_dir, exist_ok=True)
index = []
for key, fs in sorted(out.items()):
    fname = key if key.endswith('.c') else key + '.decomp.c'
    if fname.startswith('_unattributed/namespaces/'):
        fname = short_path(fname[:-2]) + '.c'
    dst = os.path.join(out_dir, fname)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(dst, 'w') as fh:
        fh.write(f'// Ghidra pseudo-C regrouped by original source file: {key}\n'
                 f'// {len(fs)} functions ({sum(1 for f in fs if f.get("how") == "direct")} cite this file directly, '
                 f'rest placed by link order). NOT compilable; reference for re-implementation.\n')
        for f in fs:
            body = ''.join(f['body'])
            if f['name'].endswith('::qt_static_metacall'):
                body = body.replace(body.split('\n', 1)[0], f"// {f['addr']:08x}  {f['name']}", 1)
            fh.write(body)
    index.append(f'{len(fs):6d}  {key}' + (f'\n        -> {fname}' if fname != key and fname != key + '.decomp.c' else ''))
attributed = sum(1 for f in funcs if f.get('src'))
with open(os.path.join(out_dir, 'INDEX.txt'), 'w') as fh:
    fh.write(f'{len(funcs)} functions, {attributed} attributed to {sum(1 for k in out if not k.startswith("_"))} source files\n\n')
    fh.write('\n'.join(index) + '\n')
print(f'{in_dir}: {len(funcs)} functions, {attributed} attributed, {len(out)} output files')
