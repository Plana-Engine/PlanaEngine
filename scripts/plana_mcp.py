#!/usr/bin/env python3
"""The engine's MCP server for agent sessions: a relay between MCP on stdin/stdout and a running engine's agent server
(127.0.0.1, newline-delimited JSON-RPC), which answers MCP itself. Agent sessions opened in this repository start it
(.mcp.json for Claude Code, .gemini/settings.json, .codex/config.toml), and the DevTools AI chat starts it with
--port. It holds no engine file open, so builds can relink plana while a session is open.

Without --port, tool calls go to the newest engine or game running in a window on this machine, found again after it
restarts. Running engines announce themselves with a `<port>.token` file in the agent token directory (the rules of
GetDefaultAgentTokenDirectory in engine/agent/src/AgentAuth.cpp); the relay sends that token in `agent.auth` first.
While no engine runs, initialize and tools/list are answered from the catalog the newest started engine wrote there
(mcp_catalog.json), and a tool call says how to start one.

    python -B scripts/plana_mcp.py               # agents start it, people do not
    python -B scripts/plana_mcp.py --port 51234  # only the engine on that port (DevTools AI chat)
"""

import argparse
import json
import os
import socket
import sys
import tempfile

DEFAULT_PROTOCOL_VERSION = "2024-11-05"
CATALOG_FILE_NAME = "mcp_catalog.json"
CONNECT_TIMEOUT_SEC = 2.0
NO_ENGINE_TEXT = (
    "no running PlanaEngine: open the engine or a game in a window (plana --window, --devtools or the launcher), "
    "then call again (running engines announce themselves in {directory})"
)


def agent_token_directory(environment=None):
    """The directory running engines write `<port>.token` to, as GetDefaultAgentTokenDirectory finds it."""
    environment = os.environ if environment is None else environment
    if environment.get("PLANA_AGENT_TOKEN_DIR"):
        return environment["PLANA_AGENT_TOKEN_DIR"]
    if os.name == "nt":
        if environment.get("LOCALAPPDATA"):
            return os.path.join(environment["LOCALAPPDATA"], "PlanaEngine", "agent")
    else:
        if environment.get("XDG_RUNTIME_DIR"):
            return os.path.join(environment["XDG_RUNTIME_DIR"], "plana", "agent")
        if environment.get("HOME"):
            return os.path.join(environment["HOME"], ".local", "state", "plana", "agent")
    return os.path.join(tempfile.gettempdir(), "plana_agent")


def announced_ports(directory):
    """Ports of the engines whose token files are in directory, the newest file first."""
    found = []
    try:
        names = os.listdir(directory)
    except OSError:
        return []
    for name in names:
        stem, extension = os.path.splitext(name)
        if extension != ".token" or not stem.isdigit() or not 0 < int(stem) < 65536:
            continue
        try:
            found.append((os.path.getmtime(os.path.join(directory, name)), int(stem)))
        except OSError:
            continue
    return [port for _, port in sorted(found, reverse=True)]


def read_text(path):
    try:
        with open(path, encoding="utf-8") as handle:
            return handle.read().strip()
    except OSError:
        return ""


def read_catalog(directory):
    """The newest started engine's {instructions, tools}; empty when no engine has written one."""
    try:
        with open(os.path.join(directory, CATALOG_FILE_NAME), encoding="utf-8") as handle:
            catalog = json.load(handle)
    except (OSError, ValueError):
        return {}
    return catalog if isinstance(catalog, dict) else {}


