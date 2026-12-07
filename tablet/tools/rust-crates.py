#!/usr/bin/env python3
"""rust-crates.py <rust binary>... : list workspace crates and crates.io dependencies (name-version)
embedded as panic-location paths. Output feeds a reconstructed Cargo.toml."""
import re, sys
for path in sys.argv[1:]:
    b = open(path, 'rb').read()
    deps = sorted(set(m.group(1).decode() for m in re.finditer(rb'(?:registry/src/[^/]+|rust/deps)/([A-Za-z0-9_-]+-\d+\.\d+\.\d+[A-Za-z0-9.+-]*)/', b)))
    own = sorted(set(m.group(1).decode() for m in re.finditer(rb'crates/([A-Za-z0-9_-]+)/src/', b)))
    rustc = sorted(set(m.group(1).decode() for m in re.finditer(rb'/rustc/([0-9a-f]{40})/', b)))
    print(f'## {path.split("/")[-1]}\nrustc commit: {", ".join(rustc) or "?"}\nworkspace crates: {", ".join(own) or "-"}\ndependencies ({len(deps)}):')
    for d in deps:
        n, v = re.match(r'(.+?)-(\d+\.\d+\.\d+.*)', d).groups()
        print(f'  {n} = "={v}"')
    print()
