#!/usr/bin/env python3
"""
qrc_extract.py - dump every Qt resource tree (rcc data compiled into a binary).

Works on any binary (ELF/PE) without symbols: it finds the rcc "name" tables by
validating Qt's qt_hash, finds tree roots by pattern, then locates the payload
blob by matching the size-prefix chain. Supports rcc format v1-v3 (Qt5/Qt6),
zlib and zstd compression.

usage: python3 -I qrc_extract.py <binary> <outdir>
"""
import os, re, struct, sys, zlib

try:
    from compression import zstd  # Python 3.14+
except ImportError:  # pragma: no cover
    zstd = None

F_COMPRESSED, F_DIR, F_ZSTD = 1, 2, 4


def qt_hash(s):
    h = 0
    for ch in s:
        h = ((h << 4) + ord(ch)) & 0xFFFFFFFF
        h ^= (h & 0xF0000000) >> 23
        h &= 0x0FFFFFFF
    return h


def find_name_entries(buf):
    """Return {file_pos: name} for every valid rcc name entry."""
    out = {}
    for m in re.finditer(rb'(?:\x00[\x20-\x7e]){1,}', buf):
        s = m.start()
        # a run may contain several consecutive entries' chars only if broken by headers,
        # so each run start is a candidate entry start.
        p = s - 6
        if p < 0:
            continue
        ln, h = struct.unpack_from('>HI', buf, p)
        if ln == 0 or 2 * ln > m.end() - s:
            continue
        name = buf[s:s + 2 * ln].decode('utf-16-be')
        if qt_hash(name) == h:
            out[p] = name
    return out


def group_name_blobs(entries):
    """Group entries into contiguous blobs; return list of (base, {rel_off: name})."""
    blobs, used = [], set()
    for p in sorted(entries):
        if p in used:
            continue
        base, cur, tbl = p, p, {}
        while cur in entries:
            n = entries[cur]
            tbl[cur - base] = n
            used.add(cur)
            cur += 6 + 2 * len(n)
        blobs.append((base, tbl))
    return blobs


ROOT_RE = re.compile(rb'\x00\x00\x00\x00\x00\x02(....)\x00\x00\x00\x01', re.S)


def walk_tree(buf, tree, esize, names, max_nodes=200000):
    """Yield (path, flags, data_off) for files; raise on inconsistency."""
    files = []

    def ent(i):
        o = tree + i * esize
        if o + esize > len(buf):
            raise ValueError
        return o

    def rec(i, prefix, depth):
        if depth > 64 or len(files) > max_nodes:
            raise ValueError
        o = ent(i)
        noff, flags = struct.unpack_from('>IH', buf, o)
        if flags & F_DIR:
            cnt, first = struct.unpack_from('>II', buf, o + 6)
            if cnt > 100000:
                raise ValueError
            for c in range(first, first + cnt):
                co = ent(c)
                cn = struct.unpack_from('>I', buf, co)[0]
                if cn not in names:
                    raise ValueError
                rec(c, prefix + '/' + names[cn], depth + 1)
        else:
            if flags & ~(F_COMPRESSED | F_ZSTD):
                raise ValueError
            doff = struct.unpack_from('>I', buf, o + 10)[0]
            files.append((prefix, flags, doff))

    rec(0, '', 0)
    return files


def find_data_base(buf, files, hint):
    offs = sorted({f[2] for f in files})
    if len(offs) == 1:
        cands = [hint] if hint is not None else []
    else:
        size0 = offs[1] - offs[0] - 4
        pat = struct.pack('>I', size0)
        cands = [m.start() - offs[0] for m in re.finditer(re.escape(pat), buf)]
        if hint is not None:
            cands.sort(key=lambda c: abs(c - hint))
    for b in cands:
        if b < 0:
            continue
        ok = True
        for a, nxt in zip(offs, offs[1:]):
            if b + a + 4 > len(buf) or struct.unpack_from('>I', buf, b + a)[0] != nxt - a - 4:
                ok = False
                break
        if ok:
            return b
    return None


