#!/usr/bin/env python3
"""Test for scripts/plana_mcp.py (CTest `plana_plana_mcp_test`): the relay finds the newest running engine by its
token file, authenticates, passes lines through, finds an engine again after a restart, and answers from the catalog
while none runs. Engines here are fake agent servers; tests/agent/TestAgentIpcAndMcp.cpp checks that the real one
answers MCP. Standard library only."""

import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SCRIPT = os.path.join(ROOT, "scripts", "plana_mcp.py")
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import plana_mcp  # noqa: E402


class FakeEngine:
    """An agent server that wants `agent.auth` with its token first, then answers every request with its name."""

    def __init__(self, directory, name, modified_sec):
        self.name = name
        self.token = "token-" + name
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        self.token_path = os.path.join(directory, f"{self.port}.token")
        with open(self.token_path, "w", encoding="utf-8") as handle:
            handle.write(self.token + "\n")
        os.utime(self.token_path, (modified_sec, modified_sec))
        self.received = []
        self.connections = []
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                connection, _ = self.listener.accept()
            except OSError:
                return
            self.connections.append(connection)
            threading.Thread(target=self.answer, args=(connection,), daemon=True).start()

    def answer(self, connection):
        try:
            self.answer_lines(connection)
        except OSError:
            # The connection was dropped (close()), as when an engine stops.
            pass

    def answer_lines(self, connection):
        authenticated = False
        with connection, connection.makefile("rb") as reader:
            for line in reader:
                message = json.loads(line)
                if not authenticated:
                    authenticated = message.get("params", {}).get("token") == self.token
                    result = {"authenticated": True} if authenticated else None
                    reply = {"jsonrpc": "2.0", "id": message["id"]}
                    reply.update({"result": result} if authenticated else {"error": {"message": "invalid agent token"}})
                    connection.sendall(json.dumps(reply).encode("utf-8") + b"\n")
                    if not authenticated:
                        return
                    continue
                self.received.append(message)
                if "id" in message:
                    reply = {"jsonrpc": "2.0", "id": message["id"], "result": {"engine": self.name}}
                    connection.sendall(json.dumps(reply).encode("utf-8") + b"\n")

    def close(self):
        """Stops listening and drops its connections, as a closing or restarting engine does."""
        # On Linux closing a socket does not wake the thread blocked in accept(), which keeps it listening; shutting it
        # down first does (Windows refuses shutdown on a listening socket, where close alone is enough).
        try:
            self.listener.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.listener.close()
        for connection in self.connections:
            try:
                connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass


def tool_call(request_id, tool="world_query"):
    return json.dumps({"jsonrpc": "2.0", "id": request_id, "method": "tools/call", "params": {"name": tool}})


def free_port():
    with socket.create_server(("127.0.0.1", 0)) as probe:
        return probe.getsockname()[1]


class PlanaMcpTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = self.temporary.name
        self.engines = []

    def tearDown(self):
        for engine in self.engines:
            engine.close()
        self.temporary.cleanup()

    def start_engine(self, name, modified_sec):
        engine = FakeEngine(self.directory, name, modified_sec)
        self.engines.append(engine)
        return engine

    def test_token_directory_follows_the_engine_rules(self):
        self.assertEqual(plana_mcp.agent_token_directory({"PLANA_AGENT_TOKEN_DIR": "override"}), "override")
        if os.name == "nt":
            expected = os.path.join("local", "PlanaEngine", "agent")
            self.assertEqual(plana_mcp.agent_token_directory({"LOCALAPPDATA": "local"}), expected)
        else:
            expected = os.path.join("run", "plana", "agent")
            self.assertEqual(plana_mcp.agent_token_directory({"XDG_RUNTIME_DIR": "run", "HOME": "home"}), expected)
            expected = os.path.join("home", ".local", "state", "plana", "agent")
            self.assertEqual(plana_mcp.agent_token_directory({"HOME": "home"}), expected)
        self.assertEqual(plana_mcp.agent_token_directory({}), os.path.join(tempfile.gettempdir(), "plana_agent"))

    def test_announced_ports_newest_first(self):
        for name, modified_sec in (("5001.token", 1000), ("5002.token", 3000), ("5003.token", 2000)):
            path = os.path.join(self.directory, name)
            open(path, "w", encoding="utf-8").close()
            os.utime(path, (modified_sec, modified_sec))
        for junk in ("mcp_catalog.json", "abc.token", "0.token", "70000.token"):
            open(os.path.join(self.directory, junk), "w", encoding="utf-8").close()
        self.assertEqual(plana_mcp.announced_ports(self.directory), [5002, 5003, 5001])
        self.assertEqual(plana_mcp.announced_ports(os.path.join(self.directory, "missing")), [])

    def test_without_an_engine_the_catalog_answers_and_a_call_says_how_to_start_one(self):
        catalog = {"instructions": "axis convention", "tools": [{"name": "world_query"}]}
        with open(os.path.join(self.directory, plana_mcp.CATALOG_FILE_NAME), "w", encoding="utf-8") as handle:
            json.dump(catalog, handle)
        relay = plana_mcp.Relay(self.directory)
        initialize = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "x"}})
        initialized = json.loads(relay.handle(initialize))["result"]
        self.assertEqual(initialized["protocolVersion"], "x")
        self.assertEqual(initialized["instructions"], "axis convention")
        tools = json.loads(relay.handle(json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})))
        self.assertEqual(tools["result"]["tools"], catalog["tools"])
        called = json.loads(relay.handle(tool_call(3)))["result"]
        self.assertTrue(called["isError"])
        self.assertTrue(called["structuredContent"]["error"].startswith("no running PlanaEngine"))
        self.assertIsNone(relay.handle(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"})))

    def test_finds_the_newest_engine_skips_files_crashed_engines_left_and_finds_one_again(self):
        older = self.start_engine("older", 1000)
        newer = self.start_engine("newer", 2000)
        crashed = os.path.join(self.directory, f"{free_port()}.token")
        with open(crashed, "w", encoding="utf-8") as handle:
            handle.write("stale")
        os.utime(crashed, (3000, 3000))

        relay = plana_mcp.Relay(self.directory)
        self.assertEqual(json.loads(relay.handle(tool_call(1)))["result"], {"engine": "newer"})
        self.assertFalse(os.path.exists(crashed))
        # A notification gets no answer and still reaches the engine.
        self.assertIsNone(relay.handle(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"})))
        self.assertEqual(json.loads(relay.handle(tool_call(2)))["result"], {"engine": "newer"})
        self.assertEqual(
            [message.get("method") for message in newer.received][-2:], ["notifications/initialized", "tools/call"]
        )

        # The newer engine closes (a restart looks the same): the next call reaches the one still running.
        newer.close()
        os.remove(newer.token_path)
        self.assertEqual(json.loads(relay.handle(tool_call(3)))["result"], {"engine": "older"})
        self.assertEqual(older.received[-1]["id"], 3)

    def test_a_relay_given_a_port_talks_only_to_that_engine(self):
        chosen = self.start_engine("chosen", 1000)
        self.start_engine("newest", 2000)
        relay = plana_mcp.Relay(self.directory, chosen.port)
        self.assertEqual(json.loads(relay.handle(tool_call(1)))["result"], {"engine": "chosen"})
        chosen.close()
        called = json.loads(relay.handle(tool_call(2)))["result"]
        self.assertEqual(called["structuredContent"]["error"], f"no PlanaEngine answers on port {chosen.port}")
        self.assertTrue(os.path.exists(chosen.token_path))

    def test_a_wrong_token_is_not_an_engine(self):
        engine = self.start_engine("guarded", 1000)
        with open(engine.token_path, "w", encoding="utf-8") as handle:
            handle.write("wrong")
        called = json.loads(plana_mcp.Relay(self.directory).handle(tool_call(1)))["result"]
        self.assertTrue(called["isError"])
        self.assertEqual(engine.received, [])

    def test_speaks_newline_delimited_json_on_stdio(self):
        engine = self.start_engine("stdio", 1000)
        environment = dict(os.environ, PLANA_AGENT_TOKEN_DIR=self.directory)
        lines = [json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}), "", tool_call(7), "not json"]
        result = subprocess.run(
            [sys.executable, "-B", SCRIPT],
            input=("\n".join(lines) + "\n").encode("utf-8"),
            capture_output=True,
            env=environment,
            timeout=30,
            check=True,
        )
        answers = [json.loads(line) for line in result.stdout.decode("utf-8").splitlines()]
        self.assertEqual(answers[0], {"jsonrpc": "2.0", "id": 7, "result": {"engine": "stdio"}})
        self.assertEqual(answers[1]["error"]["code"], -32700)
        self.assertEqual(len(answers), 2)
        self.assertEqual(engine.received[0]["method"], "notifications/initialized")


if __name__ == "__main__":
    unittest.main()
