import collections, concurrent.futures, glob, os, subprocess, time
exe = os.path.abspath(max(glob.glob("target/debug/build/plana_agent/*/out/all-*.exe"), key=os.path.getmtime))
root = subprocess.run(["rustc", "--print", "sysroot"], capture_output=True, text=True).stdout.strip()
folders = {os.path.dirname(os.path.abspath(p)) for p in glob.glob("target/debug/**/*.dll", recursive=True)}
env = dict(os.environ, PATH=os.pathsep.join([root + r"\bin", root + r"\lib\rustlib\x86_64-pc-windows-msvc\lib", *folders, os.environ["PATH"]]))
def run(args):
    try:
        done = subprocess.run([exe, *args], cwd="tools/agent", env=env, capture_output=True, text=True, errors="replace", timeout=90)
        return done.returncode & 0xffffffff, done.stdout[-1500:] + done.stderr[-1500:]
    except subprocess.TimeoutExpired:
        return "hang", ""
cases = {
    "all three": ["video::"],
    "stills only": ["video::an_agent"],
    "upright only": ["video::a_video"],
    "no video only": ["video::what"],
    "one after another": ["video::", "--test-threads=1"],
}
for name, args in cases.items():
    for workers in (1, 6):
        end = time.time() + 100
        results, shown = collections.Counter(), False
        with concurrent.futures.ThreadPoolExecutor(workers) as pool:
            def many():
                global shown
                while time.time() < end:
                    code, text = run(args)
                    results[code if code == "hang" else hex(code)] += 1
                    if code not in (0, 0xc0000005) and not shown:
                        shown = True
                        print(text, flush=True)
            for f in [pool.submit(many) for _ in range(workers)]:
                f.result()
        print(name, "x", workers, dict(results), flush=True)
cdb = r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
symbols = r"srv*D:\symbols*https://msdl.microsoft.com/download/symbols"
for dump in glob.glob(r"D:\dumps\*.dmp")[:4]:
    print("=====", dump, flush=True)
    try:
        subprocess.run([cdb, "-z", dump, "-y", symbols, "-c", ".ecxr; r; kn 50; lm; ~*kn 25; q"], timeout=400)
    except subprocess.TimeoutExpired:
        print("cdb took too long")
