#!/usr/bin/env python3
"""
Unified Promotion Triage Bundle Generator for VISE (Pass 1 + Pass 2 + Pass 3).

Pure Python 3.11+ stdlib tool (zero external dependencies) that:
  1. Loads Pass 1, Pass 2, and Pass 3 binary-proven unnamed native discovery catalogs:
       - docs/re-deep/discovered-unnamed-natives.json
       - docs/re-deep/discovered-unnamed-natives-pass2.json
       - docs/re-deep/discovered-unnamed-natives-pass3.json
  2. Asserts ZERO hash duplicates across all three passes.
  3. Cross-checks every discovered native against:
       - profiles/natives.1.0.2.1.json (verifies hash presence and exact RVA match)
       - docs/ragetools-pr-patches.json (attaches ABI patch severity, crash hazards,
         verified x64 signature, and shared-impl alias peers)
  4. Emits a deterministic, namespace-grouped promotion triage bundle ready for
     upstream vi-natives review:
       - docs/re-deep/promotion-candidates-v0.3.json
       - docs/re-deep/promotion-candidates-v0.3.md

Usage:
  python scripts/promote-discovered-natives.py
  python scripts/promote-discovered-natives.py --check
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
from collections import Counter, defaultdict
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parent.parent
PASS1_PATH = REPO_ROOT / "docs" / "re-deep" / "discovered-unnamed-natives.json"
PASS2_PATH = REPO_ROOT / "docs" / "re-deep" / "discovered-unnamed-natives-pass2.json"
PASS3_PATH = REPO_ROOT / "docs" / "re-deep" / "discovered-unnamed-natives-pass3.json"
PROFILES_PATH = REPO_ROOT / "profiles" / "natives.1.0.2.1.json"
PATCHES_PATH = REPO_ROOT / "docs" / "ragetools-pr-patches.json"
OUT_JSON_PATH = REPO_ROOT / "docs" / "re-deep" / "promotion-candidates-v0.3.json"
OUT_MD_PATH = REPO_ROOT / "docs" / "re-deep" / "promotion-candidates-v0.3.md"

CRASH_HAZARD_CATEGORIES = {
    "multi_cell_struct_return",
    "out_ptr_or_split_handle_mismatch",
    "unzeroed_partial_return",
}


def norm_hex(val: str) -> str:
    if not isinstance(val, str):
        raise ValueError(f"Expected hex string, got {type(val).__name__}")
    s = val.strip()
    has_prefix = s.lower().startswith("0x")
    digits = s[2:] if has_prefix else s
    if not digits or any(ch not in "0123456789abcdefABCDEF" for ch in digits):
        raise ValueError(f"Invalid hex value: {val!r}")
    return ("0x" + digits.upper()) if has_prefix else digits.upper()


def esc_md(text: Any) -> str:
    if text is None:
        return ""
    return str(text).replace("|", "\\|").replace("\n", " ").replace("\r", "")


def _write_text_atomic(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(content)
        os.replace(tmp_path, path)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def classify_tier(entry: dict[str, Any]) -> str:
    if entry.get("verification_status") == "contradicts_low_guess":
        return "TIER_1_CONTRADICTION_FIX"
    if entry.get("confidence") == "HIGH":
        return "TIER_2_HIGH_CONFIDENCE_PROMOTE"
    return "TIER_3_MEDIUM_CONFIDENCE_REVIEW"


def build_promotion_bundle(
    pass1_path: Path = PASS1_PATH,
    pass2_path: Path = PASS2_PATH,
    pass3_path: Path = PASS3_PATH,
    profiles_path: Path = PROFILES_PATH,
    patches_path: Path = PATCHES_PATH,
) -> tuple[dict[str, Any], str]:
    for label, p in (
        ("Pass 1 discoveries", pass1_path),
        ("Pass 2 discoveries", pass2_path),
        ("Pass 3 discoveries", pass3_path),
        ("1.0.2.1 native profile", profiles_path),
        ("ragetools ABI patches", patches_path),
    ):
        if not p.is_file():
            raise FileNotFoundError(f"Missing required input ({label}): {p}")

    p1_doc = json.loads(pass1_path.read_text(encoding="utf-8"))
    p2_doc = json.loads(pass2_path.read_text(encoding="utf-8"))
    p3_doc = json.loads(pass3_path.read_text(encoding="utf-8"))
    prof_doc = json.loads(profiles_path.read_text(encoding="utf-8"))
    patches_doc = json.loads(patches_path.read_text(encoding="utf-8"))

    profile_by_hash: dict[str, dict[str, Any]] = {}
    for n in prof_doc.get("natives", []):
        profile_by_hash[norm_hex(n["hash"])] = n

    patch_by_hash: dict[str, dict[str, Any]] = {}
    for entry in patches_doc.get("patches", []):
        patch_by_hash[norm_hex(entry["hash"])] = entry

    baseline_by_hash: dict[str, dict[str, Any]] = {}
    for entry in patches_doc.get("baseline_signature_differs_confirmations", []):
        baseline_by_hash[norm_hex(entry["hash"])] = entry

    alias_by_hash: dict[str, list[str]] = {}
    for group in patches_doc.get("impl_aliases", []):
        members = group.get("natives", [])
        norm_members = [
            (norm_hex(m["hash"]), f"{m['namespace']}::{m['name']}")
            for m in members
        ]
        for h, _own in norm_members:
            peers = alias_by_hash.setdefault(h, [])
            for other_h, other_name in norm_members:
                if other_h != h and other_name not in peers:
                    peers.append(other_name)

    seen_hashes: dict[str, int] = {}
    candidates: list[dict[str, Any]] = []
    pass_counts: Counter[int] = Counter()
    tier_counts: Counter[str] = Counter()
    conf_counts: Counter[str] = Counter()
    channel_counts: Counter[str] = Counter()
    abi_patched_count = 0
    crash_hazard_count = 0

    for pass_num, doc in ((1, p1_doc), (2, p2_doc), (3, p3_doc)):
        for d in doc.get("discoveries", []):
            h = norm_hex(d["hash"])
            if h in seen_hashes:
                raise ValueError(
                    f"Duplicate hash {h} detected across Pass {seen_hashes[h]} and Pass {pass_num}"
                )
            seen_hashes[h] = pass_num

            prof = profile_by_hash.get(h)
            if prof is None:
                raise ValueError(f"Discovered hash {h} (Pass {pass_num}) not found in {profiles_path}")

            prof_rva = norm_hex(prof["rva"])
            disc_rva = norm_hex(d["rva"])
            if int(prof_rva, 16) != int(disc_rva, 16):
                raise ValueError(
                    f"RVA mismatch for {h}: profile has {prof_rva}, Pass {pass_num} has {disc_rva}"
                )

            ns = d["namespace"]
            tier = classify_tier(d)
            conf = d["confidence"]
            pass_counts[pass_num] += 1
            tier_counts[tier] += 1
            conf_counts[conf] += 1
            for ch in d.get("proof_channels", []):
                channel_counts[ch] += 1

            patch = patch_by_hash.get(h)
            baseline = baseline_by_hash.get(h)
            alias_peers = alias_by_hash.get(h, [])

            abi_info: dict[str, Any] = {
                "has_ragetools_patch": patch is not None,
                "has_baseline_confirmation": baseline is not None,
                "is_crash_hazard": False,
                "is_noop_stub": False,
            }
            if patch is not None:
                abi_patched_count += 1
                sev = patch.get("severity", "")
                cats = patch.get("categories", [])
                is_hazard = sev == "critical_crash_hazard" or bool(set(cats) & CRASH_HAZARD_CATEGORIES)
                is_noop = "noop_or_const_stub" in cats
                if is_hazard:
                    crash_hazard_count += 1
                abi_info.update(
                    {
                        "severity": sev,
                        "categories": cats,
                        "is_crash_hazard": is_hazard,
                        "is_noop_stub": is_noop,
                        "upstream_sig": patch.get("upstream_sig", ""),
                        "verified_x64_sig": patch.get("verified_x64_sig", ""),
                    }
                )
            elif baseline is not None:
                abi_info.update(
                    {
                        "upstream_sig": baseline.get("upstream_sig", ""),
                        "verified_x64_sig": baseline.get("verified_x64_sig", ""),
                    }
                )
            if alias_peers:
                abi_info["impl_alias_peers"] = alias_peers

            candidates.append(
                {
                    "hash": h,
                    "rva": disc_rva,
                    "impl_rva": norm_hex(d["impl_rva"]),
                    "namespace": ns,
                    "pass": pass_num,
                    "promotion_tier": tier,
                    "confidence": conf,
                    "verification_status": d.get("verification_status", "binary_confirmed"),
                    "profile_name": prof["name"],
                    "original_handlers_name": d.get("original_handlers_name", f"_{h}"),
                    "prior_vi_name": d.get("prior_vi_name", prof["name"]),
                    "prior_vi_confidence": d.get("prior_vi_confidence", ""),
                    "proposed_name": d["proposed_name"],
                    "proof_channels": d.get("proof_channels", []),
                    "arg_cells": int(d.get("arg_cells", 0)),
                    "return_cells": int(d.get("return_cells", 0)),
                    "abi_sig": d.get("abi_sig", ""),
                    "ragetools_abi": abi_info,
                    "matched_anchors": d.get("matched_anchors", []),
                    "evidence_strings": d.get("evidence_strings", []),
                    "ecs_components": d.get("ecs_components", []),
                    "notes": d.get("notes", ""),
                }
            )

    tier_order = {
        "TIER_1_CONTRADICTION_FIX": 0,
        "TIER_2_HIGH_CONFIDENCE_PROMOTE": 1,
        "TIER_3_MEDIUM_CONFIDENCE_REVIEW": 2,
    }
    candidates.sort(
        key=lambda c: (
            c["namespace"],
            tier_order[c["promotion_tier"]],
            c["pass"],
            c["rva"],
            c["hash"],
        )
    )

    by_namespace_stats: dict[str, dict[str, int]] = {}
    by_ns_entries: dict[str, list[dict[str, Any]]] = defaultdict(list)
    for c in candidates:
        by_ns_entries[c["namespace"]].append(c)

    for ns in sorted(by_ns_entries.keys()):
        items = by_ns_entries[ns]
        by_namespace_stats[ns] = {
            "total": len(items),
            "pass1": sum(1 for x in items if x["pass"] == 1),
            "pass2": sum(1 for x in items if x["pass"] == 2),
            "pass3": sum(1 for x in items if x["pass"] == 3),
            "tier1_contradictions": sum(1 for x in items if x["promotion_tier"] == "TIER_1_CONTRADICTION_FIX"),
            "tier2_high": sum(1 for x in items if x["promotion_tier"] == "TIER_2_HIGH_CONFIDENCE_PROMOTE"),
            "tier3_medium": sum(1 for x in items if x["promotion_tier"] == "TIER_3_MEDIUM_CONFIDENCE_REVIEW"),
            "abi_patched": sum(1 for x in items if x["ragetools_abi"]["has_ragetools_patch"]),
        }

    payload: dict[str, Any] = {
        "schema": "vise.promotion_candidates.v1",
        "bundle_version": "0.3",
        "build": "1.0.2.1",
        "binary": "game_scarlett_master.exe",
        "generated_by": "scripts/promote-discovered-natives.py",
        "sources": {
            "pass1": "docs/re-deep/discovered-unnamed-natives.json",
            "pass2": "docs/re-deep/discovered-unnamed-natives-pass2.json",
            "pass3": "docs/re-deep/discovered-unnamed-natives-pass3.json",
            "profile": "profiles/natives.1.0.2.1.json",
            "ragetools_patches": "docs/ragetools-pr-patches.json",
        },
        "summary": {
            "total_candidates": len(candidates),
            "unique_hashes_verified": len(seen_hashes),
            "duplicate_hashes": 0,
            "namespaces_covered": len(by_ns_entries),
            "by_pass": {
                "pass1": pass_counts[1],
                "pass2": pass_counts[2],
                "pass3": pass_counts[3],
            },
            "by_tier": {
                "TIER_1_CONTRADICTION_FIX": tier_counts["TIER_1_CONTRADICTION_FIX"],
                "TIER_2_HIGH_CONFIDENCE_PROMOTE": tier_counts["TIER_2_HIGH_CONFIDENCE_PROMOTE"],
                "TIER_3_MEDIUM_CONFIDENCE_REVIEW": tier_counts["TIER_3_MEDIUM_CONFIDENCE_REVIEW"],
            },
            "by_confidence": {
                "HIGH": conf_counts["HIGH"],
                "MEDIUM": conf_counts["MEDIUM"],
                **{
                    k: conf_counts[k]
                    for k in sorted(conf_counts)
                    if k not in ("HIGH", "MEDIUM")
                },
            },
            "ragetools_abi_patched_overlap": abi_patched_count,
            "ragetools_crash_hazard_overlap": crash_hazard_count,
            "proof_channel_hits": dict(sorted(channel_counts.items())),
            "by_namespace": by_namespace_stats,
        },
        "candidates": candidates,
    }

    md_text = render_markdown(payload, by_ns_entries)
    return payload, md_text


def render_markdown(
    payload: dict[str, Any],
    by_ns_entries: dict[str, list[dict[str, Any]]],
) -> str:
    s = payload["summary"]
    lines: list[str] = []
    lines.append("# VISE v0.3 — Unified `vi-natives` Promotion Triage Bundle (1.0.2.1)")
    lines.append("")
    lines.append(
        "Reproducible upstream promotion triage bundle merging all binary-proven unnamed (`_0x...`) "
        "GTA VI Xbox Series `1.0.2.1` (`game_scarlett_master.exe`) native discoveries across "
        "**Pass 1 + Pass 2 + Pass 3**, cross-checked against [`profiles/natives.1.0.2.1.json`](../../profiles/natives.1.0.2.1.json) "
        "and [`docs/ragetools-pr-patches.json`](../ragetools-pr-patches.json)."
    )
    lines.append("")
    lines.append(
        "> **Reproducibility:** Generated deterministically by [`scripts/promote-discovered-natives.py`](../../scripts/promote-discovered-natives.py) "
        "(verify with `python scripts/promote-discovered-natives.py --check`). Zero hash duplicates asserted across all three passes."
    )
    lines.append("")
    lines.append("## Executive Summary")
    lines.append("")
    lines.append(f"- **Total promotion candidates:** **{s['total_candidates']:,}** unique binary-proven natives across **{s['namespaces_covered']}** namespaces")
    lines.append(
        f"- **Pass breakdown:** Pass 1 = **{s['by_pass']['pass1']}** · "
        f"Pass 2 = **{s['by_pass']['pass2']}** · "
        f"Pass 3 = **{s['by_pass']['pass3']}** (duplicate hashes: **0**)"
    )
    lines.append(
        f"- **Promotion tiers:** "
        f"`TIER_1_CONTRADICTION_FIX` = **{s['by_tier']['TIER_1_CONTRADICTION_FIX']}** · "
        f"`TIER_2_HIGH_CONFIDENCE_PROMOTE` = **{s['by_tier']['TIER_2_HIGH_CONFIDENCE_PROMOTE']}** · "
        f"`TIER_3_MEDIUM_CONFIDENCE_REVIEW` = **{s['by_tier']['TIER_3_MEDIUM_CONFIDENCE_REVIEW']}**"
    )
    lines.append(
        f"- **Cross-check with `ragetools-pr-patches.json`:** "
        f"**{s['ragetools_abi_patched_overlap']}** candidates also carry verified x64 ABI diff patches "
        f"(**{s['ragetools_crash_hazard_overlap']}** flagged as crash hazards)"
    )
    lines.append("- **Machine-readable bundle:** [`docs/re-deep/promotion-candidates-v0.3.json`](promotion-candidates-v0.3.json)")
    lines.append("")

    # Highlight Tier 1 contradictions first
    tier1 = [c for c in payload["candidates"] if c["promotion_tier"] == "TIER_1_CONTRADICTION_FIX"]
    if tier1:
        lines.append("## Priority 1 — Binary Contradictions Refuting Upstream Guesses")
        lines.append("")
        lines.append("| Pass | Namespace | Hash | RVA | Prior Upstream Guess | Binary-Proven Replacement | Proof | Evidence |")
        lines.append("| :---: | :--- | :--- | :--- | :--- | :--- | :--- | :--- |")
        for c in tier1:
            proof = ", ".join(f"`{ch}`" for ch in c["proof_channels"])
            lines.append(
                f"| P{c['pass']} | `{c['namespace']}` | `{c['hash']}` | `{c['rva']}` | "
                f"`{c['prior_vi_name']}` ({c['prior_vi_confidence']}) | `{c['proposed_name']}` | "
                f"{proof} | {esc_md(c['notes'])} |"
            )
        lines.append("")

    lines.append("## Coverage by Namespace")
    lines.append("")
    lines.append("| Namespace | Total | P1 | P2 | P3 | Tier 1 (Fix) | Tier 2 (`HIGH`) | Tier 3 (`MEDIUM`) | ABI Patched |")
    lines.append("| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |")
    for ns, st in s["by_namespace"].items():
        lines.append(
            f"| [`{ns}`](#{ns.lower()}) | **{st['total']}** | {st['pass1']} | {st['pass2']} | {st['pass3']} | "
            f"{st['tier1_contradictions']} | **{st['tier2_high']}** | {st['tier3_medium']} | {st['abi_patched']} |"
        )
    lines.append("")

    for ns in sorted(by_ns_entries.keys()):
        items = by_ns_entries[ns]
        st = s["by_namespace"][ns]
        lines.append(f"## {ns}")
        lines.append("")
        lines.append(
            f"**{st['total']} promotion candidates** "
            f"(P1: {st['pass1']}, P2: {st['pass2']}, P3: {st['pass3']} | "
            f"Tier 1: {st['tier1_contradictions']}, Tier 2 HIGH: {st['tier2_high']}, Tier 3 MEDIUM: {st['tier3_medium']})."
        )
        lines.append("")
        lines.append("| Tier | Pass | Hash | RVA | Proposed Name | ABI (`args->ret`) | Patches | Proof | Evidence |")
        lines.append("| :--- | :---: | :--- | :--- | :--- | :--- | :--- | :--- | :--- |")
        for c in items:
            t_short = (
                "T1-FIX"
                if c["promotion_tier"] == "TIER_1_CONTRADICTION_FIX"
                else ("T2-HIGH" if c["promotion_tier"] == "TIER_2_HIGH_CONFIDENCE_PROMOTE" else "T3-MED")
            )
            abi = f"`{c['abi_sig']}`" if c["abi_sig"] else f"`{c['arg_cells']}->{c['return_cells']}`"
            r_abi = c["ragetools_abi"]
            if r_abi["has_ragetools_patch"]:
                p_badge = "HAZARD" if r_abi["is_crash_hazard"] else ("NOOP" if r_abi["is_noop_stub"] else r_abi.get("severity", "PATCH"))
            elif r_abi["has_baseline_confirmation"]:
                p_badge = "BASELINE"
            else:
                p_badge = "-"
            proof = ", ".join(f"`{ch}`" for ch in c["proof_channels"])
            lines.append(
                f"| **{t_short}** | P{c['pass']} | `{c['hash']}` | `{c['rva']}` | "
                f"`{c['proposed_name']}` | {abi} | `{p_badge}` | {proof} | {esc_md(c['notes'])} |"
            )
        lines.append("")

    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build or validate the unified Pass 1+2+3 promotion triage bundle for vi-natives."
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify that docs/re-deep/promotion-candidates-v0.3.{json,md} match deterministic output without writing.",
    )
    parser.add_argument("--pass1", type=Path, default=PASS1_PATH, help="Path to Pass 1 discoveries JSON")
    parser.add_argument("--pass2", type=Path, default=PASS2_PATH, help="Path to Pass 2 discoveries JSON")
    parser.add_argument("--pass3", type=Path, default=PASS3_PATH, help="Path to Pass 3 discoveries JSON")
    parser.add_argument("--profiles", type=Path, default=PROFILES_PATH, help="Path to 1.0.2.1 natives profile JSON")
    parser.add_argument("--patches", type=Path, default=PATCHES_PATH, help="Path to ragetools ABI patches JSON")
    parser.add_argument("--out-json", type=Path, default=OUT_JSON_PATH, help="Output promotion bundle JSON path")
    parser.add_argument("--out-md", type=Path, default=OUT_MD_PATH, help="Output promotion bundle Markdown path")
    args = parser.parse_args(argv)

    payload, md_text = build_promotion_bundle(
        pass1_path=args.pass1,
        pass2_path=args.pass2,
        pass3_path=args.pass3,
        profiles_path=args.profiles,
        patches_path=args.patches,
    )
    json_text = json.dumps(payload, indent=2) + "\n"
    s = payload["summary"]

    if args.check:
        errors: list[str] = []
        if not args.out_json.is_file():
            errors.append(f"Missing {args.out_json}")
        elif args.out_json.read_text(encoding="utf-8") != json_text:
            errors.append(f"Drift detected in {args.out_json} — run `python scripts/promote-discovered-natives.py`")

        if not args.out_md.is_file():
            errors.append(f"Missing {args.out_md}")
        elif args.out_md.read_text(encoding="utf-8") != md_text:
            errors.append(f"Drift detected in {args.out_md} — run `python scripts/promote-discovered-natives.py`")

        if errors:
            for err in errors:
                print(f"ERROR: {err}", file=sys.stderr)
            return 1

        print(
            f"OK: promotion-candidates-v0.3 verified "
            f"(total={s['total_candidates']}, P1={s['by_pass']['pass1']}, P2={s['by_pass']['pass2']}, "
            f"P3={s['by_pass']['pass3']}, T1={s['by_tier']['TIER_1_CONTRADICTION_FIX']}, "
            f"T2={s['by_tier']['TIER_2_HIGH_CONFIDENCE_PROMOTE']}, "
            f"T3={s['by_tier']['TIER_3_MEDIUM_CONFIDENCE_REVIEW']}, duplicates=0)"
        )
        return 0

    _write_text_atomic(args.out_json, json_text)
    _write_text_atomic(args.out_md, md_text)
    print(
        f"Wrote {args.out_json} ({args.out_json.stat().st_size:,} B) and "
        f"{args.out_md} ({args.out_md.stat().st_size:,} B) — "
        f"{s['total_candidates']} unique candidates across {s['namespaces_covered']} namespaces "
        f"(P1={s['by_pass']['pass1']}, P2={s['by_pass']['pass2']}, P3={s['by_pass']['pass3']})."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
