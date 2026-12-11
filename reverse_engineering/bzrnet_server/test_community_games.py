import asyncio
import json
import unittest
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

import websockets

import community_games as cg
from server import ProtocolState, WebSocketServer, games_http_response


def message(message_type, content=True):
    return {"type": message_type, "content": content}


SETTINGS = "7*misn04.bzn*12345678*0*0*1*0*0*0*8"


class MapTests(unittest.TestCase):
    def test_map_from_game_settings(self):
        self.assertEqual(cg.map_from_game_settings(SETTINGS), "misn04")
        self.assertEqual(cg.map_from_game_settings("1*Rocky Gap.BZN*0"), "Rocky Gap")
        self.assertIsNone(cg.map_from_game_settings("*"))
        self.assertIsNone(cg.map_from_game_settings("1**0"))
        self.assertIsNone(cg.map_from_game_settings("1*../x\"y.bzn*0"))
        self.assertIsNone(cg.map_from_game_settings(None))
        self.assertIsNone(cg.map_from_game_settings("no stars"))


class ReduxAdapterTests(unittest.TestCase):
    def setUp(self):
        self.state = ProtocolState()
        for connection, name in (("a", "Alpha"), ("b", "Bravo"), ("c", "Charlie")):
            self.state.handle(connection, message("Authorization", {"id": name[0], "name": name, "clientVersion": "2.2.301"}))

    def host_game(self, connection, title, limit=4, private=False, password=""):
        self.state.handle(connection, message("CreateGame", {"memberLimit": limit, "isPrivate": private, "password": password}))
        self.state.handle(connection, message("SetLobbyData", {"key": "name", "value": f"~game~{'priv' if private else 'pub'}~~{title}"}))
        self.state.handle(connection, message("SetLobbyData", {"key": "gameSettings", "value": SETTINGS}))
        self.state.handle(connection, message("SetLobbyData", {"key": "GameVersion", "value": "2.2.301 + OpenShim"}))
        return self.state.clients_by_connection[connection].lobby_id

    def entries(self):
        return cg.redux_entries(self.state.lobby_list(), "test community")

    def test_public_game_is_listed(self):
        lobby_id = self.host_game("a", "Friday DM", password="secret")
        self.state.handle("b", message("DoJoinLobby", {"id": lobby_id, "password": "secret"}))
        entries = self.entries()
        self.assertEqual(entries, [{
            "game": "bzr",
            "community": "test community",
            "title": "Friday DM",
            "map": "misn04",
            "players": 2,
            "max_players": 4,
            "version": "2.2.301 + OpenShim",
            "state": "open",
            "join": {"kind": "bzrnet_lobby", "lobby_id": lobby_id},
        }])
        text = json.dumps(cg.document(entries))
        for leaked in ("secret", "Alpha", "Bravo", "BLOCALBRIDGE", "::ffff"):
            self.assertNotIn(leaked, text)

    def test_chat_and_private_lobbies_are_not_listed(self):
        self.host_game("a", "hidden", private=True)
        self.assertEqual(self.entries(), [])  # the seeded chat lobby is not a game either

    def test_new_game_before_name_uses_seeded_name(self):
        self.state.handle("a", message("CreateGame", {"memberLimit": 2}))
        [entry] = self.entries()
        self.assertEqual(entry["title"], "Alpha")
        self.assertIsNone(entry["map"])
        self.assertEqual(entry["version"], "2.2.301")

    def test_states(self):
        lobby_id = self.host_game("a", "duel", limit=2)
        self.state.handle("b", message("DoJoinLobby", {"id": lobby_id}))
        self.assertEqual(self.entries()[0]["state"], "full")
        self.state.handle("a", message("SetLobbyMemberLimit", {"memberLimit": 3}))
        self.state.handle("a", message("LockLobby", {"locked": True}))
        self.assertEqual(self.entries()[0]["state"], "locked")
        self.state.handle("a", message("SetLobbyData", {"key": "launched", "value": "1"}))
        self.assertEqual(self.entries()[0]["state"], "launched")

    def test_games_sorted_and_removed_when_empty(self):
        first = self.host_game("a", "one")
        second = self.host_game("c", "two")
        self.assertEqual([entry["join"]["lobby_id"] for entry in self.entries()], [first, second])
        self.state.handle("a", message("DoExitLobby"))
        self.assertEqual([entry["title"] for entry in self.entries()], ["two"])

    def test_text_is_cleaned_and_capped(self):
        self.host_game("a", "x" * 100 + "\n")
        [entry] = self.entries()
        self.assertEqual(len(entry["title"]), cg.MAX_TEXT)
        self.assertEqual(cg.redux_entries(self.state.lobby_list(), "")[0]["community"], "local")

    def test_document_validates(self):
        self.host_game("a", "valid")
        doc = cg.document(self.entries(), datetime(2026, 12, 11, 12, 0, tzinfo=timezone.utc))
        self.assertEqual(doc["generated"], "2026-12-11T12:00:00Z")
        self.assertEqual(cg.validate_document(doc), [])


