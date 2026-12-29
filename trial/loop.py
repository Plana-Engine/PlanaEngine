import collections, concurrent.futures, os, subprocess, time
exe = os.path.abspath("trial/target/debug/trial.exe")
video = os.path.abspath("tools/agent/tests/all/three_colors.mp4")
cdb = r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
symbols = r"srv*D:\symbols*https://msdl.microsoft.com/download/symbols"
def run(mode):
    try:
        done = subprocess.run([exe, mode, video], capture_output=True, text=True, errors="replace", timeout=60)
        return hex(done.returncode & 0xffffffff), done.stderr.splitlines()
    except subprocess.TimeoutExpired as error:
        return "hang", (error.stderr or b"").decode().splitlines()
print("first run", run("base"), flush=True)
assert run("base")[0] == "0x0"
for mode in ["base", "leak", "leak_stills", "no_decode", "batch", "mta", "one_thread"]:
    end, results, places = time.time() + 110, collections.Counter(), collections.Counter()
    def many(_):
        while time.time() < end:
            code, steps = run(mode)
            results[code] += 1
            if code != "0x0":
                places[f"{code} after step {len(steps)}: {steps[-1][:200] if steps else ''}"] += 1
    with concurrent.futures.ThreadPoolExecutor(12) as pool:
        list(pool.map(many, range(12)))
    print("RESULT", mode, dict(results), dict(places), flush=True)
found, end = [], time.time() + 420
def debug(_):
    while time.time() < end and len(found) < 4:
        try:
            done = subprocess.run([cdb, "-xd", "av", "-g", "-G", "-c", ".lastevent; r; kn 40; .echo THREADS; ~*kn 25; lm; q", exe, "base", video], capture_output=True, text=True, errors="replace", timeout=300)
        except subprocess.TimeoutExpired:
            continue
        if "kn 40" in done.stdout or "THREADS" in done.stdout:
            found.append(done.stdout)
os.environ["_NT_SYMBOL_PATH"] = symbols
os.environ["_NO_DEBUG_HEAP"] = "1"
with concurrent.futures.ThreadPoolExecutor(12) as pool:
    list(pool.map(debug, range(12)))
for text in found[:4]:
    print("===== CRASH", flush=True)
    print(text[-30000:], flush=True)
