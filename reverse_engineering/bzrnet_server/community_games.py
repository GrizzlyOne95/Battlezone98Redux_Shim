"""Read-only community game list (#1289, steps 1-2).

One shared list of open games across Battlezone communities, served as JSON.
This module defines the document (``SCHEMA``/``VERSION``, see
``games.schema.json``), validates it, and turns the Redux lobby state of
``server.ProtocolState`` into entries. Other communities (1.5 over ActiveNet,
BZ28) can add adapters that produce the same entries; none exist yet.

Standard library only, so an aggregator can import it without ``websockets``.

What a Redux entry holds, and where it comes from:

- ``title``: the lobby ``name`` after ``~game~pub~~`` (the game's own
  ``SetLobbyData("name", ...)``; see notes/nickname_live_notes.md).
- ``map``: field 1 of the positional ``gameSettings`` value
  ``<version>*<map>.bzn*<crc>*...`` without ``.bzn``; the coop lobby driver
  (BZRCoopLobby.ps1) reads the host's map from the same field.
- ``version``: the lobby ``GameVersion`` value.
- ``players`` / ``max_players``: lobby member count and member limit.
- ``state``: ``open``, ``locked`` (host locked it), ``full`` or ``launched``
  (the game sets ``launched`` = ``1`` when it starts).

Private games, chat lobbies, passwords, player names and addresses are never
listed. ``join`` only names the lobby id on the server that lists it.
"""

from __future__ import annotations

import re
from datetime import datetime, timezone
from typing import Any, Iterable, Mapping

SCHEMA = "battlezone.community_games"
VERSION = 1
GAMES = ("bzr", "bz98_15", "bz28")
STATES = ("open", "locked", "full", "launched")
JOIN_KINDS = ("bzrnet_lobby",)
ENTRY_FIELDS = ("game", "community", "title", "map", "players", "max_players", "version", "state", "join")
MAX_TEXT = 64

_GAME_PREFIX = "~game~pub~~"
_TOKEN = re.compile(r"^[A-Za-z0-9_.\- ]+$")


def _clean_text(value: Any) -> str | None:
    """Printable text, trimmed and capped; None when nothing is left."""
    if value is None:
        return None
    text = "".join(ch for ch in str(value) if ch.isprintable()).strip()
    return text[:MAX_TEXT] or None


def map_from_game_settings(value: Any) -> str | None:
    """Map file stem from a gameSettings value, or None when it has none."""
    if not isinstance(value, str) or "*" not in value:
        return None
    fields = value.split("*")
    if len(fields) < 2:
        return None
    name = fields[1].strip()
    if name.lower().endswith(".bzn"):
        name = name[:-4]
    if not name or not _TOKEN.match(name):
        return None
    return name[:MAX_TEXT]


def _int(value: Any, default: int = 0) -> int:
    try:
        return int(value)
    except (TypeError, ValueError):
        return default


def redux_entry(lobby: Mapping[str, Any], community: str) -> dict[str, Any] | None:
    """One entry from a ProtocolState.lobby_view() dict; None when not listed."""
    if lobby.get("isChat") or lobby.get("isPrivate"):
        return None
    metadata = lobby.get("metadata") or {}
    name = metadata.get("name")
    if not isinstance(name, str) or not name.startswith(_GAME_PREFIX):
        return None
    players = max(0, _int(lobby.get("userCount")))
    max_players = max(0, _int(lobby.get("memberLimit")))
    if str(metadata.get("launched") or "") == "1":
        state = "launched"
    elif lobby.get("isLocked"):
        state = "locked"
    elif max_players and players >= max_players:
        state = "full"
    else:
        state = "open"
    return {
        "game": "bzr",
        "community": _clean_text(community) or "local",
        "title": _clean_text(name[len(_GAME_PREFIX):]) or "Untitled",
        "map": map_from_game_settings(metadata.get("gameSettings")),
        "players": players,
        "max_players": max_players,
        "version": _clean_text(metadata.get("GameVersion")),
        "state": state,
        "join": {"kind": "bzrnet_lobby", "lobby_id": _int(lobby.get("id"))},
    }


def redux_entries(lobbies: Mapping[str, Mapping[str, Any]], community: str) -> list[dict[str, Any]]:
    """Entries for every listed game in a ProtocolState.lobby_list() dict, by lobby id."""
    entries = []
    for lobby in lobbies.values():
        entry = redux_entry(lobby, community)
        if entry is not None:
            entries.append(entry)
    entries.sort(key=lambda entry: entry["join"]["lobby_id"])
    return entries


def document(entries: Iterable[Mapping[str, Any]], generated: datetime | None = None) -> dict[str, Any]:
    when = generated or datetime.now(timezone.utc)
    return {
        "schema": SCHEMA,
        "version": VERSION,
        "generated": when.astimezone(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z"),
        "games": [dict(entry) for entry in entries],
    }


def _is_count(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def _is_optional_text(value: Any) -> bool:
    return value is None or (isinstance(value, str) and 0 < len(value) <= MAX_TEXT)


def validate_document(doc: Any) -> list[str]:
    """Problems with a games document; an empty list means it is valid."""
    if not isinstance(doc, dict):
        return ["document is not an object"]
    errors = []
    if doc.get("schema") != SCHEMA:
        errors.append("schema is not " + SCHEMA)
    if doc.get("version") != VERSION:
        errors.append(f"version is not {VERSION}")
    if not isinstance(doc.get("generated"), str):
        errors.append("generated is not a time string")
    games = doc.get("games")
    if not isinstance(games, list):
        return errors + ["games is not a list"]
    for index, entry in enumerate(games):
        where = f"games[{index}]"
        if not isinstance(entry, dict):
            errors.append(f"{where} is not an object")
            continue
        extra = sorted(set(entry) - set(ENTRY_FIELDS))
        missing = [key for key in ENTRY_FIELDS if key not in entry]
        if extra:
            errors.append(f"{where} has unknown fields {extra}")
        if missing:
            errors.append(f"{where} is missing {missing}")
            continue
        if entry["game"] not in GAMES:
            errors.append(f"{where}.game {entry['game']!r} is not one of {list(GAMES)}")
        if entry["state"] not in STATES:
            errors.append(f"{where}.state {entry['state']!r} is not one of {list(STATES)}")
        for key in ("community", "title"):
            if not isinstance(entry[key], str) or not 0 < len(entry[key]) <= MAX_TEXT:
                errors.append(f"{where}.{key} is not a short name")
        for key in ("map", "version"):
            if not _is_optional_text(entry[key]):
                errors.append(f"{where}.{key} is not a short name or null")
        for key in ("players", "max_players"):
            if not _is_count(entry[key]):
                errors.append(f"{where}.{key} is not a count")
        join = entry["join"]
        if not isinstance(join, dict) or join.get("kind") not in JOIN_KINDS:
            errors.append(f"{where}.join.kind is not one of {list(JOIN_KINDS)}")
        elif set(join) != {"kind", "lobby_id"} or not _is_count(join.get("lobby_id")):
            errors.append(f"{where}.join needs only kind and a lobby_id count")
    return errors
