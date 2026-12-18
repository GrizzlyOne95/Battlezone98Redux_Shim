"""scripts/check_release_qualification.py: the record a v* tag needs before release.yml publishes it (#1311)."""
import contextlib
import importlib.util
import io
import json
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "check_release_qualification.py"
spec = importlib.util.spec_from_file_location("check_release_qualification", SCRIPT)
crq = importlib.util.module_from_spec(spec)
spec.loader.exec_module(crq)

PLAN = """# comment
shell 5
mission misn03cr.bzn 60 cr_campaign
ia multst01.bzn 60
loop 2
"""
BUILD = 'OpenShim version="2.2.301 + BZR Open Shim 1.0.0.93" module=C:\\Game\\plugins\\openshim.dll'


def report(verdict="PASS", build=BUILD, statuses=None, renderer="DX11"):
    steps = [("shell", "-"), ("mission", "misn03cr.bzn"), ("ia", "multst01.bzn")] * 2
    statuses = statuses or ["PASS"] * len(steps)
    return {"verdict": verdict, "renderer": renderer, "startedLocal": "2026-12-11 10:00:00",
            "shimBuild": build, "shimSha256": "AB" * 32, "exeSha256": "CD" * 32,
            "steps": [{"index": i + 1, "kind": k, "arg": a, "status": s}
                      for i, ((k, a), s) in enumerate(zip(steps, statuses))]}


class Repo:
    def __init__(self, root):
        self.root = Path(root)
        self.root.mkdir(parents=True)
        self.git("init", "-q", "-b", "main")
        (self.root / "src").mkdir()
        (self.root / "Docs").mkdir()
        self.write("src/a.cpp", "int a;\n")
        self.write("Docs/notes.md", "notes\n")
        self.commit("base")

    def git(self, *args):
        return subprocess.run(["git", "-C", str(self.root), "-c", "user.name=t", "-c", "user.email=t@example.invalid",
                               "-c", "commit.gpgsign=false",
                               *args], check=True, capture_output=True, text=True).stdout.strip()

    def write(self, rel, text):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")

    def commit(self, msg):
        self.git("add", "-A")
        self.git("commit", "-q", "-m", msg)
        return self.git("rev-parse", "HEAD")


