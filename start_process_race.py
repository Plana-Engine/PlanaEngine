"""Runs the failing test's exact command from a cold PowerShell many times and prints every failure. Throwaway."""
import collections
import json
import os
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

HELPERS = os.path.abspath("scripts/dev/build_helpers.ps1")
END = time.monotonic() + 600


def run(_):
    if time.monotonic() > END:
        return None
    with tempfile.TemporaryDirectory(prefix="with space ", ignore_cleanup_errors=True) as temporary:
        program = os.path.join(temporary, "print arguments.py")
        with open(program, "w", encoding="utf-8") as handle:
            handle.write("import json, sys\nprint(json.dumps(sys.argv[1:]))\n")
        script = (
            f". '{HELPERS}'\n$Arguments = ConvertTo-QuotedArguments @('{program}', '--content-root', '{temporary}', '--editor')\n"
            f"Start-Process -FilePath '{sys.executable}' -ArgumentList $Arguments -NoNewWindow -Wait"
        )
        result = subprocess.run(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", script], capture_output=True, text=True
        )
        try:
            right = json.loads(result.stdout) == ["--content-root", temporary, "--editor"]
        except ValueError:
            right = False
        return (result.returncode, right, result.stderr.replace(temporary, "TEMP"))


workers = int(sys.argv[1])
with ThreadPoolExecutor(workers) as pool:
    results = [result for result in pool.map(run, range(20000)) if result]
print(f"{workers} at once: {len(results)} runs")
for (code, right, error), count in collections.Counter(results).most_common(12):
    print(f"--- {count}x exit {code}, output right: {right}\n{error}")
