#!/usr/bin/env python3
"""Release qualification records: write one from a mode-stress run, check one before publishing.

A GitHub release used to publish with nothing but CI behind it, which is how
1.0.0.89 (its Skirmish hook broke every Campaign Reimagined mission, #1276)
reached players through OpenShimSetup and install_linux.sh (#1311). The
release workflow now refuses to publish a v<a.b.c.d> tag unless the tagged
tree carries Docs/qualification/v<a.b.c.d>.json: a record of a passing
reverse_engineering/Run-BZRModeStress.ps1 run that loaded at least one CR
mission, made from the commit the tag points at (or from one that differs
from it only in documentation).

The record names the commit, not the DLL hash, as the identity the gate
checks: the tag build rebuilds the DLLs, and an MSVC link is not
byte-reproducible (PE timestamp, PDB GUID), so the tested DLL's hash is kept
in the record for the audit trail only.

  record  --report <run dir or mode_stress_report.json> [--report ...]
          --commit <sha> [--out <file>]
      Reads each run's mode_stress_report.json and plan.txt and writes the
      record (default Docs/qualification/v<version>.json, the version read from
      the run's [BUILD] line). Refuses a run whose verdict is not PASS.
  check   --ref-name <name> [--ref-type tag|branch] [--ref <git rev>]
      Exits 0 for a ref that is not a v* tag (nothing to publish) and for a
      tag whose record passes; 1 with every problem listed otherwise,
      including a v* tag that is neither v<a.b.c.d> nor a v<a.b.c.d>-test
      prerelease (release.yml publishes every v* tag).

Stdlib only.
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

FORMAT = 1
TAG_RE = re.compile(r"^v(\d+\.\d+\.\d+\.\d+)$")
# The test channel (#1310): release.yml publishes these as prereleases, which
# GitHub's releases/latest (OpenShimSetup --update, the install scripts) skips.
TEST_TAG_RE = re.compile(r"^v\d+\.\d+\.\d+\.\d+-test$")
# [BUILD] OpenShim version="2.2.301 + BZR Open Shim 1.0.0.92" module=...
BUILD_VERSION_RE = re.compile(r'version="[^"]*?(\d+\.\d+\.\d+\.\d+)"')
# Paths a commit may change after qualification without invalidating it:
# nothing here is compiled, embedded or shipped.
DOC_ONLY_RE = re.compile(r"^(Docs/.*|.*\.md)$")
CR_CAMPAIGN_PREFIX = "cr_"
ROOT = Path(__file__).resolve().parent.parent


def record_path(repo, version):
    return Path(repo) / "Docs" / "qualification" / f"v{version}.json"


def parse_plan(text):
    """The plan's steps with loops expanded, as Run-BZRModeStress.ps1 numbers them."""
    steps, loops = [], 1
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        tok = line.split()
        if tok[0] == "loop":
            loops = int(tok[1])
        # The runner stores these with arg "-" (display keeps its cycle count elsewhere).
        elif tok[0] in ("shell", "qsave", "qload", "display"):
            steps.append({"kind": tok[0], "arg": "-", "campaign": ""})
        else:
            campaign = tok[3] if tok[0] == "mission" and len(tok) > 3 else ""
            steps.append({"kind": tok[0], "arg": tok[1] if len(tok) > 1 else "", "campaign": campaign})
    return steps * loops


def build_version(shim_build):
    m = BUILD_VERSION_RE.search(shim_build or "")
    return m.group(1) if m else None


def load_run(path):
    path = Path(path)
    run_dir = path if path.is_dir() else path.parent
    report_file = path if path.is_file() else run_dir / "mode_stress_report.json"
    report = json.loads(report_file.read_text(encoding="utf-8-sig"))
    plan_file = run_dir / "plan.txt"
    plan = parse_plan(plan_file.read_text(encoding="utf-8-sig")) if plan_file.is_file() else None
    return report_file, report, plan


