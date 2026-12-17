#!/usr/bin/env python3
"""Lint Docs/STRESS_COVERAGE.md against Docs/ACTIVE_PATCHES.md and scripts/patches.json.

Every ACTIVE_PATCHES row and every patches.json `patches[]` name needs a manifest
row declaring its release-stress coverage. Stdlib only.
Usage: check_stress_coverage.py [--repo ROOT] [--manifest FILE]
"""
import argparse
import json
import re
import sys
from pathlib import Path

KINDS = {"assert": {"api-check", "flame-check", "patch-status", "ui-click"}, "smoke": {"mission", "ia", "mp_host", "shell", "qsave", "qload", "display"},
         "features": {"mission", "ia", "mp_host", "shell", "qsave", "qload", "ui", "luacheck"}}
ACTIVE_HDR = "## ACTIVE_PATCHES rows"
JSON_HDR = "## patches.json patches"


def active_keys(path):
    keys = []
    # Only the first table: a later table must not add its rows as patch keys.
    for line in path.read_text(encoding="utf8").splitlines():
        if not line.startswith("|"):
            if keys:
                break
            continue
        if re.match(r"\|\s*(-+|Patch)\s*\|", line):
            continue
        cell = line.split("|")[1].strip()
        keys.append(cell.split(" (")[0].strip())
    return keys


def manifest_rows(path):
    sections, cur = {ACTIVE_HDR: [], JSON_HDR: []}, None
    for n, line in enumerate(path.read_text(encoding="utf8").splitlines(), 1):
        if line.startswith("## "):
            cur = line.strip() if line.strip() in sections else None
        elif cur and line.startswith("|") and not line.startswith("| ---") and not line.startswith("| Key |"):
            cells = [c.strip() for c in line.strip().strip("|").split("|")]
            sections[cur].append((n, cells[0], cells[1] if len(cells) > 1 else ""))
    return sections


def main():
    ap = argparse.ArgumentParser()
    root = Path(__file__).resolve().parent.parent
    ap.add_argument("--repo", type=Path, default=root)
    ap.add_argument("--manifest", type=Path)
    a = ap.parse_args()
    repo = a.repo
    manifest = a.manifest or repo / "Docs" / "STRESS_COVERAGE.md"
    rq = (repo / "Docs" / "RELEASE_QUALIFICATION.md").read_text(encoding="utf8")
    sections_rq = {m.group(1).strip() for m in re.finditer(r"^#{2,4} (.+)$", rq, re.M)}
    expected = {
        ACTIVE_HDR: active_keys(repo / "Docs" / "ACTIVE_PATCHES.md"),
        JSON_HDR: [p["name"] for p in json.loads((repo / "scripts" / "patches.json").read_text(encoding="utf8"))["patches"]],
    }
    source = {ACTIVE_HDR: "Docs/ACTIVE_PATCHES.md", JSON_HDR: "scripts/patches.json"}
    rows = manifest_rows(manifest)
    errs = []
    for hdr, keys in expected.items():
        if not keys:
            errs.append(f"read no entries from {source[hdr]}; was its table format changed?")
        for key in sorted({k for k in keys if keys.count(k) > 1}):
            errs.append(f"{source[hdr]}: two entries share the key '{key}'; reword one so the text before ' (' differs")
        have = {}
        for n, key, cov in rows[hdr]:
            if key in have:
                errs.append(f"{manifest.name}:{n}: duplicate row for '{key}'")
            have[key] = cov
            if key not in keys:
                errs.append(f"{manifest.name}:{n}: stale row '{key}' is no longer in {source[hdr]}; remove it from '{hdr}'")
            m = re.fullmatch(r"(assert|smoke|features|manual|none):(.*)", cov)
            if not m:
                errs.append(f"{manifest.name}:{n}: '{key}' coverage '{cov}' must be assert:<check>, smoke:<plan step kind>, features:<plan step kind>, manual:<RELEASE_QUALIFICATION section> or none:<reason>")
            elif m.group(1) in KINDS and m.group(2) not in KINDS[m.group(1)]:
                errs.append(f"{manifest.name}:{n}: '{key}' unknown {m.group(1)} kind '{m.group(2)}' (allowed: {', '.join(sorted(KINDS[m.group(1)]))})")
            elif m.group(1) == "manual" and m.group(2).strip() not in sections_rq:
                errs.append(f"{manifest.name}:{n}: '{key}' manual section '{m.group(2)}' is not a heading in Docs/RELEASE_QUALIFICATION.md")
            elif m.group(1) == "none" and not m.group(2).strip():
                errs.append(f"{manifest.name}:{n}: '{key}' uses none: without a reason")
        for key in keys:
            if key not in have:
                errs.append(f"add a row to {manifest.name} under '{hdr}' for '{key}' (source: {source[hdr]})")
    if errs:
        print("stress coverage manifest check FAILED:")
        print("\n".join("  " + e for e in errs))
        return 1
    print(f"stress coverage manifest OK ({sum(len(v) for v in expected.values())} entries)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
