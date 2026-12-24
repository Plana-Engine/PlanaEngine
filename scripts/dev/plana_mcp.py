#!/usr/bin/env python3
"""The engine's MCP server for agent sessions: a relay between MCP on stdin/stdout and a running engine's agent server
(127.0.0.1, newline-delimited JSON-RPC), which answers MCP itself. Agent sessions opened in this repository start it
(.mcp.json for Claude Code, .gemini/settings.json, .codex/config.toml), and the Editor AI chat starts it with
--port and the token of its own server, which is not announced. It holds no engine
file open, so builds can relink plana while a session is open.

Without --port, tool calls go to the newest engine or game running in a window on this machine that was built in this
checkout and that no other agent session holds; a session holds its engine until it ends, also through an Editor
rebuild-and-restart. When every running engine is held or built elsewhere, the session starts its own: the same
executable from this checkout's build folder, without a window (--mcp), saving to a temporary folder, ended with the
session (at most PLANA_MCP_MAX_OWN_ENGINES of them at once, default 3). Running engines announce themselves with a
`<port>.token` file in the agent token directory (the rules of GetDefaultAgentTokenDirectory in
engine/agent/src/AgentAuth.cpp); the relay sends that token in `agent.auth` first. While no engine runs,
initialize and tools/list are answered from the catalog the newest started engine wrote there (mcp_catalog.json),
and a tool call says how to start one.

    python -B scripts/dev/plana_mcp.py               # agents start it, people do not
    python -B scripts/dev/plana_mcp.py --port 51234  # only that port, token in PLANA_AGENT_TOKEN (Editor AI chat)
"""

import argparse
import glob
import json
import os
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time

