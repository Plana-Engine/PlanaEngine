import concurrent.futures, os, subprocess
exe = os.path.abspath("trial/target/debug/trial.exe")
video = os.path.abspath("tools/agent/tests/all/three_colors.mp4")
cdb = r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
os.environ["_NT_SYMBOL_PATH"] = r"srv*D:\symbols*https://msdl.microsoft.com/download/symbols"
def run(mode):
    done = subprocess.run([exe, mode, video, "25"], capture_output=True, text=True, errors="replace")
    return f"{hex(done.returncode & 0xffffffff)} {done.stdout.strip()} last {done.stderr.split()[-1:]}"
with concurrent.futures.ThreadPoolExecutor(8) as pool:
    for mode in ["again", "clip_only", "released", "pause", "other_name"]:
        print("RESULT", mode, *pool.map(run, [mode] * 8), sep="\n   ", flush=True)
names = "x Windows_Media_Editing!*SingleClipSource::*; x Windows_Media_Editing!*Cache*"
functions = "; ".join(f".echo ==== {f}; uf Windows_Media_Editing!{f}" for f in [
    "SingleClipSource::TryGetCachedSource", "SingleClipSource::~SingleClipSource", "SingleClipSource::BeginCreateFromFile"])
subprocess.run([cdb, "-g", "-G", "-c", f".reload /f; {names}; {functions}; q", exe, "again", video, "60"], timeout=300)