def data_base_candidates(buf, files, nbase):
    """Candidate payload-blob bases, nearest to the name blob first."""
    offs = sorted({f[2] for f in files})
    last = offs[-1]
    out = []
    # generic: chain match, sorted by distance to nbase
    if len(offs) > 1:
        size0 = offs[1] - offs[0] - 4
        pat = struct.pack('>I', size0)
        cs = [m.start() - offs[0] for m in re.finditer(re.escape(pat), buf)]
        cs = [b for b in cs if b >= 0 and all(
            b + a + 4 <= len(buf) and struct.unpack_from('>I', buf, b + a)[0] == n - a - 4
            for a, n in zip(offs, offs[1:]))]
        out += sorted(cs, key=lambda b: abs(nbase - b))
    # single file (or fallback): scan back from nbase for [u32 size][payload] ending at nbase-pad
    # (the last file's size field p satisfies p + 4 + size == nbase - pad, pad < 16)
    lo = max(0, nbase - 4 - 2 * 1024 * 1024)
    for p in range(nbase - 4, lo - 1, -1):
        d = nbase - (p + 4 + struct.unpack_from('>I', buf, p)[0])
        if 0 <= d < 16:
            out.append(p - last)
    seen = set()
    return [b for b in out if b >= 0 and not (b in seen or seen.add(b))]


def decode(buf, base, off, flags):
    p = base + off
    size = struct.unpack_from('>I', buf, p)[0]
    raw = buf[p + 4:p + 4 + size]
    if flags & F_ZSTD:
        if zstd is None:
            raise RuntimeError('zstd needs Python 3.14+')
        return zstd.decompress(raw)
    if flags & F_COMPRESSED:
        return zlib.decompress(raw[4:])
    return raw


def main():
    src, outdir = sys.argv[1], sys.argv[2]
    buf = open(src, 'rb').read()
    blobs = group_name_blobs(find_name_entries(buf))
    roots = [m.start() for m in ROOT_RE.finditer(buf)]
    total, trees = 0, 0
    manifest = []
    seen_trees = set()
    for root in roots:
        best = None
        # rcc emits [data][names][tree] back to back: try the nearest preceding name blob first
        ordered = sorted((b for b in blobs if b[0] < root), key=lambda b: root - b[0])
        for esize in (22, 14):
            for nbase, names in ordered:
                try:
                    files = walk_tree(buf, root, esize, names)
                except (ValueError, struct.error):
                    continue
                if files:
                    best = (esize, nbase, files)
                    break
            if best:
                break
        if not best:
            continue
        esize, nbase, files = best
        dbase = None
        for cand in data_base_candidates(buf, files, nbase):
            try:
                decoded = [(path, decode(buf, cand, doff, flags)) for path, flags, doff in files]
            except Exception:  # noqa
                continue
            dbase = cand
            break
        if dbase is None:
            print(f'[!] tree @0x{root:x}: {len(files)} files ({files[0][0]}...), data blob not found', file=sys.stderr)
            continue
        key = tuple(sorted(p for p, _ in decoded))
        if (key, dbase) in seen_trees:
            continue
        seen_trees.add((key, dbase))
        trees += 1
        for path, data in decoded:
            dst = os.path.join(outdir, path.lstrip('/'))
            try:
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                if os.path.isdir(dst):
                    dst += '.__file'
                with open(dst, 'wb') as f:
                    f.write(data)
            except (NotADirectoryError, FileExistsError):
                print(f'[!] {path}: path collision, skipped', file=sys.stderr)
                continue
            manifest.append(f'0x{root:08x}	{path}	{len(data)}')
            total += 1
    os.makedirs(outdir, exist_ok=True)
    with open(os.path.join(outdir, '_qrc_manifest.tsv'), 'w') as f:
        f.write('tree\tpath\tsize\n' + '\n'.join(manifest) + '\n')
    print(f'{src}: {trees} resource trees, {total} files -> {outdir}')


if __name__ == '__main__':
    main()
