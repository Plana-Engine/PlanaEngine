"""Trial, not for main: an installation of OLD (environment) updates itself through its own launcher."""
import threading, base64, ctypes, ctypes.wintypes, hashlib, io, json, os, subprocess, tarfile, time, urllib.request, winreg
from pathlib import Path
from PIL import ImageGrab

OLD = os.environ["OLD"]
BASE = "https://github.com/Plana-Engine/PlanaEngine/releases"
ROOT = Path(os.environ["LOCALAPPDATA"]) / "Programs" / "PlanaEngine"
ENGINE = ROOT / "engine"
PRODUCTS = {"editor", "template_3d", "third_person_sample"}
LAUNCHER = ROOT / "PlanaLauncher.exe"
start = time.time()

def say(*text): print(f"[{time.time() - start:6.1f}]", *text, flush=True)
def fetch(url): return urllib.request.urlopen(url, timeout=120).read()
def sha(data): return hashlib.sha256(data).hexdigest()

def shot(name):
    picture = ImageGrab.grab().convert("RGB"); picture.thumbnail((900, 700)); out = io.BytesIO()
    picture.save(out, "JPEG", quality=75); print("SHOT", name, base64.b64encode(out.getvalue()).decode(), flush=True)

def programs():
    text = subprocess.run(["powershell", "-NoProfile", "-Command",
        "Get-Process Plana* | ForEach-Object { \"$($_.Id) $($_.Path) [$($_.MainWindowTitle)] $($_.FileVersion)\" }"],
        capture_output=True, text=True, encoding="utf8", errors="replace").stdout
    return text.strip()

user32 = ctypes.windll.user32
user32.FindWindowW.restype = ctypes.c_void_p
def window():
    return ctypes.c_void_p(user32.FindWindowW("PlanaLauncherWindow", None))
def move(x, y):
    r = ctypes.wintypes.RECT(); user32.GetWindowRect(window(), ctypes.byref(r))
    user32.SetCursorPos(int(r.left + (r.right - r.left) * x), int(r.top + (r.bottom - r.top) * y)); time.sleep(0.5)
def click(x, y):
    move(x, y); user32.mouse_event(2, 0, 0, 0, 0); user32.mouse_event(4, 0, 0, 0, 0); time.sleep(1.5)
MAIN = (0.782, 0.9)

def wait(what, test, seconds):
    end = time.time() + seconds
    while time.time() < end:
        if test(): say(what, "ok"); return True
        time.sleep(1)
    say(what, "NOT within", seconds); return False

old = json.loads(fetch(f"{BASE}/download/v{OLD}/manifest.json"))
used = {name for p in old["products"] for name in p["packs"]}
mine = {name for p in old["products"] if p["name"] in PRODUCTS for name in p["packs"]}
PRODUCTS |= {p["name"] for p in old["products"]} if os.environ.get("ALL") else set()
mine = {name for p in old["products"] if p["name"] in PRODUCTS for name in p["packs"]}
old["packs"] = [p for p in old["packs"] if p["name"] in mine or p["name"] not in used]
say(OLD, "packs", [p["name"] for p in old["packs"]])
def archives(pack): return [*pack.get("earlier_archives", []), pack["archive"]]
for pack in old["packs"]:
    for index, a in enumerate(archives(pack)):
        data = fetch(f"{BASE}/download/{a['release_tag']}/{a['file_name']}")
        assert sha(data) == a["sha256"], a
        with tarfile.open(fileobj=io.BytesIO(data)) as tar:
            for f in pack["files"]:
                if f.get("earlier_archive", len(archives(pack)) - 1) == index: tar.extract(f["path"], ENGINE, filter="data")
a = old["launcher"]; data = fetch(f"{BASE}/download/{a['release_tag']}/{a['file_name']}"); assert sha(data) == a["sha256"]
LAUNCHER.write_bytes(data)
(ROOT / "installed.json").write_text(json.dumps(old, ensure_ascii=False), encoding="utf8")
# What the old installer writes.
with winreg.CreateKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Uninstall\PlanaEngine") as key:
    for name, value in {"DisplayName": "프라나 엔진", "DisplayIcon": str(LAUNCHER), "Publisher": "Plana Engine",
                        "InstallLocation": str(ROOT), "UninstallString": f'"{LAUNCHER}" --uninstall'}.items():
        winreg.SetValueEx(key, name, 0, winreg.REG_SZ, value)
