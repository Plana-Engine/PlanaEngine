#!/usr/bin/env python3
"""Plays a game outside the checkout with an installed engine and changes its code while it runs.

    python3 -B trials/outside_game/try_game.py --engine <engine folder> --game <game folder> [--swaps 5] [--headless]

Prints a line for each step; the exit code is 1 when one fails. Linux needs a screen (xvfb-run) unless --headless.
"""

import argparse
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

WINDOWS = sys.platform == "win32"
PORT = 9471


class Engine:
    def __init__(self, engine: Path, arguments: list[str], environment: dict[str, str], work: Path):
        self.log_file = work / "engine.log"
        program = engine / ("plana.exe" if WINDOWS else "plana")
        tokens = work / "tokens"
        tokens.mkdir(exist_ok=True)
        environment = environment | {"PLANA_AGENT_TOKEN_DIR": str(tokens)}
        self.start = time.time()
        with self.log_file.open("wb") as log:
            self.process = subprocess.Popen(
                [program, *arguments, "--agent-port", str(PORT)], cwd=work, env=environment, stdout=log, stderr=log
            )
        token = tokens / f"{PORT}.token"
        while True:
            if self.process.poll() is not None:
                raise RuntimeError(f"ended with {self.process.returncode}:\n{self.log()[-3000:]}")
            if time.time() - self.start > 300:
                self.process.kill()
                raise RuntimeError(f"does not answer:\n{self.log()[-3000:]}")
            try:
                text = token.read_text(encoding="utf-8")
                self.socket = socket.create_connection(("127.0.0.1", PORT), 2)
                break
            except OSError:
                time.sleep(0.02)
        self.socket.settimeout(300)
        self.lines = self.socket.makefile("rwb")
        self.count = 0
        self.up = time.time() - self.start
        self.call("agent.auth", {"Token": json.loads(text)["Token"] if text.startswith("{") else text.strip()})

    def log(self) -> str:
        return self.log_file.read_text(encoding="utf-8", errors="replace")

    def call(self, method: str, parameters: dict | None = None) -> dict:
        self.count += 1
        request = {"jsonrpc": "2.0", "id": self.count, "method": method, "params": parameters or {}}
        self.lines.write((json.dumps(request) + "\n").encode())
        self.lines.flush()
        while line := self.lines.readline():
            answer = json.loads(line)
            if answer.get("id") == self.count:
                if "error" in answer:
                    raise RuntimeError(f"{method}: {answer['error']}")
                return answer["result"]
        raise RuntimeError(f"the engine closed:\n{self.log()[-3000:]}")

    def spinner(self) -> dict:
        found = self.call("world_query", {"WithComponents": ["Spinner"], "ShowComponents": ["Spinner"]})
        text = json.dumps(found)
        read = lambda name: int(re.search(rf'"{name}": (\d+)', text)[1]) if f'"{name}"' in text else 0  # noqa: E731
        return {"Turns": read("Turns"), "Code": read("Code"), "text": text}


def first_build(program: Path, game: Path, environment: dict[str, str], work: Path) -> None:
    shutil.rmtree(game / "target", ignore_errors=True)
    start = time.time()
    done = subprocess.run(
        [program, "--project", game, "--build", "--frames", "120"], cwd=work, env=environment,
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, encoding="utf-8", errors="replace",
    )  # fmt: skip
    built = re.search(r"Built the game in ([\d.]+) s", done.stdout)
    if done.returncode or "[ERROR]" in done.stdout or not built:
        print(done.stdout)
        sys.exit(f"FAILED: build and 120 frames, exit code {done.returncode}")
    print(f"OK first build {built[1]} s; with cooking and 120 frames {time.time() - start:.1f} s", flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--engine", type=Path, required=True)
    parser.add_argument("--game", type=Path, required=True)
    parser.add_argument("--swaps", type=int, default=5)
    parser.add_argument("--headless", action="store_true", help="only build and play it")
    parser.add_argument("--built", action="store_true", help="way B: the game is built, only change it")
    options = parser.parse_args()
    engine, game = options.engine.resolve(), options.game.resolve()
    environment = {name: value for name, value in os.environ.items() if not name.startswith("CARGO_")}
    environment["PLANA_SLANG_DIR"] = str(engine / "slang")
    environment["CARGO_INCREMENTAL"] = "1"
    work = Path(tempfile.mkdtemp())
    if "CARGO_HOME" in os.environ:
        environment["CARGO_HOME"] = os.environ["CARGO_HOME"]
    program = engine / ("plana.exe" if WINDOWS else "plana")

    if not options.built:
        first_build(program, game, environment, work)
    if options.headless:
        return

    code = game / "src" / "spinner.rs"
    original = code.read_text(encoding="utf-8")
    chat = work / "chat"
    arguments = ["--project", str(game), "--editor", "--width", "640", "--height", "360", "--ai-chat-dir", str(chat)]
    if options.built:  # the program lies in the game's target folder, so it takes the game's content for the engine's
        arguments += ["--content-root", str(engine / "content")]
    running = Engine(engine, arguments, environment, work)
    try:
        print(f"OK Editor answers after {running.up:.1f} s", flush=True)
        running.call("sim_step", {"Frames": 100})
        for number in range(2, options.swaps + 2):
            before = running.spinner()
            text = original.replace("const CODE: u32 = 1;", f"const CODE: u32 = {number};")
            code.write_text(text, encoding="utf-8", newline="\n")
            start = time.time()
            swaps = running.log().count("The new game code runs")
            running.call("engine_rebuild_restart")
            while running.log().count("The new game code runs") == swaps:
                if time.time() - start > 180 or running.process.poll() is not None:
                    build_log = next(iter(chat.rglob("*build*.log")), None)
                    print(running.log()[-3000:], build_log.read_text(encoding="utf-8") if build_log else "")
                    sys.exit("FAILED: the new code did not run")
                time.sleep(0.01)
            swap_sec = time.time() - start
            running.call("sim_step", {"Frames": 10})
            after = running.spinner()
            line = running.log().split("The new game code runs: ")[-1].splitlines()[0]
            is_right = after["Code"] == number and after["Turns"] >= before["Turns"] + 10
            print(f"{'OK' if is_right else 'FAILED'} swap {swap_sec:.2f} s ({line}); turns {before['Turns']} -> "
                  f"{after['Turns']}, code {after['Code']}", flush=True)  # fmt: skip
            if not is_right:
                sys.exit(after["text"][:2000])
        faults = [line for line in running.log().splitlines() if "[ERROR]" in line]
        print(f"{'FAILED' if faults else 'OK'} errors in the log: {len(faults)}")
        print("\n".join(faults[:10]))
        if faults:
            sys.exit(1)
    finally:
        code.write_text(original, encoding="utf-8", newline="\n")
        running.process.kill()


if __name__ == "__main__":
    main()
