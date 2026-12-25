"""Throwaway: does Start-Process report an error when the started process ends before PowerShell takes hold of it?"""
import collections
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor

BURN = "import time\nend = time.time() + 1000\nwhile time.time() < end: pass"
HIGH = 0x00008000  # ABOVE_NORMAL_PRIORITY_CLASS
VARIANTS = {
    "-Wait": "Start-Process -FilePath {0} -NoNewWindow -Wait",
    "WaitForExit": "$P = Start-Process -FilePath {0} -NoNewWindow -PassThru; $P.WaitForExit()",
}
CHILDREN = {
    "cmd": "'cmd.exe' -ArgumentList '/c exit'",
    "python": f"'{sys.executable}' -ArgumentList @('-c', 'print(1)')",
}


def run(command):
    result = subprocess.run(["powershell", "-NoProfile", "-Command", command], capture_output=True, text=True)
    return result.returncode, result.stderr


burners = [subprocess.Popen([sys.executable, "-c", BURN], creationflags=HIGH) for _ in range(int(sys.argv[1]))]
try:
    for child, arguments in CHILDREN.items():
        for name, command in VARIANTS.items():
            end = time.monotonic() + 150
            results = []
            with ThreadPoolExecutor(12) as pool:
                while time.monotonic() < end:
                    results += pool.map(run, [command.format(arguments)] * 48)
            print(f"=== {child} {name}: {len(results)} runs", flush=True)
            for (code, error), count in collections.Counter(results).most_common(5):
                print(f"{count}x exit {code}\n{error}", flush=True)
finally:
    for burner in burners:
        burner.kill()
