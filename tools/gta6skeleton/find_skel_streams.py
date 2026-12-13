"""Locate RAGE9 skeleton blobs inside a retail *.rpf by content, without the (encrypted) TOC.

Strategy: every RSC8 page is an independent raw zlib stream. We regex-scan the archive for
zlib headers, inflate each candidate, and keep the ones whose payload holds the skeleton name
table (the NUL-separated ASCII bone-name block that always contains "SKEL_ROOT").

Usage:
    python -I find_skel_streams.py <packs.rpf> [--out candidates.json] [--min-names 64]
    python -I find_skel_streams.py <packs.rpf> --only 0x45449F70   # dump one candidate
"""
import argparse
import json
import mmap
import re
import sys
import zlib

ZLIB_HDR = re.compile(b"\x78[\x01\x5e\x9c\xda]")
# bone names are printable ASCII, so a NUL-terminated run of them is easy to delimit
NAME_RUN = re.compile(rb"(?:[A-Za-z0-9_ .]+?\x00){8,}")
BONE_FAMILIES = (b"SKEL_", b"BM_", b"MH_", b"FB_", b"PH_", b"OH_", b"HH_", b"RB_", b"SEC_")


def inflate_at(buf, pos, want=1 << 17):
    """Inflate the stream starting at buf[pos]. Returns bytes (may be partial) or None."""
    d = zlib.decompressobj()
    try:
        out = d.decompress(bytes(buf[pos:pos + want]), 1 << 20)
    except zlib.error:
        return None
    if not out:
        return None
    try:
        out += d.flush()
    except zlib.error:
        pass
    return out


def describe_names(blob, min_names):
    """Find the longest printable NUL-terminated name run inside blob."""
    best = None
    for m in NAME_RUN.finditer(blob):
        run = m.group(0)
        n = run.count(b"\x00")
        if n < min_names:
            continue
        if b"SKEL_ROOT" not in run:
            continue
        if best is None or len(run) > len(best[0]):
            best = (run, m.start(), n)
    return best


def name_offsets(run):
    """Offsets inside run where each NUL-terminated name starts."""
    offs, start = [], 0
    for i, b in enumerate(run):
        if b == 0:
            offs.append((start, run[start:i].decode("ascii", "replace")))
            start = i + 1
    return offs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("archive")
    ap.add_argument("--out", default="skel_candidates.json")
    ap.add_argument("--min-names", type=int, default=64)
    ap.add_argument("--only", default=None, help="dump one candidate offset, no scan")
    ap.add_argument("--limit", type=int, default=0, help="stop after N kept candidates")
    args = ap.parse_args()

    with open(args.archive, "rb") as f:
        size = f.seek(0, 2)
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        print("archive %s  %d bytes (%.2f GiB)" % (args.archive, size, size / 2**30))

        if args.only:
            pos = int(args.only, 0)
            blob = inflate_at(mm, pos)
            print("inflated", (len(blob) if blob else None))
            if blob:
                print(blob[:512].hex())
            return 0

        kept, tried, scanned = [], 0, 0
        for m in ZLIB_HDR.finditer(mm):
            pos = m.start()
            scanned += 1
            if scanned % 50000 == 0:
                print("  .. scanned %d candidates, kept %d, at 0x%08X"
                      % (scanned, len(kept), pos), flush=True)
            blob = inflate_at(mm, pos)
            if blob is None:
                continue
            tried += 1
            hit = describe_names(blob, args.min_names)
            if hit is None:
                continue
            run, run_off, n_names = hit
            names = name_offsets(run)
            fam = {k.decode(): sum(1 for _, nm in names if nm.startswith(k.decode()))
                   for k in BONE_FAMILIES}
            rec = {
                "offset": pos,
                "offset_hex": "0x%X" % pos,
                "inflated": len(blob),
                "names_offset_in_blob": run_off,
                "name_count": n_names,
                "families": fam,
                "first_names": [nm for _, nm in names[:6]],
                "blob_sha1": __import__("hashlib").sha1(blob).hexdigest(),
            }
            kept.append(rec)
            print("KEEP 0x%08X  inflated=%6d  names=%4d  fam=%s"
                  % (pos, len(blob), n_names, fam), flush=True)
            if args.limit and len(kept) >= args.limit:
                break
        mm.close()

    with open(args.out, "w", encoding="utf-8") as fh:
        json.dump(kept, fh, indent=1)
    print("\n%d candidate(s) with a bone-name table -> %s" % (len(kept), args.out))
    for r in kept:
        print("  0x%08X  %3d names  %s" % (r["offset"], r["name_count"], r["first_names"][:2]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
