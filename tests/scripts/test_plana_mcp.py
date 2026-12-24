#!/usr/bin/env python3
"""Test for scripts/dev/plana_mcp.py (CTest `plana_plana_mcp_test`): the relay finds the newest running engine by its
token file, authenticates, passes lines through, finds an engine again after a restart, and answers from the catalog
while none runs. A session holds its engine, and starts its own when every running one is held or built elsewhere.
Engines here are fake agent servers; tests/agent/TestAgentIpcAndMcp.cpp checks that the real one answers MCP.
Standard library only."""

import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SCRIPT = os.path.join(ROOT, "scripts", "dev", "plana_mcp.py")
sys.path.insert(0, os.path.join(ROOT, "scripts", "dev"))
import plana_mcp  # noqa: E402


class FakeEngine:
    """An agent server that wants `agent.auth` with its token first, then answers every request with its name."""

    def __init__(self, directory, name, modified_sec, executable="", port=0):
        self.name = name
        self.token = "token-" + name
        self.executable = executable
        self.holder = None  # the connection that claimed this engine
        self.dies_during_calls = False
        self.listener = socket.create_server(("127.0.0.1", port))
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
            pass
        if self.holder is connection:
            self.holder = None

    def answer_lines(self, connection):
        authenticated = False
        with connection, connection.makefile("rb") as reader:
            for line in reader:
                message = json.loads(line)
                if not authenticated:
                    params = message.get("params", {})
                    reply = {"jsonrpc": "2.0", "id": message["id"]}
                    if params.get("token") != self.token:
                        reply["error"] = {"code": -32001, "message": "invalid agent token"}
                    elif params.get("claim") and self.holder is not None:
                        reply["error"] = {"code": plana_mcp.ENGINE_HELD_CODE, "message": "held"}
                    else:
                        authenticated = True
                        if params.get("claim"):
                            self.holder = connection
                        reply["result"] = {"authenticated": True, "executable": self.executable}
                    connection.sendall(json.dumps(reply).encode("utf-8") + b"\n")
                    if not authenticated:
                        return
                    continue
                self.received.append(message)
                if self.dies_during_calls:
                    self.close()
                    return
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

    def start_engine(self, name, modified_sec, executable="", port=0):
        engine = FakeEngine(self.directory, name, modified_sec, executable, port)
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
        self.assertIsNone(relay.handle(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"})))
        self.assertEqual(json.loads(relay.handle(tool_call(2)))["result"], {"engine": "newer"})
        self.assertEqual(
            [message.get("method") for message in newer.received][-2:], ["notifications/initialized", "tools/call"]
        )

        newer.close()
        os.remove(newer.token_path)
        self.assertEqual(json.loads(relay.handle(tool_call(3)))["result"], {"engine": "older"})
        self.assertEqual(older.received[-1]["id"], 3)

    def test_a_relay_given_a_port_talks_only_to_that_engine(self):
        chosen = self.start_engine("chosen", 1000)
        self.start_engine("newest", 2000)
        relay = plana_mcp.Relay(self.directory, chosen.port, port_token=chosen.token)
        self.assertEqual(json.loads(relay.handle(tool_call(1)))["result"], {"engine": "chosen"})
        chosen.close()
        called = json.loads(relay.handle(tool_call(2)))["result"]
        self.assertEqual(called["structuredContent"]["error"], f"no PlanaEngine answers on port {chosen.port}")
        self.assertTrue(os.path.exists(chosen.token_path))

    def test_a_relay_given_a_port_and_token_needs_no_announced_engine(self):
        chat = self.start_engine("chat", 1000)
        os.remove(chat.token_path)
        relay = plana_mcp.Relay(self.directory, chat.port, port_token=chat.token)
        self.assertEqual(json.loads(relay.handle(tool_call(1)))["result"], {"engine": "chat"})
        self.assertTrue(json.loads(plana_mcp.Relay(self.directory).handle(tool_call(2)))["result"]["isError"])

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
        self.assertEqual([message.get("method") for message in engine.received], ["tools/call"])


FAKE_STDIO_ENGINE = """
import json, sys
for line in sys.stdin:
    message = json.loads(line)
    if "id" in message:
        answer = {"jsonrpc": "2.0", "id": message["id"], "result": {"content": [{"type": "text", "text": "own"}]}}
        sys.stdout.write(json.dumps(answer) + "\\n")
        sys.stdout.flush()
"""


class FakeOwnEngineRelay(plana_mcp.Relay):
    """Starts a Python stand-in for the engine's --mcp mode in place of the built executable."""

    def own_engine_command(self, executable):
        return [sys.executable, "-c", FAKE_STDIO_ENGINE, executable]


class SessionEngineTest(unittest.TestCase):
    """Parallel agent sessions: each holds one engine, and starts its own when none is free."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = os.path.join(self.temporary.name, "agent")
        os.makedirs(self.directory)
        self.checkout = os.path.join(self.temporary.name, "checkout")
        self.executable = os.path.join(self.checkout, "build", "windows-debug", "bin", "plana.exe")
        os.makedirs(os.path.dirname(self.executable))
        os.makedirs(os.path.join(self.checkout, "engine"))
        self.write_source(1000)
        open(self.executable, "w", encoding="utf-8").close()
        self.write_build_start(2000)
        self.engines = []
        self.relays = []

    def tearDown(self):
        for relay in self.relays:
            relay.close()
        for engine in self.engines:
            engine.close()
        self.temporary.cleanup()

    def write_build_start(self, start_sec):
        with open(self.executable + ".built", "w", encoding="utf-8") as handle:
            handle.write(f"{start_sec}.25\n")

    def write_source(self, modified_sec):
        path = os.path.join(self.checkout, "engine", "Runtime.cpp")
        open(path, "w", encoding="utf-8").close()
        os.utime(path, (modified_sec, modified_sec))

    def start_engine(self, name, modified_sec, executable=None, port=0):
        engine = FakeEngine(
            self.directory, name, modified_sec, self.executable if executable is None else executable, port
        )
        self.engines.append(engine)
        return engine

    def relay(self, port=None, max_own_engines=plana_mcp.DEFAULT_MAX_OWN_ENGINES, port_token=""):
        relay = FakeOwnEngineRelay(self.directory, port, self.checkout, max_own_engines, port_token)
        self.relays.append(relay)
        return relay

    def test_a_second_session_starts_its_own_engine_and_ends_it_with_the_session(self):
        self.start_engine("window", 1000)
        first, second = self.relay(), self.relay()
        self.assertEqual(json.loads(first.handle(tool_call(1)))["result"], {"engine": "window"})

        content = json.loads(second.handle(tool_call(2)))["result"]["content"]
        self.assertEqual(content[0]["text"], "own")
        self.assertIn("another agent session holds the running engine", content[1]["text"])
        self.assertEqual(len(json.loads(second.handle(tool_call(3)))["result"]["content"]), 1)
        engine = second.own_engine
        self.assertTrue(os.path.isdir(engine.saves))

        second.close()
        self.assertIsNotNone(engine.process.poll())
        self.assertFalse(os.path.exists(engine.saves))
        self.assertEqual(json.loads(first.handle(tool_call(4)))["result"], {"engine": "window"})

    def test_opening_a_session_holds_no_engine(self):
        window = self.start_engine("window", 1000)
        idle = self.relay()
        initialize = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
        self.assertIn("result", json.loads(idle.handle(initialize)))
        self.assertIn(
            "result", json.loads(idle.handle(json.dumps({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})))
        )
        self.assertIsNone(window.holder)
        self.assertEqual(json.loads(self.relay().handle(tool_call(3)))["result"], {"engine": "window"})

    def test_an_engine_is_free_again_once_its_session_ends(self):
        self.start_engine("window", 1000)
        first = self.relay()
        self.assertEqual(json.loads(first.handle(tool_call(1)))["result"], {"engine": "window"})
        first.close()
        later = self.relay()
        for _ in range(100):
            answer = json.loads(later.handle(tool_call(2)))["result"]
            if answer == {"engine": "window"}:
                break
            later.close()
            time.sleep(0.02)
        self.assertEqual(answer, {"engine": "window"})

    def test_an_engine_built_in_another_checkout_is_left_alone(self):
        elsewhere = self.start_engine("elsewhere", 1000, os.path.join(self.temporary.name, "other", "plana.exe"))
        content = json.loads(self.relay().handle(tool_call(1)))["result"]["content"]
        self.assertEqual(content[0]["text"], "own")
        self.assertIn("built in another checkout", content[1]["text"])
        self.assertEqual(elsewhere.received, [])
        self.assertIsNone(elsewhere.holder)

    def test_an_out_of_date_build_is_not_started(self):
        self.start_engine("window", 1000)
        self.relay().handle(tool_call(1))
        self.write_build_start(500)
        called = json.loads(self.relay().handle(tool_call(2)))["result"]
        self.assertTrue(called["isError"])
        self.assertIn("is older than", called["structuredContent"]["error"])
        self.assertIn("build it first", called["structuredContent"]["error"])

    def test_sessions_start_at_most_the_limit_of_engines(self):
        self.start_engine("window", 1000)
        self.relay().handle(tool_call(1))
        taken = plana_mcp.FileLock.try_acquire(os.path.join(self.directory, "own_engine_1.lock"))
        try:
            called = json.loads(self.relay(max_own_engines=1).handle(tool_call(2)))["result"]
        finally:
            taken.release()  # before tearDown deletes the folder: Windows cannot delete an open file
        self.assertIn("PLANA_MCP_MAX_OWN_ENGINES", called["structuredContent"]["error"])

    def test_a_session_whose_engine_closed_takes_another_free_one(self):
        window = self.start_engine("window", 1000)
        self.start_engine("other window", 500)
        held = self.relay()
        self.assertEqual(json.loads(held.handle(tool_call(1)))["result"], {"engine": "window"})
        window.close()
        os.remove(window.token_path)
        self.assertEqual(json.loads(held.handle(tool_call(2)))["result"], {"engine": "other window"})

    def test_a_call_that_ends_its_engine_is_not_sent_to_another(self):
        window = self.start_engine("window", 1000)
        other = self.start_engine("other window", 500)
        window.dies_during_calls = True
        session = self.relay()
        called = json.loads(session.handle(tool_call(1)))["result"]
        self.assertTrue(called["isError"])
        self.assertIn("ended during this call", called["structuredContent"]["error"])
        self.assertEqual(other.received, [])
        os.remove(window.token_path)
        self.assertEqual(json.loads(session.handle(tool_call(2)))["result"], {"engine": "other window"})

    def test_the_held_engine_is_found_again_on_its_port_after_a_restart(self):
        self.start_engine("someone else's", 2000)
        self.relay().handle(tool_call(3))
        held = self.relay()
        window = self.start_engine("window", 3000)
        self.assertEqual(json.loads(held.handle(tool_call(4)))["result"], {"engine": "window"})
        window.close()
        called = json.loads(held.handle(tool_call(5)))["result"]
        self.assertIn("does not answer", called["structuredContent"]["error"])
        self.assertIsNone(held.own_engine)
        restarted = self.start_engine("restarted", 3000, port=window.port)
        self.assertEqual(json.loads(held.handle(tool_call(6)))["result"], {"engine": "restarted"})
        self.assertIsNotNone(restarted.holder)

    def test_a_relay_given_a_port_uses_that_engine_even_while_another_session_holds_it(self):
        chat = self.start_engine("editor", 1000)
        self.assertEqual(json.loads(self.relay().handle(tool_call(1)))["result"], {"engine": "editor"})
        in_chat = self.relay(chat.port, port_token=chat.token)
        self.assertEqual(json.loads(in_chat.handle(tool_call(2)))["result"], {"engine": "editor"})


if __name__ == "__main__":
    unittest.main()
