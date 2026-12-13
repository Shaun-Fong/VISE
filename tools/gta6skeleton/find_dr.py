"""Find drawable/fragment resource names anywhere in an RPF9 archive.

Strategy that does not depend on resource header layout: for every 4096-aligned
page start (16 zero bytes then a zlib header) inflate the stream and pull any
`name.#ext` strings out of the inflated bytes.  The page start is then the
resource's entry offset (page + 16), which is what a decoder would use.
"""
from __future__ import annotations

import json
import mmap
import re
import sys
import zlib

NAME_RE = re.compile(
    rb"(?<![A-Za-z0-9_\-])([A-Za-z0-9_\-]{2,120}\.#(?:dr|ft|dd|ydr|yft|str|tex|map))"
)


def main() -> int:
    archive = sys.argv[1]
    out_path = sys.argv[2]
    limit = int(sys.argv[3]) if len(sys.argv) > 3 else 0
    f = open(archive, "rb")
    m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    size = len(m)
    rows = []
    pages = 0
    pos = 0
    while pos < size - 4096:
        if m[pos] or m[pos + 1] or m[pos + 2] or m[pos + 3]:
            pos += 4096
            continue
        if m[pos + 16] != 0x78:
            pos += 4096
            continue
        d = zlib.decompressobj()
        try:
            data = d.decompress(m[pos + 16 : pos + 16 + 0x10000 + 0x1000]) + d.flush()
        except zlib.error:
            pos += 4096
            continue
        if not d.eof:
            pos += 4096
            continue
        pages += 1
        for hit in NAME_RE.finditer(data):
            rows.append({"off": pos + 16, "name": hit.group(1).decode("ascii", "replace")})
            if limit and len(rows) >= limit:
                break
        pos += 4096
        if limit and len(rows) >= limit:
            break
    m.close()
    f.close()
    with open(out_path, "w", encoding="utf-8") as fh:
        for row in rows:
            fh.write(json.dumps(row, ensure_ascii=False) + "\n")
    names = [row["name"] for row in rows]
    print(f"pages inflated={pages}  names={len(rows)}  unique={len(set(names))}")
    by_ext = {}
    for n in names:
        by_ext[n.rsplit(".", 1)[-1]] = by_ext.get(n.rsplit(".", 1)[-1], 0) + 1
    print("by ext:", dict(sorted(by_ext.items(), key=lambda kv: -kv[1])))
    for needle in ("malebody", "bodyupper", "bodylower", "player_zero", "jason", "story000"):
        hits = [r for r in rows if needle in r["name"].lower()]
        print(f"[{needle}] {len(hits)}")
        for r in hits[:10]:
            print("   0x%08X %s" % (r["off"], r["name"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
