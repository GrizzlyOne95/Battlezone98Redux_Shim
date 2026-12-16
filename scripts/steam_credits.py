#!/usr/bin/env python3
"""Print CREDITS.md as Steam BBCode: python scripts/steam_credits.py | clip"""
import re
import sys
from pathlib import Path


def to_bbcode(markdown: str) -> str:
    markdown = re.sub(r"<!--.*?-->", "", markdown, flags=re.S)
    items = []
    for line in markdown.splitlines():
        if not line.startswith("- "):
            continue
        match = re.fullmatch(r"- \*\*(.+?):\*\* (.+)", line)
        if not match:
            raise ValueError(f"not a '- **Name:** text' line: {line}")
        text = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r"[url=\2]\1[/url]", match[2])
        items.append(f"[*][b]{match[1]}:[/b] {text}")
    if not items:
        raise ValueError("no credits found")
    return "\n".join(["[h2]Credits[/h2]", "[list]", *items, "[/list]"])


if __name__ == "__main__":
    source = Path(__file__).resolve().parent.parent / "CREDITS.md"
    try:
        print(to_bbcode(source.read_text(encoding="utf-8")))
    except ValueError as error:
        sys.exit(f"steam_credits: {error}")
