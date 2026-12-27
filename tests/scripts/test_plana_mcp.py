#!/usr/bin/env python3
"""Test for scripts/dev/plana_mcp.py (CTest `plana_plana_mcp_test`): the relay finds the newest running engine by its
token file, authenticates, passes lines through, finds an engine again after a restart, and answers from the catalog
while none runs. A session holds its engine, and starts its own when every running one is held or built elsewhere.
Engines here are fake agent servers; tools/agent/tests/all/server.rs checks that the real one answers MCP.
Standard library only."""

import json
import os
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import unittest.mock

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SCRIPT = os.path.join(ROOT, "scripts", "dev", "plana_mcp.py")
sys.path.insert(0, os.path.join(ROOT, "scripts", "dev"))
import plana_mcp  # noqa: E402


class FakeEngine:
    """An agent server that wants `agent.auth` with its token first, then answers every request with its name."""

    def __init__(self, directory, name, modified_sec, executable="", port=0, game=""):
        self.name = name
        self.token = "token-" + name
        self.executable = executable
        self.game = game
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
                    if params.get("Token") != self.token:
                        reply["error"] = {"code": -32001, "message": "invalid agent token"}
                    elif params.get("Claim") and self.holder is not None:
                        reply["error"] = {"code": plana_mcp.ENGINE_HELD_CODE, "message": "held"}
                    else:
                        authenticated = True
                        if params.get("Claim"):
                            self.holder = connection
                        reply["result"] = {"Authenticated": True, "Executable": self.executable, "Game": self.game}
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

    def test_the_idle_time_is_read_as_the_editor_writes_it(self):
        with open(os.path.join(ROOT, "tools", "editor", "src", "EditorPreferences.h"), encoding="utf-8") as handle:
            default = re.search(r"IdleEngineExitMinutes = (\d+);", handle.read())
        self.assertEqual(int(default.group(1)), plana_mcp.DEFAULT_IDLE_EXIT_MINUTES)
        with open(os.path.join(ROOT, "tools", "editor", "src", "EditorPreferences.cpp"), encoding="utf-8") as handle:
            self.assertIn(f'"{plana_mcp.IDLE_EXIT_KEY}"', handle.read())
        file = os.path.join("plana", "editor_preferences.json")
        if os.name == "nt":
            expected = os.path.join("local", file)
            self.assertEqual(plana_mcp.editor_preferences_file({"LOCALAPPDATA": "local"}), expected)
        else:
            expected = os.path.join("data", file)
            self.assertEqual(plana_mcp.editor_preferences_file({"XDG_DATA_HOME": "data", "HOME": "home"}), expected)
            expected = os.path.join("home", ".local", "share", file)
            self.assertEqual(plana_mcp.editor_preferences_file({"HOME": "home"}), expected)
        self.assertEqual(plana_mcp.editor_preferences_file({}), "")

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

    def own_engine_command(self, executable, game):
        return [sys.executable, "-c", FAKE_STDIO_ENGINE, executable]


