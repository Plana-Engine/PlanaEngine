import collections, concurrent.futures, os, subprocess, time
root = subprocess.run(["rustc", "--print", "sysroot"], capture_output=True, text=True).stdout.strip()
env = dict(os.environ, PATH=os.pathsep.join([root + r"\bin", root + r"\lib\rustlib\x86_64-pc-windows-msvc\lib", os.environ["PATH"]]))
command = [r"target\debug\plana_cooker.exe", "--input", r"tools\cooker\tests\all\three_colors.mp4", "--list-stills", "6", "--largest-still", "640", "960"]
start = time.time()
done = subprocess.run(command, env=env, capture_output=True, text=True)
print("one run", hex(done.returncode & 0xffffffff), done.stdout.count("png_base64"), "stills", round(time.time() - start, 2), "s", done.stderr[-500:], flush=True)
end, results = time.time() + 420, collections.Counter()
def many(_):
    while time.time() < end:
        done = subprocess.run(command, env=env, capture_output=True, text=True)
        results[hex(done.returncode & 0xffffffff), done.stdout.count("png_base64")] += 1
with concurrent.futures.ThreadPoolExecutor(12) as pool:
    list(pool.map(many, range(12)))
print("RESULT", dict(results), flush=True)
assert set(results) == {("0x0", 6)}
