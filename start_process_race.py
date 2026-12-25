"""Runs the helper test's Start-Process command many times on Windows, with the old wait and the new one, and prints every
PowerShell error. Throwaway: proves the cause of plana_build_helpers_test failing now and then."""
import collections
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

START = f"Start-Process -FilePath '{sys.executable}' -ArgumentList @('-c', 'print(1)') -NoNewWindow"
LOOP = "$Errors = 0; foreach ($I in 1..60) {{ {0}; if (-not $?) {{ $Errors++ }} }}; exit $Errors"
VARIANTS = {
    "old: -Wait": START + " -Wait",
    "new: WaitForExit": "$P = " + START + " -PassThru; $P.WaitForExit()",
}


def run(command):
    return subprocess.run(["powershell", "-NoProfile", "-Command", LOOP.format(command)], capture_output=True, text=True)


for name, command in VARIANTS.items():
    with ThreadPoolExecutor(16) as pool:
        results = list(pool.map(run, [command] * 48))
    failed = sum(result.returncode for result in results)
    lines = collections.Counter(line for result in results for line in result.stderr.splitlines() if ":" in line)
    print(f"{name}: {failed} of {48 * 60} starts failed", *lines.most_common(6), sep="\n  ", flush=True)