def run(argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = crq.main(argv)
    return code, out.getvalue()


class ReleaseQualificationTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.repo = Repo(Path(self.tmp.name) / "repo")
        self.runs = Path(self.tmp.name) / "runs"

    def tearDown(self):
        self.tmp.cleanup()

    def run_dir(self, name, rep, plan=PLAN):
        d = self.runs / name
        d.mkdir(parents=True)
        (d / "mode_stress_report.json").write_text(json.dumps(rep), encoding="utf-8")
        if plan is not None:
            (d / "plan.txt").write_text(plan, encoding="utf-8")
        return d

    def record(self, *dirs, commit="HEAD"):
        args = ["--repo", str(self.repo.root), "record", "--commit", commit]
        for d in dirs:
            args += ["--report", str(d)]
        return run(args)

    def check(self, ref_name="v1.0.0.93", ref_type="tag"):
        return run(["--repo", str(self.repo.root), "check", "--ref-name", ref_name, "--ref-type", ref_type])

    def test_non_tag_refs_need_no_record(self):
        self.assertEqual(self.check("main", "branch")[0], 0)
        self.assertEqual(self.check("v1.0.0.93", "branch")[0], 0)
        self.assertEqual(self.check("cr-sync", "tag")[0], 0)

    def test_test_channel_tag_needs_no_record(self):
        code, out = self.check("v1.0.0.93-test")
        self.assertEqual(code, 0, out)
        self.assertIn("prerelease", out)

    def test_malformed_v_tag_is_refused(self):
        for tag in ("v1.0.0.93-rc1", "v1.0.93", "vnext", "v1.0.0.93-testing"):
            with self.subTest(tag=tag):
                code, out = self.check(tag)
                self.assertEqual(code, 1)
                self.assertIn("must be v<a.b.c.d>", out)

    def test_missing_record_blocks_the_tag(self):
        code, out = self.check()
        self.assertEqual(code, 1)
        self.assertIn("Docs/qualification/v1.0.0.93.json is missing", out)

    def test_recorded_pass_publishes_after_docs_only_commits(self):
        qualified = self.repo.git("rev-parse", "HEAD")
        code, out = self.record(self.run_dir("dx11", report()), self.run_dir("dx9", report(renderer="DX9")))
        self.assertEqual(code, 0, out)
        rec = json.loads((self.repo.root / "Docs/qualification/v1.0.0.93.json").read_text())
        self.assertEqual(rec["commit"], qualified)
        self.assertEqual(rec["version"], "1.0.0.93")
        self.assertEqual([r["renderer"] for r in rec["runs"]], ["DX11", "DX9"])
        self.assertEqual(rec["runs"][0]["steps"][1]["campaign"], "cr_campaign")
        self.assertEqual(rec["runs"][0]["shimSha256"], "AB" * 32)
        self.repo.write("Docs/STEAM_ROADMAP_BBCODE.txt", "roadmap\n")
        self.repo.write("README.md", "readme\n")
        self.repo.commit("record and docs")
        code, out = self.check()
        self.assertEqual(code, 0, out)

    def test_code_change_after_qualification_blocks_the_tag(self):
        self.assertEqual(self.record(self.run_dir("dx11", report()))[0], 0)
        self.repo.write("src/a.cpp", "int a = 1;\n")
        self.repo.commit("late fix")
        code, out = self.check()
        self.assertEqual(code, 1)
        self.assertIn("src/a.cpp", out)

    def test_record_from_another_branch_blocks_the_tag(self):
        self.repo.git("checkout", "-q", "-b", "side")
        self.repo.write("src/b.cpp", "int b;\n")
        side = self.repo.commit("side")
        self.repo.git("checkout", "-q", "main")
        self.assertEqual(self.record(self.run_dir("dx11", report()), commit=side)[0], 0)
        self.repo.commit("record")
        code, out = self.check()
        self.assertEqual(code, 1)
        self.assertIn("not an ancestor", out)

    def test_record_refuses_a_failed_run(self):
        code, out = self.record(self.run_dir("dx11", report(verdict="FAIL", statuses=["PASS", "FAIL-CRASH"] + ["PASS"] * 4)))
        self.assertEqual(code, 1)
        self.assertIn("not PASS", out)
        self.assertFalse((self.repo.root / "Docs/qualification").exists())

    def test_record_refuses_mixed_versions_and_a_missing_plan(self):
        other = BUILD.replace("1.0.0.93", "1.0.0.92")
        code, out = self.record(self.run_dir("a", report()), self.run_dir("b", report(build=other)))
        self.assertEqual(code, 1)
        self.assertIn("one candidate at a time", out)
        code, out = self.record(self.run_dir("c", report(), plan=None))
        self.assertEqual(code, 1)
        self.assertIn("no plan.txt", out)

    def test_record_without_a_cr_mission_is_refused(self):
        plan = PLAN.replace("cr_campaign", "")
        code, out = self.record(self.run_dir("dx11", report(), plan=plan))
        self.assertEqual(code, 1)
        self.assertIn("Campaign Reimagined", out)

    def test_hand_edited_record_is_checked(self):
        self.assertEqual(self.record(self.run_dir("dx11", report()))[0], 0)
        path = self.repo.root / "Docs/qualification/v1.0.0.93.json"
        rec = json.loads(path.read_text())
        rec["runs"][0]["steps"][1]["status"] = "FAIL-LOG"
        rec["runs"][0]["shimBuild"] = BUILD.replace("1.0.0.93", "1.0.0.92")
        path.write_text(json.dumps(rec))
        self.repo.commit("record")
        code, out = self.check()
        self.assertEqual(code, 1)
        self.assertIn("FAIL-LOG", out)
        self.assertIn("reports 1.0.0.92", out)

    def test_record_for_another_version_does_not_count(self):
        self.assertEqual(self.record(self.run_dir("dx11", report()))[0], 0)
        src = self.repo.root / "Docs/qualification/v1.0.0.93.json"
        src.rename(src.with_name("v1.0.0.94.json"))
        self.repo.commit("record")
        code, out = self.check("v1.0.0.94")
        self.assertEqual(code, 1)
        self.assertIn("expected 1.0.0.94", out)

    def test_plan_parsing_matches_the_runner(self):
        steps = crq.parse_plan(PLAN)
        self.assertEqual(len(steps), 6)
        self.assertEqual(steps[1], {"kind": "mission", "arg": "misn03cr.bzn", "campaign": "cr_campaign"})
        self.assertEqual(steps[2]["campaign"], "")
        self.assertEqual(crq.parse_plan("display 2\n")[0], {"kind": "display", "arg": "-", "campaign": ""})
        default = (SCRIPT.parents[1] / "reverse_engineering" / "mode_stress_default.plan").read_text()
        self.assertTrue(any(s["campaign"].startswith("cr_") for s in crq.parse_plan(default)),
                        "the default plan must load a CR mission, or no record it makes can pass")


if __name__ == "__main__":
    unittest.main()
