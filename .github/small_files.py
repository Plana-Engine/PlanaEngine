import os, subprocess, sys, time, json, pathlib, tempfile
N = 100_000
root = pathlib.Path(tempfile.mkdtemp(dir=os.environ.get("RUNNER_TEMP")))
scene = root / "main.scene"; scene.mkdir()
def timed(name, f):
    t = time.perf_counter(); r = f(); print(f"{name}: {time.perf_counter() - t:.2f} s", flush=True); return r
body = json.dumps({"entities": [{"name": "X", "components": {"Prefab": {"path": "game://prefabs/play/crate.prefab.json"}, "Transform": {"position": [1.0, 2.0, 3.0]}}}]}, indent=2)
def write():
    for i in range(N):
        (scene / f"Crate{i}.entity.json").write_text(body.replace("X", f"Crate{i}"), encoding="utf-8")
def git(*a): subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t", "-c", "gc.auto=0", *a], cwd=root, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
def read(): return sum(len((scene / n).read_bytes()) for n in os.listdir(scene))
print(sys.platform)
timed("write 100k", write)
git("init")
timed("git add", lambda: git("add", "-A"))
timed("git commit", lambda: git("commit", "-m", "x"))
timed("git status first", lambda: git("status"))
timed("git status again", lambda: git("status"))
timed("list folder", lambda: os.listdir(scene))
timed("list with stat", lambda: [e.stat().st_mtime for e in os.scandir(scene)])
timed("read all", read); timed("read all again", read)
one = scene / "Crate5.entity.json"; one.write_text(body, encoding="utf-8")
timed("git status one changed", lambda: git("status"))
timed("git commit one", lambda: git("commit", "-am", "y"))
from concurrent.futures import ThreadPoolExecutor
def read_with(threads):
    names = os.listdir(scene)
    with ThreadPoolExecutor(threads) as pool:
        return sum(pool.map(lambda n: len((scene / n).read_bytes()), names, chunksize=500))
timed("read all, 8 threads", lambda: read_with(8))
# Letter case: remove first, then write under the other case.
crate = root / "case"; crate.mkdir(); (crate / "Crate.entity.json").write_text("1")
print("other case is there:", (crate / "crate.entity.json").exists())
(crate / "Crate.entity.json").unlink(); (crate / "crate.entity.json").write_text("2"); print("after the rename:", os.listdir(crate))
