"""Drive Substance 3D Painter through its own remote scripting port.

  python sp.py launch            start Painter through Steam with the port open, wait until it answers
  python sp.py run FILE.py       run a Python file inside Painter, print its output
  python sp.py eval "CODE"       run one line inside Painter
  python sp.py quit              close Painter (refuses if a project has unsaved changes)

Code runs inside Painter's interpreter. Assign `result` to return a value (JSON).
"""
import base64, http.client, json, os, subprocess, sys, time

PORT = 60041
APPID = "2718190"
STEAM = r"C:\Program Files (x86)\Steam\steam.exe"

WRAP = '''
import io as _io, json as _json, contextlib as _c, traceback as _t
_o = _io.StringIO(); _g = {"__name__": "__sp__", "result": None}
with _c.redirect_stdout(_o):
    try: exec(compile(%r, %r, "exec"), _g); _e = None
    except BaseException: _e = _t.format_exc()
_sp_reply = _json.dumps({"out": _o.getvalue(), "err": _e, "result": _g.get("result")}, default=str)
'''


def _post(lang, code, timeout):
    body = json.dumps({lang: base64.b64encode(code.encode()).decode()}).encode()
    c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=timeout)
    try:
        c.request("POST", "/run.json", body, {"Content-Type": "application/json", "Accept": "application/json"})
        return c.getresponse().read().decode("utf-8", "replace")
    finally:
        c.close()


def run(code, name="<remote>", timeout=600):
    r = _post("python", WRAP % (code, name), timeout)
    raw = _post("python", "_sp_reply", 30)
    try:
        d = json.loads(raw)
        d = json.loads(d) if isinstance(d, str) else d
    except ValueError:
        raise RuntimeError(f"unexpected reply: {r[:300]} | {raw[:300]}")
    if "err" not in d:
        raise RuntimeError(f"Painter error: {raw[:600]}")
    return d


def alive():
    try:
        return run("result = 1", timeout=5)["result"] == 1
    except Exception:
        return False


def launch(wait=180):
    if alive():
        return print("already running")
    if b"Painter.exe" in subprocess.run(["tasklist", "/FI", "IMAGENAME eq Adobe Substance 3D Painter.exe"], capture_output=True).stdout:
        sys.exit("Painter is open without the remote port. Close it, then launch again.")
    subprocess.Popen([STEAM, "-applaunch", APPID, "--enable-remote-scripting"])
    end = time.time() + wait
    while time.time() < end:
        time.sleep(3)
        if alive():
            return print("ready")
    sys.exit("Painter did not answer in time")


def show(d):
    if d["out"]: print(d["out"].rstrip())
    if d["result"] is not None: print(json.dumps(d["result"], indent=1))
    if d["err"]: sys.exit(d["err"])


if __name__ == "__main__":
    a = sys.argv[1:] or ["help"]
    if a[0] == "launch": launch()
    elif a[0] == "run": show(run(open(a[1], encoding="utf8").read(), os.path.basename(a[1])))
    elif a[0] == "eval": show(run(a[1]))
    elif a[0] == "quit":
        show(run("import substance_painter as s, substance_painter.project as p, substance_painter.application as a\n"
                 "from PySide6 import QtCore\n"
                 "if p.is_open() and p.needs_saving(): raise SystemExit('unsaved changes, not closing')\n"
                 "QtCore.QTimer.singleShot(500, a.close); result='closing'"))
    else: print(__doc__)