def make_run_entry(report_file, report, plan):
    errs = []
    if report.get("verdict") != "PASS":
        errs.append(f"{report_file}: verdict is {report.get('verdict')!r}, not PASS")
    steps = report.get("steps") or []
    if plan is None:
        errs.append(f"{report_file}: no plan.txt beside the report; the record needs each mission's campaign")
        plan = []
    elif len(plan) != len(steps):
        errs.append(f"{report_file}: plan.txt has {len(plan)} steps, the report {len(steps)}")
    entries = []
    for i, s in enumerate(steps):
        p = plan[i] if i < len(plan) else {}
        if p and (p["kind"] != s.get("kind") or p["arg"] != s.get("arg")):
            errs.append(f"{report_file}: step {i + 1} is {s.get('kind')} {s.get('arg')} in the report, "
                        f"{p['kind']} {p['arg']} in plan.txt")
        entries.append({"kind": s.get("kind"), "arg": s.get("arg"), "campaign": p.get("campaign", ""),
                        "status": s.get("status")})
    run = {
        "renderer": report.get("renderer"),
        "verdict": report.get("verdict"),
        "startedLocal": report.get("startedLocal"),
        "shimBuild": report.get("shimBuild"),
        "shimSha256": report.get("shimSha256"),
        "exeSha256": report.get("exeSha256"),
        "steps": entries,
    }
    return run, errs


def validate_record(rec, version):
    """Problems with a record's content for the given release version."""
    errs = []
    if rec.get("format") != FORMAT:
        errs.append(f"format is {rec.get('format')!r}, expected {FORMAT}")
    if rec.get("version") != version:
        errs.append(f"version is {rec.get('version')!r}, expected {version}")
    commit = rec.get("commit")
    if not isinstance(commit, str) or not re.fullmatch(r"[0-9a-f]{40}", commit):
        errs.append("commit must be the full 40-character SHA of the qualified commit")
    runs = rec.get("runs")
    if not isinstance(runs, list) or not runs:
        errs.append("runs is empty: no mode-stress run is recorded")
        return errs
    cr_loaded = False
    for n, run in enumerate(runs, 1):
        where = f"run {n} ({run.get('renderer')})"
        if run.get("verdict") != "PASS":
            errs.append(f"{where}: verdict is {run.get('verdict')!r}, not PASS")
        got = build_version(run.get("shimBuild"))
        if got != version:
            errs.append(f"{where}: the DLL that ran reports {got or 'no version'} ([BUILD] line {run.get('shimBuild')!r}), "
                        f"expected {version}")
        for s in run.get("steps") or []:
            if s.get("status") != "PASS":
                errs.append(f"{where}: step {s.get('kind')} {s.get('arg')} is {s.get('status')}")
            elif s.get("kind") == "mission" and str(s.get("campaign", "")).startswith(CR_CAMPAIGN_PREFIX):
                cr_loaded = True
    if not cr_loaded:
        errs.append("no run has a PASS mission step from a Campaign Reimagined campaign (cr_*)")
    return errs


def git(repo, *args):
    return subprocess.run(["git", "-C", str(repo), *args], capture_output=True, text=True)


def check_identity(repo, commit, ref):
    """The qualified commit must be the ref or an ancestor that differs from it only in documentation."""
    if git(repo, "cat-file", "-e", f"{commit}^{{commit}}").returncode != 0:
        return [f"qualified commit {commit} is not in this clone (fetch the full history)"]
    if git(repo, "merge-base", "--is-ancestor", commit, ref).returncode != 0:
        return [f"qualified commit {commit} is not an ancestor of {ref}"]
    diff = git(repo, "diff", "--name-only", "--no-renames", commit, ref)
    if diff.returncode != 0:
        return [f"git diff {commit} {ref} failed: {diff.stderr.strip()}"]
    changed = [p for p in diff.stdout.splitlines() if p and not DOC_ONLY_RE.match(p)]
    if changed:
        shown = ", ".join(changed[:10]) + (f" and {len(changed) - 10} more" if len(changed) > 10 else "")
        return [f"{ref} changes files the qualified build did not have: {shown}; qualify the new candidate"]
    return []


