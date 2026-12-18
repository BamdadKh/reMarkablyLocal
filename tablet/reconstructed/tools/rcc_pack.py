#!/usr/bin/env python3
"""
rcc_pack.py - build a binary Qt resource file (.rcc, the format `rcc -binary` writes)
from a directory tree, without needing Qt installed.

    python3 rcc_pack.py <srcdir> <out.rcc> [--prefix /]

Every file under <srcdir> becomes qrc:/<prefix>/<relative path>. The file is loaded
on the tablet by preload/qrc_override.c, which registers it *before* xochitl's own
embedded resources, so any path present here overrides the built-in file.

Format (all big-endian), rcc format version 2:
  header : "qres" u32 version, u32 tree_off, u32 data_off, u32 names_off
  tree   : 22-byte nodes; root first, then every directory's children contiguous,
           sorted by qt_hash(name)  (QResourceRoot::findNode binary-searches on it)
           dir : u32 name_off, u16 flags=2, u32 child_count, u32 first_child, u64 mtime
           file: u32 name_off, u16 flags=0, u16 territory, u16 language, u32 data_off, u64 mtime
  data   : u32 size + bytes
  names  : u16 len, u32 qt_hash, UTF-16BE chars
"""
import os, struct, sys, time


def qt_hash(s):
    enc = s.encode('utf-16-be')
    h = 0
    for unit in struct.unpack('>%dH' % (len(enc) // 2), enc):  # Qt hashes UTF-16 code units
        h = ((h << 4) + unit) & 0xFFFFFFFF
        h ^= (h & 0xF0000000) >> 23
        h &= 0x0FFFFFFF
    return h


class Node:
    def __init__(self, name, path=None):
        self.name, self.path, self.children = name, path, {}


def build_tree(srcdir, prefix):
    root = Node('')
    base = root
    for part in [p for p in prefix.strip('/').split('/') if p]:
        base = base.children.setdefault(part, Node(part))
    for dirpath, dirnames, filenames in os.walk(srcdir):
        dirnames.sort()
        rel = os.path.relpath(dirpath, srcdir)
        node = base
        if rel != '.':
            for part in rel.replace(os.sep, '/').split('/'):
                node = node.children.setdefault(part, Node(part))
        for fn in sorted(filenames):
            if fn.startswith('_qrc_manifest') or fn.endswith('.orig'):
                continue
            node.children[fn] = Node(fn, os.path.join(dirpath, fn))
    return root


def pack(srcdir, out, prefix='/'):
    root = build_tree(srcdir, prefix)
    # a new timestamp => Qt will not reuse AOT/disk caches for these files. SOURCE_DATE_EPOCH makes the same
    # source give the same file, so an automatic update does not take a rebuild for a change.
    mtime = int(os.environ.get('SOURCE_DATE_EPOCH') or time.time()) * 1000
    names, name_off = bytearray(), {}
    data = bytearray()

    def name_offset(n):
        if n not in name_off:
            name_off[n] = len(names)
            enc = n.encode('utf-16-be')
            names.extend(struct.pack('>HI', len(enc) // 2, qt_hash(n)) + enc)
        return name_off[n]

    # BFS order: index assignment
    order, queue = [root], [root]
    first_child = {}
    while queue:
        nxt = []
        for n in queue:
            if n.path is None:
                kids = sorted(n.children.values(), key=lambda c: qt_hash(c.name))
                first_child[id(n)] = len(order)
                order.extend(kids)
                n.sorted = kids
                nxt.extend(kids)
        queue = nxt
    tree = bytearray()
    for n in order:
        noff = 0 if n is root else name_offset(n.name)
        if n.path is None:
            tree += struct.pack('>IHIIQ', noff, 2, len(n.sorted), first_child[id(n)], 0)
        else:
            blob = open(n.path, 'rb').read()
            doff = len(data)
            data += struct.pack('>I', len(blob)) + blob
            tree += struct.pack('>IHHHIQ', noff, 0, 0, 1, doff, mtime)  # territory=AnyTerritory, language=C
    hdr_len = 20
    tree_off = hdr_len
    data_off = tree_off + len(tree)
    names_off = data_off + len(data)
    with open(out, 'wb') as f:
        f.write(b'qres' + struct.pack('>IIII', 2, tree_off, data_off, names_off))
        f.write(tree)
        f.write(data)
        f.write(names)
    nfiles = sum(1 for n in order if n.path)
    print(f'{out}: {nfiles} files, {os.path.getsize(out)} bytes')


def verify(rcc, srcdir, prefix='/'):
    """Resolve every source file through a port of QResourceRoot::findNode and compare bytes."""
    b = open(rcc, 'rb').read()
    assert b[:4] == b'qres'
    ver, t, d, n = struct.unpack_from('>IIII', b, 4)
    esz = 22 if ver >= 2 else 14

    def name_at(i):
        off = struct.unpack_from('>I', b, t + i * esz)[0]
        ln = struct.unpack_from('>H', b, n + off)[0]
        return b[n + off + 6:n + off + 6 + 2 * ln].decode('utf-16-be'), struct.unpack_from('>I', b, n + off + 2)[0]

    def find(path):
        node = 0
        for seg in [s for s in path.split('/') if s]:
            flags = struct.unpack_from('>H', b, t + node * esz + 4)[0]
            if not flags & 2:
                return None
            cnt, first = struct.unpack_from('>II', b, t + node * esz + 6)
            h, lo, hi = qt_hash(seg), first, first + cnt - 1
            hit = None
            while lo <= hi:  # binary search on hash, like Qt
                mid = (lo + hi) // 2
                _, mh = name_at(mid)
                if mh == h:
                    while mid > first and name_at(mid - 1)[1] == h:
                        mid -= 1
                    while mid < first + cnt and name_at(mid)[1] == h:
                        if name_at(mid)[0] == seg:
                            hit = mid
                            break
                        mid += 1
                    break
                lo, hi = (mid + 1, hi) if mh < h else (lo, mid - 1)
            if hit is None:
                return None
            node = hit
        doff = struct.unpack_from('>I', b, t + node * esz + 10)[0]
        size = struct.unpack_from('>I', b, d + doff)[0]
        return b[d + doff + 4:d + doff + 4 + size]

    bad = 0
    for dirpath, _, files in os.walk(srcdir):
        for fn in files:
            if fn.startswith('_qrc_manifest') or fn.endswith('.orig'):
                continue
            rel = os.path.relpath(os.path.join(dirpath, fn), srcdir).replace(os.sep, '/')
            if find(prefix.rstrip('/') + '/' + rel) != open(os.path.join(dirpath, fn), 'rb').read():
                print('MISMATCH', rel)
                bad += 1
    print('verify:', 'OK' if not bad else f'{bad} mismatches')
    return bad == 0


if __name__ == '__main__':
    args = sys.argv[1:]
    if args and args[0] == '--verify':
        sys.exit(0 if verify(args[1], args[2]) else 1)
    prefix = '/'
    if '--prefix' in args:
        i = args.index('--prefix')
        prefix = args[i + 1]
        del args[i:i + 2]
    pack(args[0], args[1], prefix)