class SessionEngineTest(unittest.TestCase):
    """Parallel agent sessions: each holds one engine, and starts its own when none is free."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.directory = os.path.join(self.temporary.name, "agent")
        os.makedirs(self.directory)
        self.checkout = os.path.join(self.temporary.name, "checkout")
        self.executable = os.path.join(self.checkout, "target", "debug", "plana.exe" if os.name == "nt" else "plana")
        os.makedirs(os.path.dirname(self.executable))
        os.makedirs(os.path.join(self.checkout, "engine"))
        source = os.path.join(self.checkout, "engine", "runtime.rs")
        open(source, "w", encoding="utf-8").close()
        os.utime(source, (1000, 1000))
        open(self.executable, "w", encoding="utf-8").close()
        self.set_build_time(2000)
        with open(os.path.splitext(self.executable)[0] + ".d", "w", encoding="utf-8") as handle:
            handle.write(f"{self.executable}: {source.replace(' ', chr(92) + ' ')}\n")
        self.preferences_file = os.path.join(self.temporary.name, "editor_preferences.json")
        self.engines = []
        self.relays = []

    def tearDown(self):
        for relay in self.relays:
            relay.close()
        for engine in self.engines:
            engine.close()
        self.temporary.cleanup()

    def set_build_time(self, built_sec):
        os.utime(self.executable, (built_sec, built_sec))

    def start_engine(self, name, modified_sec, executable=None, port=0, game=""):
        engine = FakeEngine(
            self.directory, name, modified_sec, self.executable if executable is None else executable, port, game
        )
        self.engines.append(engine)
        return engine

    def relay(self, max_own_engines=plana_mcp.DEFAULT_MAX_OWN_ENGINES):
        relay = FakeOwnEngineRelay(self.directory, self.checkout, max_own_engines, self.preferences_file)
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

    def test_an_own_engine_opens_the_game_of_the_running_one(self):
        self.start_engine("window", 1000, game="horror_sample")
        self.relay().handle(tool_call(1))
        session = self.relay()
        content = json.loads(session.handle(tool_call(2)))["result"]["content"]
        self.assertIn("horror_sample", content[1]["text"])
        self.assertEqual(session.last_own, plana_mcp.Engine(self.executable, "horror_sample"))
        command = plana_mcp.Relay(self.directory).own_engine_command("plana", "horror_sample")
        self.assertEqual(command, ["plana", "--mcp", "--game", "horror_sample"])
        self.assertEqual(plana_mcp.Relay(self.directory).own_engine_command("plana", ""), ["plana", "--mcp"])

    def test_an_own_engine_that_cannot_draw_runs_without_pictures(self):
        class CannotDraw(FakeOwnEngineRelay):
            def own_engine_command(self, executable, game):
                refuses = "import sys\nif sys.argv[1] == '--render': sys.exit('[ERROR] no graphics card')\n"
                return [sys.executable, "-c", refuses + FAKE_STDIO_ENGINE]

        self.start_engine("window", 1000)
        self.relay().handle(tool_call(1))
        session = CannotDraw(self.directory, self.checkout, 1, self.preferences_file)
        self.relays.append(session)
        content = json.loads(session.handle(tool_call(2)))["result"]["content"]
        self.assertEqual(content[0]["text"], "own")
        self.assertIn("without pictures because [ERROR] no graphics card", content[1]["text"])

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
        self.set_build_time(500)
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

    def relay_with_own_engine(self):
        """A session with an engine of its own that has answered one call, and the window engine another one holds."""
        window = self.start_engine("window", 1000)
        self.relay().handle(tool_call(1))
        session = self.relay()
        session.handle(tool_call(2))
        return session, window

    def set_idle_exit_minutes(self, minutes):
        with open(self.preferences_file, "w", encoding="utf-8") as handle:
            json.dump({"IdleEngineExitMinutes": minutes}, handle)

    def test_an_unused_own_engine_ends_and_the_next_call_says_what_is_gone(self):
        session, _ = self.relay_with_own_engine()
        engine = session.own_engine
        engine.last_use_sec -= 14 * 60
        session.end_idle_engine()
        self.assertIs(session.own_engine, engine)
        engine.last_use_sec -= 60
        session.end_idle_engine()
        self.assertIsNone(session.own_engine)
        self.assertIsNotNone(engine.process.poll())
        # It no longer counts against the engines all sessions may start.
        plana_mcp.FileLock.try_acquire(os.path.join(self.directory, "own_engine_1.lock")).release()

        content = json.loads(session.handle(tool_call(3)))["result"]["content"]
        self.assertEqual(content[0]["text"], "own")
        self.assertIn("unused for 15 min", content[1]["text"])
        self.assertIn("open the scene again", content[1]["text"])
        self.assertIn("another agent session holds the running engine", content[1]["text"])
        self.assertEqual(len(json.loads(session.handle(tool_call(4)))["result"]["content"]), 1)

    def test_only_tool_calls_count_as_use(self):
        session, _ = self.relay_with_own_engine()
        session.own_engine.last_use_sec -= 15 * 60
        session.handle(json.dumps({"jsonrpc": "2.0", "id": 3, "method": "ping"}))
        session.end_idle_engine()
        self.assertIsNone(session.own_engine)
        session.handle(tool_call(4))
        session.own_engine.last_use_sec -= 15 * 60
        session.handle(tool_call(5))
        session.end_idle_engine()
        self.assertIsNotNone(session.own_engine)

    def test_an_own_engine_starts_again_after_the_window_closed(self):
        session, window = self.relay_with_own_engine()
        session.own_engine.last_use_sec -= 15 * 60
        session.end_idle_engine()
        window.close()
        os.remove(window.token_path)
        self.set_build_time(500)
        called = json.loads(session.handle(tool_call(3)))["result"]
        self.assertIn("build it first", called["structuredContent"]["error"])
        self.set_build_time(2000)
        content = json.loads(session.handle(tool_call(4)))["result"]["content"]
        self.assertIn("unused for 15 min", content[1]["text"])
        self.assertIn("no engine runs in a window", content[1]["text"])

    def test_an_own_engine_that_crashed_is_reported_the_same_way(self):
        session, _ = self.relay_with_own_engine()
        session.own_engine.process.kill()
        session.own_engine.process.wait()
        content = json.loads(session.handle(tool_call(3)))["result"]["content"]
        self.assertIn("it closed or crashed", content[1]["text"])

    def test_an_engine_in_a_window_never_ends_idle(self):
        window = self.start_engine("window", 1000)
        session = self.relay()
        session.handle(tool_call(1))
        session.end_idle_engine()
        self.assertEqual(json.loads(session.handle(tool_call(2)))["result"], {"engine": "window"})
        self.assertIsNotNone(window.holder)

    def test_editor_preferences_set_the_idle_time(self):
        session, _ = self.relay_with_own_engine()
        session.own_engine.last_use_sec -= 24 * 60 * 60
        self.set_idle_exit_minutes(None)
        session.end_idle_engine()
        self.assertIsNotNone(session.own_engine)
        self.set_idle_exit_minutes(5)
        session.end_idle_engine()
        self.assertIsNone(session.own_engine)

    def test_a_missing_or_broken_preference_is_the_default(self):
        default = plana_mcp.DEFAULT_IDLE_EXIT_MINUTES
        self.assertEqual(plana_mcp.read_idle_exit_minutes(self.preferences_file), default)
        self.assertEqual(plana_mcp.read_idle_exit_minutes(""), default)
        for text in ("not json", "[]", "{}") + tuple(
            json.dumps({"IdleEngineExitMinutes": value}) for value in (0, -1, 1.5, True, "15")
        ):
            with open(self.preferences_file, "w", encoding="utf-8") as handle:
                handle.write(text)
            self.assertEqual(plana_mcp.read_idle_exit_minutes(self.preferences_file), default, text)

    def test_an_idle_engine_ends_while_the_client_stays_connected(self):
        session, _ = self.relay_with_own_engine()
        client_end, relay_end = socket.socketpair()
        with (
            unittest.mock.patch.object(plana_mcp, "IDLE_CHECK_SEC", 0.02),
            client_end,
            relay_end,
            client_end.makefile("rwb") as client,
            relay_end.makefile("rb") as relay_input,
            relay_end.makefile("wb") as relay_output,
        ):
            serving = threading.Thread(target=plana_mcp.serve, args=(session, relay_input, relay_output))
            serving.start()
            session.own_engine.last_use_sec -= 15 * 60
            for _ in range(500):
                if session.own_engine is None:
                    break
                time.sleep(0.02)
            self.assertIsNone(session.own_engine)
            client.write(tool_call(3).encode("utf-8") + b"\n")
            client.flush()
            self.assertIn("unused for 15 min", client.readline().decode("utf-8"))
            client_end.shutdown(socket.SHUT_WR)
            serving.join(timeout=10)
            self.assertFalse(serving.is_alive())


if __name__ == "__main__":
    unittest.main()