class EngineConnection:
    """One authenticated connection to an engine's agent server."""

    def __init__(self, port):
        """Opens the connection; OSError when nothing listens on port."""
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=CONNECT_TIMEOUT_SEC)
        # Tool calls may run long (stepping, captures); only connecting is timed.
        self.socket.settimeout(None)
        self.reader = self.socket.makefile("rb")

    def authenticate(self, token):
        answer = self.call(
            {"jsonrpc": "2.0", "id": "plana_mcp_auth", "method": "agent.auth", "params": {"token": token}}
        )
        if not isinstance(answer, dict) or not (answer.get("result") or {}).get("authenticated"):
            self.close()
            raise ConnectionError("agent authentication rejected: " + json.dumps(answer))

    def send(self, line):
        self.socket.sendall(line.encode("utf-8") + b"\n")

    def receive(self):
        """The next answer line as the engine wrote it."""
        line = self.reader.readline()
        if not line:
            raise ConnectionError("the engine closed the connection")
        return line.decode("utf-8").strip()

    def call(self, message):
        self.send(json.dumps(message, separators=(",", ":")))
        return json.loads(self.receive())

    def close(self):
        try:
            self.reader.close()
            self.socket.close()
        except OSError:
            pass


class Relay:
    def __init__(self, directory, port=None):
        self.directory = directory
        self.port = port
        self.connection = None

    def connect(self):
        """Connects to the engine on --port, else to the newest running one; False when none answers."""
        if self.connection is not None:
            return True
        for port in [self.port] if self.port else announced_ports(self.directory):
            token_path = os.path.join(self.directory, f"{port}.token")
            token = read_text(token_path)
            if not token:
                continue
            try:
                connection = EngineConnection(port)
            except OSError:
                # Nothing listens: a crashed engine left the file (an engine writes it only once it listens). Removing
                # it spares the next search the refused connection, which takes seconds on Windows.
                if not self.port:
                    try:
                        os.remove(token_path)
                    except OSError:
                        pass
                continue
            try:
                connection.authenticate(token)
            except (OSError, ValueError):
                continue
            self.connection = connection
            return True
        return False

    def forward(self, line, expects_answer):
        """Sends one message to the engine and returns its answer line (None for a notification). A connection that
        dropped (the engine restarted) is opened again once."""
        for attempt in range(2):
            if not self.connect():
                return None
            try:
                self.connection.send(line)
                return self.connection.receive() if expects_answer else ""
            except OSError:
                self.connection.close()
                self.connection = None
                if attempt == 1:
                    return None
        return None

    def answer_without_engine(self, message):
        """What the relay answers itself while no engine runs; None for a notification."""
        if "id" not in message:
            return None
        method = message.get("method")
        catalog = read_catalog(self.directory)
        if method == "initialize":
            params = message.get("params") or {}
            result = {
                "protocolVersion": params.get("protocolVersion", DEFAULT_PROTOCOL_VERSION),
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": {"name": "plana-engine", "version": "relay"},
                "instructions": catalog.get("instructions", ""),
            }
        elif method == "tools/list":
            result = {"tools": catalog.get("tools", [])}
        elif method == "ping":
            result = {}
        else:
            error = {"error": NO_ENGINE_TEXT.format(directory=self.directory)}
            if self.port:
                error = {"error": f"no PlanaEngine answers on port {self.port}"}
            result = {
                "isError": True,
                "content": [{"type": "text", "text": json.dumps(error, indent=2)}],
                "structuredContent": error,
            }
        return json.dumps({"jsonrpc": "2.0", "id": message["id"], "result": result}, separators=(",", ":"))

    def handle(self, line):
        """Answers one line from the MCP client; None when nothing is to be written back."""
        try:
            message = json.loads(line)
        except ValueError:
            return json.dumps({"jsonrpc": "2.0", "id": None, "error": {"code": -32700, "message": "JSON parse error"}})
        if not isinstance(message, dict):
            return self.forward(line, expects_answer=True) or None
        expects_answer = "id" in message
        answer = self.forward(line, expects_answer)
        if answer is None:
            return self.answer_without_engine(message)
        return answer or None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, help="relay only to the engine on this port")
    options = parser.parse_args(argv)
    relay = Relay(agent_token_directory(), options.port)
    for raw in sys.stdin.buffer:
        line = raw.decode("utf-8").strip()
        if not line:
            continue
        answer = relay.handle(line)
        if answer:
            sys.stdout.buffer.write(answer.encode("utf-8") + b"\n")
            sys.stdout.buffer.flush()
    return 0


if __name__ == "__main__":
    sys.exit(main())
