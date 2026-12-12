"""Tests for tools/game_state_receiver.py (the #1282 broadcast checker and receiver)."""
import base64
import importlib.util
import json
import os
import socket
import struct
import sys
import tempfile
import time
import unittest
from pathlib import Path

_TOOL = Path(__file__).resolve().parents[1] / "tools" / "game_state_receiver.py"
_spec = importlib.util.spec_from_file_location("game_state_receiver", _TOOL)
receiver = importlib.util.module_from_spec(_spec)
sys.modules["game_state_receiver"] = receiver
_spec.loader.exec_module(receiver)


def start_frame(map_name="misn04"):
    frame = {"schema": "openshim.game_state", "version": 1, "kind": "stream_start", "pid": 1234}
    if map_name:
        frame["map"] = map_name
    return json.dumps(frame)


def snapshot(sequence, view="all_teams", objects=None, local_team=None, map_name="misn04", dropped=0):
    frame = {
        "schema": "openshim.game_state",
        "version": 1,
        "sequence": sequence,
        "tick_ms": 1000 + sequence * 100,
        "dropped_snapshots": dropped,
        "view": view,
        "delay_ms": 0,
    }
    if view == "own_team":
        frame["local_team"] = local_team if local_team is not None else 1
    if map_name:
        frame["map"] = map_name
    frame["objects"] = objects if objects is not None else [
        {"handle": 1048579, "team": 1, "position": [12.0, 0.0, -7.0], "forward": [0.0, 0.0, 1.0],
         "class": ".?AVcVehicle@@", "odf": "avtank", "health": 0.75}
    ]
    return json.dumps(frame)


class CheckTests(unittest.TestCase):
    def test_good_stream_passes(self):
        report = receiver.check_lines([start_frame(), snapshot(1), snapshot(2), snapshot(4, dropped=1)])
        self.assertTrue(report.ok, report.errors)
        self.assertEqual(report.snapshots, 3)
        self.assertEqual(report.sequence_gaps, 1)
        self.assertEqual(report.max_dropped, 1)
        self.assertEqual(report.maps, {"misn04"})
        self.assertEqual(report.odf_objects, 3)
        self.assertEqual(report.health_objects, 3)

    def test_v1_frames_without_new_fields_pass(self):
        plain = [{"handle": 5, "team": 2, "position": [1, 2, 3], "forward": [0, 0, 1], "class": "x"}]
        report = receiver.check_lines([start_frame(None), snapshot(1, objects=plain, map_name=None)])
        self.assertTrue(report.ok, report.errors)

    def test_missing_stream_start_fails(self):
        report = receiver.check_lines([snapshot(1)])
        self.assertFalse(report.ok)
        self.assertTrue(any("before any stream_start" in e for e in report.errors))

    def test_sequence_must_increase(self):
        report = receiver.check_lines([start_frame(), snapshot(5), snapshot(5)])
        self.assertFalse(report.ok)

    def test_reconnect_restarts_sequence_check(self):
        report = receiver.check_lines([start_frame(), snapshot(9), start_frame(), snapshot(10)])
        self.assertTrue(report.ok, report.errors)
        self.assertEqual(report.streams, 2)

    def test_enemy_in_own_team_frame_fails(self):
        enemy = [{"handle": 7, "team": 2, "position": [0, 0, 0], "forward": [0, 0, 1], "class": "x"}]
        report = receiver.check_lines([start_frame(), snapshot(1, view="own_team", local_team=1, objects=enemy)])
        self.assertFalse(report.ok)
        self.assertTrue(any("own_team frame" in e for e in report.errors))

    def test_expect_view(self):
        lines = [start_frame(), snapshot(1, view="all_teams")]
        self.assertFalse(receiver.check_lines(lines, expect_view="own_team").ok)
        own = [start_frame(), snapshot(1, view="own_team", local_team=1)]
        self.assertTrue(receiver.check_lines(own, expect_view="own_team").ok)

    def test_bad_health_and_vectors_fail(self):
        bad = [{"handle": 1, "team": 1, "position": [0, 0], "forward": [0, 0, 1], "class": "x", "health": 1.5}]
        report = receiver.check_lines([start_frame(), snapshot(1, objects=bad)])
        self.assertFalse(report.ok)
        self.assertGreaterEqual(len(report.errors), 2)

    def test_not_json_fails(self):
        self.assertFalse(receiver.check_lines([start_frame(), "{not json"]).ok)

    def test_cli_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "frames.jsonl"
            path.write_text("\n".join([start_frame(), snapshot(1)]) + "\n", encoding="utf-8")
            self.assertEqual(receiver.main(["check", str(path)]), 0)
            path.write_text(snapshot(1) + "\n", encoding="utf-8")
            self.assertEqual(receiver.main(["check", str(path)]), 1)


def _client_send(port, messages):
    with socket.create_connection(("127.0.0.1", port), timeout=5) as conn:
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        conn.sendall(
            (
                "GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                f"Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n"
            ).encode("ascii")
        )
        response = b""
        while b"\r\n\r\n" not in response:
            response += conn.recv(4096)
        assert b" 101 " in response.split(b"\r\n")[0], response
        assert receiver._accept_key(key).encode("ascii") in response
        for text in messages:
            payload = text.encode("utf-8")
            mask = os.urandom(4)
            header = bytes([0x81])
            if len(payload) < 126:
                header += bytes([0x80 | len(payload)])
            else:
                header += bytes([0x80 | 126]) + struct.pack("!H", len(payload))
            conn.sendall(header + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(payload)))
        mask = os.urandom(4)
        conn.sendall(bytes([0x88, 0x82]) + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(b"\x03\xe8")))
        conn.recv(16)


class ServeTests(unittest.TestCase):
    def test_receiver_writes_frames_and_they_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "received.jsonl"
            server = receiver.Receiver("127.0.0.1", 0, out).start()
            try:
                big = snapshot(2, objects=[
                    {"handle": i, "team": 1, "position": [i, 0, 0], "forward": [0, 0, 1], "class": "c", "odf": "avtank"}
                    for i in range(40)
                ])
                _client_send(server.port, [start_frame(), snapshot(1), big])
                deadline = time.monotonic() + 5
                while server.messages < 3 and time.monotonic() < deadline:
                    time.sleep(0.05)
            finally:
                server.stop()
            self.assertEqual(server.messages, 3)
            report = receiver.check_file(out)
            self.assertTrue(report.ok, report.errors)
            self.assertEqual(report.snapshots, 2)
            self.assertEqual(report.objects, 41)


if __name__ == "__main__":
    unittest.main()
