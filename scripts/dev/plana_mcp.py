#!/usr/bin/env python3
"""The engine's MCP server for agent sessions: a relay between MCP on stdin/stdout and a running engine's agent server
(127.0.0.1, newline-delimited JSON-RPC), which answers MCP itself. Agent sessions opened in this repository start it
(.mcp.json for Claude Code, .gemini/settings.json, .codex/config.toml); the Editor AI chat needs no relay, its agent
speaks HTTP with the engine. It holds no engine file open, so builds can relink plana while a session is open.

Tool calls go to the newest engine or game running in a window on this machine that was built in this
checkout and that no other agent session holds; a session holds its engine until it ends, also through an Editor
rebuild-and-restart. When every running engine is held or built elsewhere, the session starts its own: the same
executable from this checkout's build folder, without a window (--mcp), saving to a temporary folder (at most
PLANA_MCP_MAX_OWN_ENGINES of them at once, default 3). It ends with the session, and earlier once no tool call has used
it for the time set in Editor Preferences, because MCP never says that an agent has finished its work; the next call
then gets an engine again, with a notice that the earlier one's scene and unsaved changes are gone.

Running engines announce themselves with a `<port>.token` file in the agent token directory (the rules of
GetDefaultAgentTokenDirectory in engine/agent/src/AgentAuth.cpp); the relay sends that token in `agent.auth` first.
While no engine runs, initialize and tools/list are answered from the catalog the newest started engine wrote there
(mcp_catalog.json), and a tool call says how to start one.

    python -B scripts/dev/plana_mcp.py  # agents start it, people do not
"""

import argparse
import glob
import json
import os
import queue
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

DEFAULT_PROTOCOL_VERSION = "2024-11-05"
CATALOG_FILE_NAME = "mcp_catalog.json"
CONNECT_TIMEOUT_SEC = 2.0
CATALOG_METHODS = ("initialize", "tools/list", "ping")
ENGINE_HELD_CODE = -32002  # agent.auth with "claim": another agent session holds the engine
DEFAULT_MAX_OWN_ENGINES = 3
OWN_ENGINE_EXIT_WAIT_SEC = 10.0
IDLE_CHECK_SEC = 30.0
# EditorPreferences::IdleEngineExitMinutes, which the Editor writes only when it is not the default.
IDLE_EXIT_KEY = "idle_engine_exit_minutes"
DEFAULT_IDLE_EXIT_MINUTES = 15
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


def editor_preferences_file(environment=None):
    """The file the Editor keeps a person's settings in, as GetDefaultPreferencesFile finds it."""
    environment = os.environ if environment is None else environment
    if os.name == "nt":
        base = environment.get("LOCALAPPDATA", "")
    else:
        home = environment.get("HOME")
        base = environment.get("XDG_DATA_HOME") or (os.path.join(home, ".local", "share") if home else "")
    return os.path.join(base, "plana", "editor_preferences.json") if base else ""


def read_idle_exit_minutes(preferences_file):
    """After how many unused minutes an engine a session started ends; None for never (null in the file). The default
    when the file is missing or broken or does not say."""
    try:
        with open(preferences_file, encoding="utf-8") as handle:
            preferences = json.load(handle)
    except (OSError, ValueError):
        return DEFAULT_IDLE_EXIT_MINUTES
    if not isinstance(preferences, dict):
        return DEFAULT_IDLE_EXIT_MINUTES
    minutes = preferences.get(IDLE_EXIT_KEY, DEFAULT_IDLE_EXIT_MINUTES)
    if minutes is None or (type(minutes) is int and minutes > 0):
        return minutes
    return DEFAULT_IDLE_EXIT_MINUTES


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
        return float(read_text(executable + ".built").partition("\n")[0])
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
        self.last_use_sec = time.monotonic()  # when the last tool call ended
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
    """A tool call's answer with notice as one more text item, so the agent learns where its calls go; None when the
    answer has no place for it."""
    try:
        parsed = json.loads(answer)
    except ValueError:
        return None
    content = (parsed.get("result") or {}).get("content") if isinstance(parsed, dict) else None
    if not isinstance(content, list):
        return None
    content.append({"type": "text", "text": notice})
    return json.dumps(parsed, separators=(",", ":"))