def cmd_check(a):
    m = TAG_RE.match(a.ref_name or "")
    if a.ref_type != "tag" or not (a.ref_name or "").startswith("v"):
        print(f"ref '{a.ref_name}' is not a v* tag; release.yml publishes nothing and needs no record")
        return 0
    if TEST_TAG_RE.match(a.ref_name):
        print(f"test-channel tag '{a.ref_name}' publishes a prerelease; no release qualification record is required")
        return 0
    if not m:
        # release.yml publishes every v* tag, so a malformed one must not slip past the gate.
        print(f"release qualification FAILED for {a.ref_name}:\n  a v* tag must be v<a.b.c.d> or v<a.b.c.d>-test; "
              f"release.yml would publish this one with no version check and no record")
        return 1
    version = m.group(1)
    path = record_path(a.repo, version)
    rel = path.relative_to(a.repo).as_posix()
    if not path.is_file():
        print(f"release qualification FAILED for {a.ref_name}:\n  {rel} is missing. Run "
              f"reverse_engineering/Run-BZRModeStress.ps1 on the candidate, then "
              f"scripts/check_release_qualification.py record (Docs/RELEASE_QUALIFICATION.md, "
              f"'Qualification record').")
        return 1
    try:
        rec = json.loads(path.read_text(encoding="utf-8-sig"))
    except ValueError as e:
        print(f"release qualification FAILED for {a.ref_name}:\n  {rel} is not valid JSON: {e}")
        return 1
    errs = validate_record(rec, version)
    if not any(e.startswith("commit ") for e in errs):
        errs += check_identity(a.repo, rec["commit"], a.ref)
    if errs:
        print(f"release qualification FAILED for {a.ref_name} ({rel}):")
        print("\n".join("  " + e for e in errs))
        return 1
    renderers = ", ".join(str(r.get("renderer")) for r in rec["runs"])
    print(f"release qualification OK for {a.ref_name}: commit {rec['commit']}, runs: {renderers}")
    return 0


def cmd_record(a):
    errs, runs = [], []
    for p in a.report:
        try:
            report_file, report, plan = load_run(p)
        except (OSError, ValueError) as e:
            errs.append(f"{p}: {e}")
            continue
        run, run_errs = make_run_entry(report_file, report, plan)
        errs += run_errs
        runs.append(run)
    versions = {build_version(r["shimBuild"]) for r in runs}
    if len(versions) != 1 or None in versions:
        errs.append(f"the runs report DLL versions {sorted(str(v) for v in versions)}; record one candidate at a time")
    commit = git(a.repo, "rev-parse", "--verify", f"{a.commit}^{{commit}}")
    if commit.returncode != 0:
        errs.append(f"--commit {a.commit} is not a commit in {a.repo}")
    if errs:
        print("qualification record NOT written:")
        print("\n".join("  " + e for e in errs))
        return 1
    version = versions.pop()
    rec = {"format": FORMAT, "version": version, "commit": commit.stdout.strip(), "runs": runs}
    problems = validate_record(rec, version)
    if problems:
        print("qualification record NOT written:")
        print("\n".join("  " + e for e in problems))
        return 1
    out = Path(a.out) if a.out else record_path(a.repo, version)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(rec, indent=2) + "\n", encoding="utf-8", newline="\n")
    print(f"wrote {out} (version {version}, commit {rec['commit']}); commit it before tagging v{version}")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--repo", type=Path, default=ROOT)
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check")
    c.add_argument("--ref-name", required=True)
    c.add_argument("--ref-type", default="tag")
    c.add_argument("--ref", default="HEAD")
    r = sub.add_parser("record")
    r.add_argument("--report", action="append", required=True)
    r.add_argument("--commit", required=True)
    r.add_argument("--out")
    a = ap.parse_args(argv)
    a.repo = a.repo.resolve()
    return cmd_check(a) if a.cmd == "check" else cmd_record(a)


if __name__ == "__main__":
    sys.exit(main())
