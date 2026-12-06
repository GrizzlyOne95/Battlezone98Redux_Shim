#!/usr/bin/env python3
"""Ratchet on bare engine addresses written as literals in OpenShim code.

A hex literal in src/ or include/ whose value lies in battlezone98redux.exe's
mapped image (0x00401000..0x0290F000, Redux 2.2.301) is an address that no
patches.json build overlay can move: on any other build it is stale. Code
built on one stands down unless ReferenceBuild::LiteralAddressesApply() says the
running exe is the reference build. This check keeps the count from growing:
every (file, literal) pair must be listed in scripts/engine_literal_allowlist.txt.

Comments and string/char literals are not scanned. Values that are masks or
round bounds rather than addresses (NON_ADDRESS below, reviewed by hand) are
skipped. Stdlib only.

Run:    python -I scripts/check_engine_literals.py
Rewrite the allowlist after removing literals:  ... --write
"""
import argparse
import re
import sys
from pathlib import Path

IMAGE_LO = 0x00401000  # first byte of .text
IMAGE_HI = 0x0290F000  # SizeOfImage end (.rsrc)
EXTENSIONS = {".c", ".cpp", ".h", ".hpp", ".inl", ".inc"}
SCAN_DIRS = ("src", "include")
HINT = ("add a patches.json engine_addresses/resolves row and use BindEngineRows "
        "(or ResolveNamedAddress) instead of a literal")

HEX = re.compile(r"(?<![\w.])0[xX]([0-9A-Fa-f]{6,8})(?:[uUlL]{0,3})(?![\w.])")


# In-range values that are not engine addresses, each reviewed by hand.
NON_ADDRESS_VALUES = {
    0x01000193: "FNV-1a 32-bit prime",
    0x02014B50: "ZIP central directory signature",
    0x00A65000: "OgreMain.dll SizeOfImage (module identity, not an exe address)",
    0x01000200: "building destroyed/remove flag mask",
    0x02168F61: "ODF key hash",
    0x007F0001: "127.0.1.x network prefix",
    0x00565057: "colour-space diagnostic map key",
    0x0066E67A: "map filter colour (RGB)",
    0x00FF7060: "map filter colour (RGB)",
    0x00FFD25A: "map filter colour (RGB)",
    0x0064CCFF: "map filter colour (RGB)",
    0x00D88CFF: "map filter colour (RGB)",
}


def is_non_address(value):
    """Reviewed patterns for in-range values that are not engine addresses."""
    if value in NON_ADDRESS_VALUES:
        return True
    # Masks whose every nibble is 0 or F (0x00FFFFFF, 0x00FF00FF, 0x0F0F0000...).
    if all(c in "0F" for c in f"{value:08X}"):
        return True
    # Round bounds and sizes: low 16 bits clear (0x01000000, 0x00800000...).
    # No function or global in the image sits on a 64 KiB boundary that code
    # names directly.
    if value & 0xFFFF == 0:
        return True
    return False


def strip_comments_and_strings(text):
    """Blank out comments and string/char literals, keeping line breaks."""
    out = []
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
        elif c == "R" and nxt == '"' and (i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")):
            m = re.match(r'R"([^(\s]{0,16})\(', text[i:])
            if not m:
                out.append(c)
                i += 1
                continue
            end = text.find(")" + m.group(1) + '"', i)
            j = n if end < 0 else end + len(m.group(1)) + 2
            out.append("\n" * text.count("\n", i, j))
            i = j
        elif c in "\"'":
            # A digit separator (1'000) is not a char literal.
            if c == "'" and i > 0 and text[i - 1].isalnum() and nxt.isalnum():
                out.append(c)
                i += 1
                continue
            j = i + 1
            while j < n and text[j] != c and text[j] != "\n":
                j += 2 if text[j] == "\\" else 1
            i = min(j + 1, n)
            out.append(" ")
        else:
            out.append(c)
            i += 1
    return "".join(out)


def scan(repo):
    found = {}
    for d in SCAN_DIRS:
        for path in sorted((repo / d).rglob("*")):
            if path.suffix.lower() not in EXTENSIONS or not path.is_file():
                continue
            rel = path.relative_to(repo).as_posix()
            code = strip_comments_and_strings(path.read_text(encoding="utf8", errors="replace"))
            for lineno, line in enumerate(code.splitlines(), 1):
                for m in HEX.finditer(line):
                    value = int(m.group(1), 16)
                    if IMAGE_LO <= value < IMAGE_HI and not is_non_address(value):
                        found.setdefault((rel, value), lineno)
    return found


def read_allowlist(path):
    entries = set()
    for raw in path.read_text(encoding="utf8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        rel, _, lit = line.rpartition(":")
        entries.add((rel, int(lit, 16)))
    return entries


def write_allowlist(path, entries):
    header = (
        "# Bare engine-address literals allowed in src/ and include/ (one file:literal per line).\n"
        "# Checked by scripts/check_engine_literals.py (CTest engine_literal_ratchet).\n"
        "# Do not add entries: move the address into scripts/patches.json and bind it with\n"
        "# HookEngine::BindEngineRows / ResolveNamedAddress. Remove entries as literals go\n"
        "# (python -I scripts/check_engine_literals.py --write).\n"
    )
    body = "".join(f"{rel}:0x{value:08X}\n" for rel, value in sorted(entries))
    path.write_text(header + body, encoding="utf8", newline="\n")


def main():
    ap = argparse.ArgumentParser()
    root = Path(__file__).resolve().parent.parent
    ap.add_argument("--repo", type=Path, default=root)
    ap.add_argument("--allowlist", type=Path)
    ap.add_argument("--write", action="store_true", help="rewrite the allowlist from the tree")
    a = ap.parse_args()
    allow_path = a.allowlist or a.repo / "scripts" / "engine_literal_allowlist.txt"
    found = scan(a.repo)
    if a.write:
        write_allowlist(allow_path, found.keys())
        print(f"wrote {len(found)} entries to {allow_path}")
        return 0
    allowed = read_allowlist(allow_path)
    new = sorted(k for k in found if k not in allowed)
    stale = sorted(k for k in allowed if k not in found)
    for rel, value in new:
        print(f"{rel}:{found[(rel, value)]}: new engine-address literal 0x{value:08X}: {HINT}")
    for rel, value in stale:
        print(f"{rel}: allowlist entry 0x{value:08X} no longer appears; remove it "
              f"(python -I scripts/check_engine_literals.py --write)")
    print(f"engine literals: {len(found)} in tree, {len(allowed)} allowlisted, "
          f"{len(new)} new, {len(stale)} stale")
    return 1 if new or stale else 0


if __name__ == "__main__":
    sys.exit(main())