class ValidatorTests(unittest.TestCase):
    def good(self):
        return cg.document([{
            "game": "bz98_15", "community": "c", "title": "t", "map": None, "players": 0,
            "max_players": 0, "version": None, "state": "open",
            "join": {"kind": "bzrnet_lobby", "lobby_id": 3},
        }])

    def test_good(self):
        self.assertEqual(cg.validate_document(self.good()), [])

    def test_bad(self):
        doc = self.good()
        doc["games"][0].update(game="quake", state="gone", players=-1, extra=1)
        doc["games"][0]["join"] = {"kind": "ip", "address": "1.2.3.4"}
        errors = cg.validate_document(doc)
        self.assertEqual(len(errors), 5, errors)
        self.assertTrue(cg.validate_document({"schema": "x"}))
        self.assertTrue(cg.validate_document([]))

    def test_schema_file_matches_validator(self):
        schema = json.loads((Path(__file__).parent / "games.schema.json").read_text(encoding="utf-8"))
        self.assertEqual(schema["properties"]["schema"]["const"], cg.SCHEMA)
        self.assertEqual(schema["properties"]["version"]["const"], cg.VERSION)
        entry = schema["properties"]["games"]["items"]
        self.assertEqual(entry["required"], list(cg.ENTRY_FIELDS))
        self.assertEqual(sorted(entry["properties"]), sorted(cg.ENTRY_FIELDS))
        self.assertEqual(entry["properties"]["game"]["enum"], list(cg.GAMES))
        self.assertEqual(entry["properties"]["state"]["enum"], list(cg.STATES))
        self.assertEqual(entry["properties"]["join"]["properties"]["kind"]["enum"], list(cg.JOIN_KINDS))
        self.assertEqual(entry["properties"]["title"]["maxLength"], cg.MAX_TEXT)


class EndpointTests(unittest.IsolatedAsyncioTestCase):
    def test_http_response_paths(self):
        state = ProtocolState()
        self.assertIsNone(games_http_response(state, "/", "c"))
        self.assertIsNone(games_http_response(state, "/gamesx", "c"))
        status, headers, body = games_http_response(state, "/games?fresh=1", "c")
        self.assertEqual(status, 200)
        self.assertIn(("Content-Type", "application/json; charset=utf-8"), headers)
        self.assertEqual(json.loads(body)["games"], [])

    async def test_off_by_default(self):
        self.assertIsNone(await WebSocketServer().process_request("/games", {}))

    async def test_live_server_answers_games_and_keeps_websocket(self):
        server = WebSocketServer(serve_games=True, community="test")
        async with websockets.serve(server.handler, "127.0.0.1", 0, ping_interval=None,
                                    process_request=server.process_request) as running:
            port = running.sockets[0].getsockname()[1]
            async with websockets.connect(f"ws://127.0.0.1:{port}/") as ws:
                await ws.send(json.dumps(message("Authorization", {"id": "A", "name": "Alpha"})))
                reply = json.loads(await ws.recv())
                self.assertEqual(reply["type"], "OnAuthorization")
                await ws.recv()  # whitelist
                await ws.send(json.dumps(message("CreateGame", {"memberLimit": 4})))
                await ws.send(json.dumps(message("SetLobbyData", {"key": "gameSettings", "value": SETTINGS})))
                for _ in range(20):
                    if server.state.lobbies and any(
                        lobby.metadata.get("gameSettings") for lobby in server.state.lobbies.values()
                    ):
                        break
                    await asyncio.sleep(0.05)

                def fetch():
                    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))  # loopback, never a proxy
                    with opener.open(f"http://127.0.0.1:{port}/games", timeout=5) as response:
                        return response.status, response.headers.get("Content-Type"), response.read()

                status, content_type, body = await asyncio.to_thread(fetch)
            self.assertEqual(status, 200)
            self.assertTrue(content_type.startswith("application/json"))
            doc = json.loads(body)
            self.assertEqual(cg.validate_document(doc), [])
            self.assertEqual([(g["title"], g["map"], g["community"]) for g in doc["games"]], [("Alpha", "misn04", "test")])


if __name__ == "__main__":
    unittest.main()