class Relay:
    def __init__(
        self,
        directory,
        repo_root=REPO_ROOT,
        max_own_engines=DEFAULT_MAX_OWN_ENGINES,
        preferences_file="",
    ):
        self.directory = directory
        self.repo_root = repo_root
        self.max_own_engines = max_own_engines
        self.preferences_file = preferences_file
        self.held_port = None  # the window engine this session holds, found again on that port after a restart
        self.held_lost_sec = None  # when the held engine stopped answering
        self.connection = None
        self.own_engine = None
        self.own_engine_slot = None
        self.own_executable = ""  # what this session last started; it may start one again although no window is open
        # What the next answered tool call tells the agent.
        self.own_engine_notice = ""
        self.lost_engine_notice = ""
        self.engine_error = ""

    def connect(self):
        """Connects to the engine this session holds, a free running one or one of its own; False when none answers."""
        if self.connection is not None:
            return True
        self.engine_error = ""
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
        if not why_not_free and self.own_executable:
            running_executable, why_not_free = self.own_executable, "no engine runs in a window"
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
        token = read_text(token_path)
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
        self.own_executable = executable
        self.own_engine_notice = (
            f"{reason}, so this session started its own engine ({os.path.basename(executable)}, no window, saves in "
            "a temporary folder, ends with this session or when unused for long)"
        )
        return True

    def own_engine_command(self, executable):
        """No window: --mcp serves MCP on stdio; --render keeps captures working."""
        return [executable, "--mcp", "--render"]

    def end_own_engine(self, reason):
        """Ends the engine this session started; the first answer of the next one says so."""
        self.own_engine.close()
        self.own_engine = None
        self.connection = None
        self.release_own_engine_slot()
        self.own_engine_notice = ""
        self.lost_engine_notice = (
            f"this is a new connection to an engine: the one this session started earlier has ended ({reason}). The "
            "scene it had open and every change not saved to a file are gone, so open the scene again and redo what "
            "you still need"
        )

    def end_idle_engine(self):
        """Ends the engine this session started once it is unused for the time in Editor Preferences, read each time so
        that a change there counts at once."""
        if self.own_engine is None:
            return
        minutes = read_idle_exit_minutes(self.preferences_file)
        if minutes is not None and time.monotonic() - self.own_engine.last_use_sec >= minutes * 60:
            self.end_own_engine(f"unused for {minutes} min")

    def close(self):
        """Ends what this session holds: the connection, and the engine it started."""
        if self.own_engine is not None:
            self.end_own_engine("the session ended")
        elif self.connection is not None:
            self.connection.close()
            self.connection = None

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
        """Lets go of an engine that has ended."""
        if self.own_engine is not None:
            self.end_own_engine("it closed or crashed")
        else:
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
        if method == "tools/call":
            if self.own_engine is not None:
                self.own_engine.last_use_sec = time.monotonic()
            answer = self.tell_notices(answer)
        return answer or None

    def tell_notices(self, answer):
        """answer with the notices not told yet; they wait for the next one when it has no place for them."""
        notices = [notice for notice in (self.lost_engine_notice, self.own_engine_notice) if notice]
        told = add_notice(answer, "\n".join(notices)) if notices else None
        if told is None:
            return answer
        self.lost_engine_notice = ""
        self.own_engine_notice = ""
        return told


def queue_lines(stream, lines):
    """Puts every line of stream into lines, then None."""
    try:
        for line in stream:
            lines.put(line)
    finally:
        lines.put(None)


def serve(relay, client_input, client_output):
    """Answers the MCP client until its input ends. Only reading is on another thread: an engine is never found idle
    during a call."""
    lines = queue.Queue()
    threading.Thread(target=queue_lines, args=(client_input, lines), daemon=True).start()
    while True:
        try:
            raw = lines.get(timeout=IDLE_CHECK_SEC if relay.own_engine is not None else None)
        except queue.Empty:
            relay.end_idle_engine()
            continue
        if raw is None:
            return
        line = raw.decode("utf-8").strip()
        answer = relay.handle(line) if line else None
        if answer:
            client_output.write(answer.encode("utf-8") + b"\n")
            client_output.flush()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.parse_args(argv)
    maximum = int(os.environ.get("PLANA_MCP_MAX_OWN_ENGINES") or DEFAULT_MAX_OWN_ENGINES)
    relay = Relay(agent_token_directory(), max_own_engines=maximum, preferences_file=editor_preferences_file())
    try:
        serve(relay, sys.stdin.buffer, sys.stdout.buffer)
    finally:
        relay.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