DEFAULT_PROTOCOL_VERSION = "2024-11-05"
CATALOG_FILE_NAME = "mcp_catalog.json"
CONNECT_TIMEOUT_SEC = 2.0
CATALOG_METHODS = ("initialize", "tools/list", "ping")
ENGINE_HELD_CODE = -32002  # agent.auth with "claim": another agent session holds the engine
DEFAULT_MAX_OWN_ENGINES = 3
OWN_ENGINE_EXIT_WAIT_SEC = 10.0
# While the engine a session holds is gone for less than this (an Editor rebuild-and-restart), the session does not
# start its own.
HELD_ENGINE_RESTART_SEC = 15 * 60
REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SOURCE_FOLDERS = ("engine", "tools", "games")
SOURCE_EXTENSIONS = (".cpp", ".h", ".hpp", ".inl", ".cmake")
NO_ENGINE_TEXT = (
    "no running PlanaEngine: open the engine or a game in a window (plana --window, --editor or the launcher), "
    "then call again (running engines announce themselves in {directory})"
)
CALL_LOST_TEXT = (
    "the engine ended during this call, which may or may not have been carried out; it was not sent again. Look at the "
    "current state, then call again"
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


class EngineHeldError(Exception):
    """Another agent session holds the engine."""


def is_inside(path, folder):
    path, folder = os.path.normcase(os.path.realpath(path)), os.path.normcase(os.path.realpath(folder))
    try:
        return os.path.commonpath([path, folder]) == folder
    except ValueError:  # another drive
        return False


class FileLock:
    """An OS lock on a file, held until release() or this process ends however it ends. The file stays, so two
    processes never lock two files of one name."""

    def __init__(self, handle):
        self.handle = handle

    @staticmethod
    def try_acquire(path):
        """The lock, or None while another process holds it."""
        os.makedirs(os.path.dirname(path), exist_ok=True)
        handle = open(path, "a+b")
        try:
            if os.name == "nt":
                import msvcrt

                handle.seek(0)
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            handle.close()
            return None
        return FileLock(handle)

    def release(self):
        self.handle.close()


def newest_source(repo_root):
    """(mtime, path) of the newest C++ or CMake source in engine/, tools/ and games/; (0, "") when there is none."""
    newest = (0.0, "")
    for folder in SOURCE_FOLDERS:
        for directory, _, names in os.walk(os.path.join(repo_root, folder)):
            for name in names:
                if name.endswith(SOURCE_EXTENSIONS) or name == "CMakeLists.txt":
                    path = os.path.join(directory, name)
                    try:
                        newest = max(newest, (os.path.getmtime(path), path))
                    except OSError:
                        continue
    return newest


def build_start_sec(executable):
    """When the last build that finished this executable started (cmake/BuildRecord.cmake); 0 when none says so."""
    try:
        return float(read_text(executable + ".built"))
    except ValueError:
        return 0.0


def find_own_executable(repo_root, running_executable):
    """This checkout's build of the executable another session's engine runs (plana when unknown): the one in the
    same preset folder, else the newest. (path, None) or (None, why not)."""
    name = os.path.basename(running_executable) if running_executable else ("plana.exe" if os.name == "nt" else "plana")
    found = glob.glob(os.path.join(repo_root, "build", "*", "bin", name))
    if not found:
        return None, f"no {name} in {os.path.join(repo_root, 'build')}; build it first (cmake --build build/<preset>)"
    running_preset = (
        os.path.basename(os.path.dirname(os.path.dirname(running_executable))) if running_executable else ""
    )
    same_preset = [path for path in found if os.path.basename(os.path.dirname(os.path.dirname(path))) == running_preset]
    executable = max(same_preset or found, key=build_start_sec)
    source_sec, source = newest_source(repo_root)
    if source_sec > build_start_sec(executable):
        preset = os.path.basename(os.path.dirname(os.path.dirname(executable)))
        return None, (
            f"{executable} is older than {os.path.relpath(source, repo_root)}; build it first "
            f"(cmake --build build/{preset})"
        )
    return executable, None


def tie_to_this_process(process):
    """Ends process with this one, even when this one is killed (Windows: a job object; Linux: the launch sets the
    parent-death signal)."""
    if os.name != "nt":
        return
    import ctypes
    from ctypes import wintypes

    class JobLimits(ctypes.Structure):
        _fields_ = [
            ("PerProcessUserTimeLimit", ctypes.c_int64),
            ("PerJobUserTimeLimit", ctypes.c_int64),
            ("LimitFlags", wintypes.DWORD),
            ("MinimumWorkingSetSize", ctypes.c_size_t),
            ("MaximumWorkingSetSize", ctypes.c_size_t),
            ("ActiveProcessLimit", wintypes.DWORD),
            ("Affinity", ctypes.c_size_t),
            ("PriorityClass", wintypes.DWORD),
            ("SchedulingClass", wintypes.DWORD),
        ]

    class IoCounters(ctypes.Structure):
        _fields_ = [
            (name, ctypes.c_uint64) for name in ("Reads", "Writes", "Others", "ReadBytes", "WriteBytes", "OtherBytes")
        ]

    class ExtendedLimits(ctypes.Structure):
        _fields_ = [
            ("BasicLimitInformation", JobLimits),
            ("IoInfo", IoCounters),
            ("ProcessMemoryLimit", ctypes.c_size_t),
            ("JobMemoryLimit", ctypes.c_size_t),
            ("PeakProcessMemoryUsed", ctypes.c_size_t),
            ("PeakJobMemoryUsed", ctypes.c_size_t),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateJobObjectW.restype = wintypes.HANDLE
    kernel32.OpenProcess.restype = wintypes.HANDLE
    job = kernel32.CreateJobObjectW(None, None)
    limits = ExtendedLimits()
    limits.BasicLimitInformation.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    extended_limit_information = 9
    kernel32.SetInformationJobObject(
        wintypes.HANDLE(job), extended_limit_information, ctypes.byref(limits), ctypes.sizeof(limits)
    )
    handle = kernel32.OpenProcess(0x0101, False, process.pid)  # PROCESS_TERMINATE | PROCESS_SET_QUOTA
    kernel32.AssignProcessToJobObject(wintypes.HANDLE(job), wintypes.HANDLE(handle))
    kernel32.CloseHandle(wintypes.HANDLE(handle))
    # The job's handle stays open until this process ends, which closes it and so ends the engine.


def end_with_parent():
    """Linux: the child gets SIGTERM when the relay that started it dies."""
    try:
        import ctypes
        import signal

        ctypes.CDLL("libc.so.6", use_errno=True).prctl(1, signal.SIGTERM)  # PR_SET_PDEATHSIG
    except OSError:
        pass


class OwnEngine:
    """An engine this session started: the MCP stdio server of an executable built in this checkout."""

    def __init__(self, executable, command, repo_root):
        """command: how to start executable; --save-dir is added."""
        self.executable = executable
        self.saves = tempfile.mkdtemp(prefix="plana_mcp_saves_")
        self.log = open(os.path.join(self.saves, "engine.log"), "wb")
        self.closed = False
        self.process = subprocess.Popen(
            command + ["--save-dir", self.saves],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self.log,
            cwd=repo_root,
            preexec_fn=end_with_parent if sys.platform.startswith("linux") else None,
            creationflags=0x08000000 if os.name == "nt" else 0,  # CREATE_NO_WINDOW
        )
        tie_to_this_process(self.process)

    def send(self, line):
        self.process.stdin.write(line.encode("utf-8") + b"\n")
        self.process.stdin.flush()

    def receive(self):
        line = self.process.stdout.readline()
        if not line:
            raise ConnectionError("the engine this session started has ended")
        return line.decode("utf-8").strip()

    def has_ended(self):
        return self.process.poll() is not None

    def close(self):
        """Ends the engine: closing its input ends --mcp; one that hangs is killed."""
        if self.closed:
            return
        self.closed = True
        try:
            self.process.stdin.close()
        except OSError:
            pass
        try:
            self.process.wait(timeout=OWN_ENGINE_EXIT_WAIT_SEC)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()
        self.process.stdout.close()
        self.log.close()
        shutil.rmtree(self.saves, ignore_errors=True)


class EngineConnection:
    """One authenticated connection to an engine's agent server."""

    def __init__(self, port):
        """Opens the connection; OSError when nothing listens on port."""
        self.socket = socket.create_connection(("127.0.0.1", port), timeout=CONNECT_TIMEOUT_SEC)
        self.socket.settimeout(None)
        self.reader = self.socket.makefile("rb")

    def authenticate(self, token, claim):
        """The engine's executable path ("" from an engine that does not say). EngineHeldError when claim is set and
        another agent session holds the engine."""
        params = {"token": token, "claim": True} if claim else {"token": token}
        answer = self.call({"jsonrpc": "2.0", "id": "plana_mcp_auth", "method": "agent.auth", "params": params})
        result = answer.get("result") if isinstance(answer, dict) else None
        if isinstance(result, dict) and result.get("authenticated"):
            return str(result.get("executable") or "")
        self.close()
        if isinstance(answer, dict) and (answer.get("error") or {}).get("code") == ENGINE_HELD_CODE:
            raise EngineHeldError()
        raise ConnectionError("agent authentication rejected: " + json.dumps(answer))

    def send(self, line):
        self.socket.sendall(line.encode("utf-8") + b"\n")

    def receive(self):
        """The next answer line as the engine wrote it."""
        line = self.reader.readline()
        if not line:
            raise ConnectionError("the engine closed the connection")
        return line.decode("utf-8").strip()

    def has_ended(self):
        """True once the engine closed the connection; it writes nothing between calls, so only the end is readable."""
        readable, _, _ = select.select([self.socket], [], [], 0)
        if not readable:
            return False
        try:
            return not self.socket.recv(1, socket.MSG_PEEK)
        except OSError:
            return True

    def call(self, message):
        self.send(json.dumps(message, separators=(",", ":")))
        return json.loads(self.receive())

    def close(self):
        try:
            self.reader.close()
            self.socket.close()
        except OSError:
            pass


def add_notice(answer, notice):
    """A tool call's answer with notice as one more text item, so the agent learns where its calls go."""
    try:
        parsed = json.loads(answer)
    except ValueError:
        return answer
    content = (parsed.get("result") or {}).get("content") if isinstance(parsed, dict) else None
    if not isinstance(content, list):
        return answer
    content.append({"type": "text", "text": notice})
    return json.dumps(parsed, separators=(",", ":"))


class Relay:
    def __init__(
        self, directory, port=None, repo_root=REPO_ROOT, max_own_engines=DEFAULT_MAX_OWN_ENGINES, port_token=""
    ):
        self.directory = directory
        self.port = port  # --port: only that engine, never one of its own
        self.port_token = port_token
        self.repo_root = repo_root
        self.max_own_engines = max_own_engines
        self.held_port = None  # the window engine this session holds, found again on that port after a restart
        self.held_lost_sec = None  # when the held engine stopped answering
        self.connection = None
        self.own_engine = None
        self.own_engine_slot = None
        self.own_engine_notice = ""
        self.engine_error = ""

    def connect(self):
        """Connects to the engine on --port, the engine this session holds, a free running one or one of its own;
        False when none answers."""
        if self.connection is not None:
            return True
        self.engine_error = ""
        if self.port:
            return (
                self.connect_to_port(self.port, claim=True) is not None
                or self.connect_to_port(self.port, claim=False) is not None
            )
        if self.own_engine is not None:
            executable = self.own_engine.executable
            self.own_engine.close()
            self.own_engine = None
            return self.start_own_engine(executable, "the engine this session started had ended")
        if self.held_port and self.connect_to_held_engine():
            return True
        connected, running_executable, why_not_free = self.connect_to_free_engine()
        if connected:
            return True
        if self.held_port:
            if time.monotonic() - self.held_lost_sec < HELD_ENGINE_RESTART_SEC:
                self.engine_error = (
                    f"the engine this session holds (port {self.held_port}) does not answer; an Editor "
                    "rebuild-and-restart brings it back on that port, so call again once it is up"
                )
                return False
            self.held_port = None
            self.held_lost_sec = None
        return bool(why_not_free) and self.start_own_engine(running_executable, why_not_free)

    def connect_to_held_engine(self):
        """True once the engine on held_port answers again; else notes since when it is lost."""
        try:
            if self.connect_to_port(self.held_port, claim=True) is not None:
                self.held_lost_sec = None
                return True
        except EngineHeldError:
            pass
        if self.held_lost_sec is None:
            self.held_lost_sec = time.monotonic()
        return False

    def connect_to_free_engine(self):
        """Holds the first running engine of this checkout that no other session holds. Returns whether it did, and
        otherwise the executable of a running engine and why none could be held ("" when none runs)."""
        held_executable = None
        built_elsewhere = None
        for port in announced_ports(self.directory):
            try:
                executable = self.connect_to_port(port, claim=True, remove_stale=True)
            except EngineHeldError:
                held_executable = held_executable or self.peek_executable(port)
                continue
            if executable is None:
                continue
            if executable and not is_inside(executable, self.repo_root):
                self.connection.close()
                self.connection = None
                built_elsewhere = built_elsewhere or executable
                continue
            self.held_port = port
            self.held_lost_sec = None
            return True, "", ""
        if held_executable is not None:
            reason = "another agent session holds the running engine"
            return False, held_executable or built_elsewhere or "", reason
        if built_elsewhere:
            reason = f"the running engine was built in another checkout ({built_elsewhere})"
            return False, built_elsewhere, reason
        return False, "", ""

    def connect_to_port(self, port, claim, remove_stale=False):
        """The engine's executable path ("" when it does not say) once connected, None when it does not answer.
        EngineHeldError from a held engine when claim is set and the port is not --port."""
        token_path = os.path.join(self.directory, f"{port}.token")
        token = self.port_token if port == self.port else read_text(token_path)
        if not token:
            return None
        try:
            connection = EngineConnection(port)
        except OSError:
            # Nothing listens: a crashed engine left the file (an engine writes it only once it listens). Removing it
            # spares the next search the refused connection, which takes seconds on Windows.
            if remove_stale:
                try:
                    os.remove(token_path)
                except OSError:
                    pass
            return None
        try:
            executable = connection.authenticate(token, claim)
        except EngineHeldError:
            if port == self.port:
                return None
            raise
        except (OSError, ValueError):
            connection.close()
            return None
        self.connection = connection
        return executable

    def peek_executable(self, port):
        """The executable of the engine on port, read without holding it."""
        try:
            executable = self.connect_to_port(port, claim=False)
        except EngineHeldError:
            return ""
        if self.connection is not None:
            self.connection.close()
            self.connection = None
        return executable or ""

    def start_own_engine(self, running_executable, reason):
        """Starts an engine for this session alone; False (and engine_error) when it cannot."""
        if self.own_engine_slot is None:
            for number in range(1, self.max_own_engines + 1):
                slot = FileLock.try_acquire(os.path.join(self.directory, f"own_engine_{number}.lock"))
                if slot is not None:
                    self.own_engine_slot = slot
                    break
            else:
                self.engine_error = (
                    f"{reason}, and {self.max_own_engines} agent sessions already run their own engine "
                    "(PLANA_MCP_MAX_OWN_ENGINES); end one, or call again later"
                )
                return False
        executable, why_not = find_own_executable(self.repo_root, running_executable)
        if executable is None:
            self.engine_error = f"{reason}, and this session cannot start its own engine: {why_not}"
            self.release_own_engine_slot()
            return False
        try:
            self.own_engine = OwnEngine(executable, self.own_engine_command(executable), self.repo_root)
        except OSError as error:
            self.engine_error = f"{reason}, and {executable} did not start: {error}"
            self.release_own_engine_slot()
            return False
        self.connection = self.own_engine
        self.own_engine_notice = (
            f"{reason}, so this session started its own engine ({os.path.basename(executable)}, no window, saves in "
            "a temporary folder, ends with this session)"
        )
        return True

    def own_engine_command(self, executable):
        """No window: --mcp serves MCP on stdio; --render keeps captures working."""
        return [executable, "--mcp", "--render"]

    def close(self):
        """Ends what this session holds: the connection, and the engine it started."""
        if self.connection is not None and self.connection is not self.own_engine:
            self.connection.close()
        self.connection = None
        if self.own_engine is not None:
            self.own_engine.close()
            self.own_engine = None
        self.release_own_engine_slot()

    def release_own_engine_slot(self):
        if self.own_engine_slot is not None:
            self.own_engine_slot.release()
            self.own_engine_slot = None

    def forward(self, line, expects_answer):
        """Sends one message to the engine and returns its answer line ("" for a notification); None and engine_error
        when no engine answered. An engine that ended since the last message is looked for again. One that ends during
        the call may have carried it out, so the message is not sent a second time."""
        if self.connection is not None and self.connection.has_ended():
            self.drop_connection()
        if not self.connect():
            return None
        try:
            self.connection.send(line)
            return self.connection.receive() if expects_answer else ""
        except OSError:
            self.drop_connection()
            self.engine_error = CALL_LOST_TEXT
            return None

    def drop_connection(self):
        self.connection.close()
        self.connection = None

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
            if self.engine_error:
                error = {"error": self.engine_error}
            elif self.port:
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
        method = str(message.get("method") or "")
        if self.connection is None and (method in CATALOG_METHODS or method.startswith("notifications/")):
            # Opening a session takes no engine: only a session that calls a tool holds one.
            return self.answer_without_engine(message)
        expects_answer = "id" in message
        answer = self.forward(line, expects_answer)
        if answer is None:
            return self.answer_without_engine(message)
        if answer and self.own_engine_notice and method == "tools/call":
            answer = add_notice(answer, self.own_engine_notice)
            self.own_engine_notice = ""
        return answer or None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, help="relay only to the engine on this port")
    options = parser.parse_args(argv)
    maximum = int(os.environ.get("PLANA_MCP_MAX_OWN_ENGINES") or DEFAULT_MAX_OWN_ENGINES)
    port_token = os.environ.get("PLANA_AGENT_TOKEN", "")
    if options.port and not port_token:
        parser.error("--port needs the token of that engine in PLANA_AGENT_TOKEN")
    relay = Relay(agent_token_directory(), options.port, max_own_engines=maximum, port_token=port_token)
    try:
        for raw in sys.stdin.buffer:
            line = raw.decode("utf-8").strip()
            if not line:
                continue
            answer = relay.handle(line)
            if answer:
                sys.stdout.buffer.write(answer.encode("utf-8") + b"\n")
                sys.stdout.buffer.flush()
    finally:
        relay.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
