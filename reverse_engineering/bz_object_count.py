"""Count a running Battlezone 98 Redux's live objects per team and slot category.

Usage (Windows, game running):
    python reverse_engineering/bz_object_count.py [pid]

Prints, per team, each slot category (offense 5-14 ... gun tower 80-89) with
its live count against the stock slot limit, how many of those hold a team
slot and how many are slotless (teamSlot -1), and the ODFs. Use it to check
[Gameplay] ExtendedUnitCap / ExtendedBuildingCap and the Alt page swap.

Adapted from OpenShim-Extended (psycho37089/OpenShim-Extended,
scripts/bz_object_count.py). The arena base comes from scripts/patches.json
(GameObject::Arena fallback, exact GOG 2.2.301), not a literal here.
Read only: the script never writes to the process.

GameObject layout (GOG 2.2.301):
  +0x000 vtable   (inside battlezone98redux.exe while live)
  +0x0F8 class    -> +0x30 ODF name, +0x13C / +0x140 slot range
  +0x15C sequence (non-zero while live)
  +0x174 team number
  +0x178 teamSlot (-1 = no team slot)
"""
import ctypes
import ctypes.wintypes as wt
import json
import subprocess
import sys
from collections import Counter
from pathlib import Path

SLOT_STRIDE = 0x400
SLOT_COUNT = 4096
OFF_CLASS = 0xF8
OFF_SEQ = 0x15C
OFF_TEAM = 0x174
OFF_TEAM_SLOT = 0x178

CATS = [
    ("offense", 5, 14), ("defense", 15, 24), ("utility", 25, 34),
    ("power", 45, 54), ("comm", 55, 59), ("repair", 60, 64), ("supply", 65, 69),
    ("silo", 70, 74), ("barracks", 75, 79), ("gtower", 80, 89),
]


def arena_base():
    rows = json.loads((Path(__file__).resolve().parent.parent / "scripts" / "patches.json").read_text("utf-8"))
    for group in rows.values():
        if not isinstance(group, list):
            continue
        for row in group:
            if isinstance(row, dict) and row.get("name") == "GameObject::Arena":
                return int(row["fallback"], 16)
    sys.exit("GameObject::Arena not found in scripts/patches.json")


def find_pid():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq battlezone98redux.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split(",")]
        if len(parts) > 1 and parts[0].lower().startswith("battlezone98redux"):
            return int(parts[1])
    return None


def main(pid):
    k32 = ctypes.WinDLL("kernel32.dll", use_last_error=True)
    psapi = ctypes.WinDLL("psapi.dll", use_last_error=True)
    k32.OpenProcess.restype = wt.HANDLE
    k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
    k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                      ctypes.POINTER(ctypes.c_size_t)]
    k32.ReadProcessMemory.restype = wt.BOOL
    psapi.EnumProcessModules.argtypes = [wt.HANDLE, ctypes.POINTER(wt.HMODULE), wt.DWORD, ctypes.POINTER(wt.DWORD)]
    psapi.GetModuleBaseNameW.argtypes = [wt.HANDLE, wt.HMODULE, wt.LPWSTR, wt.DWORD]

    h = k32.OpenProcess(0x0400 | 0x0010, False, pid)  # QUERY_INFORMATION | VM_READ
    if not h:
        print("OpenProcess failed", ctypes.get_last_error())
        return 1

    def rd(addr, n):
        buf = (ctypes.c_ubyte * n)()
        got = ctypes.c_size_t()
        if not k32.ReadProcessMemory(h, ctypes.c_void_p(addr), buf, n, ctypes.byref(got)) or got.value != n:
            return None
        return bytes(buf)

    mods = (wt.HMODULE * 1024)()
    need = wt.DWORD()
    psapi.EnumProcessModules(h, mods, ctypes.sizeof(mods), ctypes.byref(need))
    exe_base = 0
    for i in range(need.value // ctypes.sizeof(wt.HMODULE)):
        name = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(h, mods[i], name, 260)
        if name.value.lower() == "battlezone98redux.exe":
            exe_base = mods[i] or 0
            break
    header = rd(exe_base, 0x400) if exe_base else None
    if header is None:
        print("cannot read the game's PE header")
        return 1
    e_lfanew = int.from_bytes(header[0x3C:0x40], "little")
    image_size = int.from_bytes(header[e_lfanew + 0x50:e_lfanew + 0x54], "little")

    arena = arena_base()
    counts = Counter()  # (team, cat, odf, slotted) -> n
    for i in range(SLOT_COUNT):
        head = rd(arena + i * SLOT_STRIDE, 0x180)
        if head is None:
            continue
        vtable = int.from_bytes(head[0:4], "little")
        if not exe_base <= vtable < exe_base + image_size:
            continue
        if int.from_bytes(head[OFF_SEQ:OFF_SEQ + 4], "little") == 0:
            continue
        cls = int.from_bytes(head[OFF_CLASS:OFF_CLASS + 4], "little")
        if cls == 0:
            continue
        team = int.from_bytes(head[OFF_TEAM:OFF_TEAM + 4], "little", signed=True)
        slot = int.from_bytes(head[OFF_TEAM_SLOT:OFF_TEAM_SLOT + 4], "little", signed=True)
        rng = rd(cls + 0x13C, 8)
        if rng is None:
            continue
        lo = int.from_bytes(rng[0:4], "little", signed=True)
        hi = int.from_bytes(rng[4:8], "little", signed=True)
        cat = next((c for c, a, b in CATS if lo == a and hi == b), None)
        if cat is None:
            continue
        odf = (rd(cls + 0x30, 24) or b"").split(b"\0")[0].decode("ascii", "replace")
        counts[(team, cat, odf, slot >= 0)] += 1

    for team in sorted({k[0] for k in counts}):
        print("\n== team %d ==" % team)
        for cat, lo, hi in CATS:
            rows = {k: n for k, n in counts.items() if k[0] == team and k[1] == cat}
            if not rows:
                continue
            total = sum(rows.values())
            slotted = sum(n for k, n in rows.items() if k[3])
            limit = hi - lo + 1
            flag = "  <== over the stock limit" if total > limit else ""
            print("  %-9s %3d/%-2d  slotted %d, slotless %d%s" % (cat, total, limit, slotted, total - slotted, flag))
            per_odf = Counter()
            for k, n in rows.items():
                per_odf[k[2]] += n
            for odf, n in per_odf.most_common():
                print("      %-14s %d" % (odf, n))
    return 0


if __name__ == "__main__":
    if sys.platform != "win32":
        sys.exit("Windows only: reads the running game's memory")
    target = int(sys.argv[1]) if len(sys.argv) > 1 else find_pid()
    if not target:
        sys.exit("battlezone98redux.exe is not running")
    sys.exit(main(target))