# A file the person added and one they changed.
(ENGINE / "my_notes.txt").write_text("mine")
changed = next(f["path"] for f in next(p for p in old["packs"] if p["name"] == "content")["files"] if f["path"].endswith(".scene.json"))
with open(ENGINE / changed, "a", encoding="utf8") as file: file.write("\n")
say("changed by the person:", changed)
new = json.loads(fetch(f"{BASE}/latest/download/manifest.json")); say("newest release", new["version"])
had = {p["name"]: {f["path"]: f["sha256"] for f in p["files"]} for p in old["packs"]}
expected = whole = 0
for p in new["packs"]:
    if p["name"] not in had: continue
    lacking = [f for f in p["files"] if had[p["name"]].get(f["path"]) != f["sha256"]]
    indices = {f.get("earlier_archive", len(archives(p)) - 1) for f in lacking}
    size = sum(archives(p)[i]["size"] for i in indices); expected += size
    if lacking: whole += sum(a["size"] for a in archives(p)); say(p["name"], len(lacking), "changed files,", len(archives(p)), "archives,", round(size / 1e6, 1), "MB")
say("expected download %.1f MB, whole packs %.1f MB" % (expected / 1e6, whole / 1e6))

say("== start the launcher of", OLD)
subprocess.Popen([str(LAUNCHER)], cwd=ROOT)
time.sleep(4); say(programs())
wait("launcher replaced", lambda: sha(LAUNCHER.read_bytes()) == new["launcher"]["sha256"], 120)
time.sleep(15)
if not programs(): say("the launcher did not come back: started by hand"); subprocess.Popen([str(LAUNCHER)], cwd=ROOT); time.sleep(12)
shot("new_launcher"); say(programs())
say("left in the folder:", [p.name for p in ROOT.iterdir()])
say("== update"); before_update = time.time()
seen = {}
def watch():
    while True:
        for f in (ROOT / "downloads").glob("*"):
            try:
                if f.is_file(): seen[f.name] = max(seen.get(f.name, 0), f.stat().st_size)
            except OSError: pass
        time.sleep(0.05)
threading.Thread(target=watch, daemon=True).start()
click(*MAIN); time.sleep(3); shot("downloading")
def version(): return json.loads((ROOT / "installed.json").read_text(encoding="utf8"))["version"]
wait("update", lambda: version() == new["version"], 400)
say("downloaded %.1f MB in %d archives" % (sum(seen.values()) / 1e6, len(seen)))
time.sleep(4); shot("updated"); say("left in the folder:", [p.name for p in ROOT.iterdir()])
now = json.loads((ROOT / "installed.json").read_text(encoding="utf8"))
say("packs", [p["name"] for p in now["packs"]])
wanted = {f["path"]: f["sha256"] for p in now["packs"] for f in p["files"]}
wrong = [p for p, h in wanted.items() if not (ENGINE / p).is_file() or sha((ENGINE / p).read_bytes()) != h]
extra = [p.relative_to(ENGINE).as_posix() for p in ENGINE.rglob("*") if p.is_file()]
extra = [p for p in extra if p not in wanted]
say(len(wanted), "files, wrong:", wrong[:10], "not of the release:", len(extra), extra[:15])
say("kept:", [p.relative_to(ROOT).as_posix() for p in (ROOT / "kept_changes").rglob("*") if p.is_file()] if (ROOT / "kept_changes").exists() else None)

with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Microsoft\Windows\CurrentVersion\Uninstall\PlanaEngine") as key:
    for name in ("DisplayName", "DisplayVersion", "EstimatedSize"):
        try: say(name, winreg.QueryValueEx(key, name)[0])
        except OSError as error: say(name, "MISSING", error)
say("engine folder", sum(p.stat().st_size for p in ENGINE.rglob("*") if p.is_file()) // 1024, "KB")
say("DONE")
