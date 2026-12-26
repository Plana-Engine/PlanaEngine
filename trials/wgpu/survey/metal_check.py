"""Hands every .metal file of a folder to Apple's compiler: metal_check.py <folder> <results file>"""
import concurrent.futures, pathlib, subprocess, sys

folder, results = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])


def compile_one(path):
    run = subprocess.run(["xcrun", "--sdk", "macosx", "metal", "-std=metal3.1", "-w", "-c", str(path), "-o", "/dev/null"],
                         capture_output=True, text=True)
    errors = [line for line in run.stderr.splitlines() if "error:" in line]
    return path.stem, run.returncode, errors


with concurrent.futures.ThreadPoolExecutor(4) as workers:
    done = list(workers.map(compile_one, sorted(folder.glob("*.metal"))))
lines = [f"{'ok' if not code else 'FAIL'} {name} {' | '.join(errors[:3])}" for name, code, errors in done]
results.write_text("\n".join(lines))
print(sum(not code for _, code, _ in done), "of", len(done), "compile")
print("\n".join(line for line in lines if line.startswith("FAIL")))
