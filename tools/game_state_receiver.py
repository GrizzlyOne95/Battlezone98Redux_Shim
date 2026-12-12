#!/usr/bin/env python3
"""Local receiver and checker for OpenShim's game-state broadcast (#1282).

Standard library only. Two commands:

  check FILE      Validate a JSON Lines file of frames: the game's own
                  [Diagnostics] GameStateBroadcastFile output
                  (logs/game_state_broadcast.jsonl) or one written by `serve`.
  serve           A minimal ws:// receiver for a live test. Binds 127.0.0.1 by
                  default, writes every text frame it receives as one line to
                  --out, and checks that file when it stops (Ctrl+C or
                  --duration).

Set GameStateBroadcastUrl = ws://127.0.0.1:8765/ to point the game at `serve`.
The schema is described in Docs/GAME_STATE_BROADCAST.md.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import math
import socket
import struct
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Iterable

SCHEMA = "openshim.game_state"
VIEWS = ("all_teams", "own_team")
_WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


@dataclass
class Report:
    streams: int = 0
    snapshots: int = 0
    objects: int = 0
    sequence_gaps: int = 0
    max_dropped: int = 0
    views: set = field(default_factory=set)
    maps: set = field(default_factory=set)
    odf_objects: int = 0
    health_objects: int = 0
    errors: list = field(default_factory=list)

    def error(self, line_no: int, message: str) -> None:
        if len(self.errors) < 50:
            self.errors.append(f"line {line_no}: {message}")

    @property
    def ok(self) -> bool:
        return not self.errors and self.streams > 0

    def summary(self) -> str:
        parts = [
            f"streams={self.streams}",
            f"snapshots={self.snapshots}",
            f"objects={self.objects}",
            f"sequence_gaps={self.sequence_gaps}",
            f"max_dropped={self.max_dropped}",
            "views=" + (",".join(sorted(self.views)) or "-"),
            "maps=" + (",".join(sorted(self.maps)) or "-"),
            f"with_odf={self.odf_objects}",
            f"with_health={self.health_objects}",
        ]
        return " ".join(parts)


def _is_vec3(value) -> bool:
    return (
        isinstance(value, list)
        and len(value) == 3
        and all(isinstance(v, (int, float)) and not isinstance(v, bool) and math.isfinite(v) for v in value)
    )


def _is_int(value) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def check_lines(lines: Iterable[str], expect_view: str | None = None) -> Report:
    report = Report()
    last_sequence = None
    in_stream = False
    for line_no, raw in enumerate(lines, start=1):
        raw = raw.strip()
        if not raw:
            continue
        try:
            frame = json.loads(raw)
        except json.JSONDecodeError as exc:
            report.error(line_no, f"not JSON ({exc.msg})")
            continue
        if not isinstance(frame, dict):
            report.error(line_no, "frame is not an object")
            continue
        if frame.get("schema") != SCHEMA or not _is_int(frame.get("version")):
            report.error(line_no, "wrong schema or version")
            continue

        if frame.get("kind") == "stream_start":
            report.streams += 1
            in_stream = True
            last_sequence = None
            if not _is_int(frame.get("pid")):
                report.error(line_no, "stream_start without a pid")
            if "map" in frame:
                if isinstance(frame["map"], str) and frame["map"]:
                    report.maps.add(frame["map"])
                else:
                    report.error(line_no, "stream_start map is not a name")
            continue
        if "kind" in frame:
            report.error(line_no, f"unknown frame kind {frame['kind']!r}")
            continue

        report.snapshots += 1
        if not in_stream:
            report.error(line_no, "snapshot before any stream_start")
        sequence = frame.get("sequence")
        if not _is_int(sequence):
            report.error(line_no, "snapshot without an integer sequence")
        else:
            if last_sequence is not None:
                if sequence <= last_sequence:
                    report.error(line_no, f"sequence {sequence} does not increase (last {last_sequence})")
                elif sequence != last_sequence + 1:
                    report.sequence_gaps += 1
            last_sequence = sequence
        for key in ("tick_ms", "dropped_snapshots", "delay_ms"):
            if not _is_int(frame.get(key)) or frame.get(key) < 0:
                report.error(line_no, f"{key} is not a non-negative integer")
        if _is_int(frame.get("dropped_snapshots")):
            report.max_dropped = max(report.max_dropped, frame["dropped_snapshots"])
        view = frame.get("view")
        if view not in VIEWS:
            report.error(line_no, f"unknown view {view!r}")
            continue
        report.views.add(view)
        if expect_view and view != expect_view:
            report.error(line_no, f"view {view} where {expect_view} was expected")
        local_team = frame.get("local_team")
        if view == "own_team" and not _is_int(local_team):
            report.error(line_no, "own_team frame without local_team")
        if "map" in frame:
            if isinstance(frame["map"], str) and frame["map"]:
                report.maps.add(frame["map"])
            else:
                report.error(line_no, "map is not a name")

        objects = frame.get("objects")
        if not isinstance(objects, list):
            report.error(line_no, "objects is not a list")
            continue
        for index, obj in enumerate(objects):
            where = f"object {index}"
            if not isinstance(obj, dict):
                report.error(line_no, f"{where} is not an object")
                continue
            report.objects += 1
            if not _is_int(obj.get("handle")) or not _is_int(obj.get("team")):
                report.error(line_no, f"{where} needs integer handle and team")
            if not _is_vec3(obj.get("position")) or not _is_vec3(obj.get("forward")):
                report.error(line_no, f"{where} needs finite position and forward")
            if not isinstance(obj.get("class"), str):
                report.error(line_no, f"{where} class is not a string")
            if view == "own_team" and _is_int(local_team) and obj.get("team") != local_team:
                report.error(line_no, f"{where} is team {obj.get('team')} in an own_team frame for team {local_team}")
            if "odf" in obj:
                if isinstance(obj["odf"], str) and obj["odf"]:
                    report.odf_objects += 1
                else:
                    report.error(line_no, f"{where} odf is not a name")
            if "health" in obj:
                health = obj["health"]
                if isinstance(health, (int, float)) and not isinstance(health, bool) and 0.0 <= health <= 1.0:
                    report.health_objects += 1
                else:
                    report.error(line_no, f"{where} health {health!r} is not between 0 and 1")
    if report.streams == 0 and not report.errors:
        report.errors.append("no stream_start frame")
    return report


def check_file(path: Path, expect_view: str | None = None) -> Report:
    with path.open("r", encoding="utf-8") as handle:
        return check_lines(handle, expect_view)


# ---- minimal WebSocket server (RFC 6455, text frames, one client at a time) ----

def _accept_key(client_key: str) -> str:
    digest = hashlib.sha1((client_key + _WS_GUID).encode("ascii")).digest()
    return base64.b64encode(digest).decode("ascii")


def _recv_exact(conn: socket.socket, count: int) -> bytes:
    data = b""
    while len(data) < count:
        chunk = conn.recv(count - len(data))
        if not chunk:
            raise ConnectionError("client closed the connection")
        data += chunk
    return data


def _handshake(conn: socket.socket) -> bool:
    request = b""
    while b"\r\n\r\n" not in request:
        chunk = conn.recv(4096)
        if not chunk:
            return False
        request += chunk
        if len(request) > 65536:
            return False
    headers = {}
    for line in request.split(b"\r\n")[1:]:
        if b":" in line:
            name, value = line.split(b":", 1)
            headers[name.strip().lower()] = value.strip()
    key = headers.get(b"sec-websocket-key")
    if not key or b"websocket" not in headers.get(b"upgrade", b"").lower():
        conn.sendall(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n")
        return False
    response = (
        "HTTP/1.1 101 Switching Protocols\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Accept: {_accept_key(key.decode('ascii'))}\r\n\r\n"
    )
    conn.sendall(response.encode("ascii"))
    return True


def _send_frame(conn: socket.socket, opcode: int, payload: bytes = b"") -> None:
    header = bytes([0x80 | opcode])
    length = len(payload)
    if length < 126:
        header += bytes([length])
    elif length < 65536:
        header += bytes([126]) + struct.pack("!H", length)
    else:
        header += bytes([127]) + struct.pack("!Q", length)
    conn.sendall(header + payload)


def _read_messages(conn: socket.socket, on_text) -> None:
    pieces: list[bytes] = []
    while True:
        first, second = _recv_exact(conn, 2)
        fin = first & 0x80
        opcode = first & 0x0F
        masked = second & 0x80
        length = second & 0x7F
        if length == 126:
            length = struct.unpack("!H", _recv_exact(conn, 2))[0]
        elif length == 127:
            length = struct.unpack("!Q", _recv_exact(conn, 8))[0]
        if length > 64 * 1024 * 1024:
            raise ConnectionError("frame too large")
        mask = _recv_exact(conn, 4) if masked else b""
        payload = _recv_exact(conn, length)
        if masked:
            payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        if opcode == 0x8:
            _send_frame(conn, 0x8, payload[:2])
            return
        if opcode == 0x9:
            _send_frame(conn, 0xA, payload)
            continue
        if opcode == 0xA:
            continue
        if opcode in (0x1, 0x0):
            pieces.append(payload)
            if fin:
                on_text(b"".join(pieces).decode("utf-8", errors="replace"))
                pieces = []


class Receiver:
    """Accepts WebSocket clients and appends their text frames to a file."""

    def __init__(self, host: str, port: int, out: Path):
        self.out = out
        self.listener = socket.create_server((host, port))
        self.listener.settimeout(0.5)
        self.port = self.listener.getsockname()[1]
        self.messages = 0
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self._thread = threading.Thread(target=self._run, daemon=True)

    def start(self) -> "Receiver":
        self.out.parent.mkdir(parents=True, exist_ok=True)
        self.out.write_text("", encoding="utf-8")
        self._thread.start()
        return self

    def _write(self, text: str) -> None:
        with self._lock, self.out.open("a", encoding="utf-8") as handle:
            handle.write(text.replace("\n", " ") + "\n")
            self.messages += 1

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            with conn:
                conn.settimeout(None)
                try:
                    if _handshake(conn):
                        _read_messages(conn, self._write)
                except (ConnectionError, OSError):
                    pass

    def stop(self) -> None:
        self._stop.set()
        try:
            self.listener.close()
        finally:
            self._thread.join(timeout=5)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    sub = parser.add_subparsers(dest="command", required=True)
    check = sub.add_parser("check", help="validate a JSON Lines file of frames")
    check.add_argument("file", type=Path)
    check.add_argument("--expect-view", choices=VIEWS, help="fail on frames with another view")
    serve = sub.add_parser("serve", help="receive frames over ws:// and write them to a file")
    serve.add_argument("--host", default="127.0.0.1")
    serve.add_argument("--port", type=int, default=8765)
    serve.add_argument("--out", type=Path, default=Path("game_state_received.jsonl"))
    serve.add_argument("--duration", type=float, default=0.0, help="seconds to run (0 = until Ctrl+C)")
    serve.add_argument("--expect-view", choices=VIEWS)
    args = parser.parse_args(argv)

    if args.command == "serve":
        receiver = Receiver(args.host, args.port, args.out).start()
        print(f"listening on ws://{args.host}:{receiver.port}/ writing {args.out}", flush=True)
        try:
            deadline = time.monotonic() + args.duration if args.duration > 0 else None
            while deadline is None or time.monotonic() < deadline:
                time.sleep(0.2)
        except KeyboardInterrupt:
            pass
        finally:
            receiver.stop()
        print(f"received {receiver.messages} frame(s)")
        path = args.out
    else:
        path = args.file

    report = check_file(path, args.expect_view)
    print(report.summary())
    for message in report.errors:
        print("ERROR:", message)
    print("PASS" if report.ok else "FAIL")
    return 0 if report.ok else 1


if __name__ == "__main__":
    sys.exit(main())
