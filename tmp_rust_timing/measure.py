"""Edit-to-test times on this PC.
measure.py cpp <build dir> <out.json>   engine: edit a file, build plana_tests, run StringId*
measure.py rust <bevy checkout> <out.json>   <bevy checkout>/../measure holds the crates of tmp_rust_timing/bevy
measure.py report <cpp.json> [<cpp_pch.json>] <rust.json>
"""
import collections, json, os, random, re, subprocess as sp, sys, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
WEIGHTS = json.loads((HERE / "weights.json").read_text())
HEADERS = """engine/world/include/plana/world/World.h engine/core/include/plana/core/Reflection.h
engine/core/include/plana/core/Math.h engine/rhi/include/plana/rhi/Device.h engine/world/include/plana/world/SystemWorld.h
engine/platform/include/plana/platform/InputActionMap.h engine/world/include/plana/world/Components.h
engine/runtime/include/plana/runtime/Runtime.h engine/render/include/plana/render/RenderScene.h
engine/physics/include/plana/physics/RagdollComponents.h engine/core/include/plana/core/UiDrawList.h
tests/support/TestGpu.h tools/editor/src/EditorPreferences.h""".split()


def cpp_sample():
    rng = random.Random(1226)
    pool = {f: w for f, w in WEIGHTS.items() if f.endswith(".cpp") and (REPO / f).exists()}
    picks = []
    while len(picks) < 14:
        f = rng.choices(list(pool), list(pool.values()))[0]
        picks.append(f)
        del pool[f]
    return picks


def timed(args, cwd):
    start = time.perf_counter()
    done = sp.run(args, cwd=cwd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    return time.perf_counter() - start, done


def with_edit(path, edit, action):
    old = path.read_bytes()
    try:
        path.write_bytes(edit(old))
        return action()
    finally:
        path.write_bytes(old)


def fan_out(build):
    users, current = collections.defaultdict(set), None
    for line in sp.run(["ninja", "-C", str(build), "-t", "deps"], capture_output=True, text=True, encoding="utf-8", errors="replace").stdout.splitlines():
        if line and line[0] != " ":
            current = line.split(":")[0] if not re.match(r"^[A-Za-z]:[\\/]", line) else line
        elif line.strip():
            name = line.strip().replace("\\", "/")
            hit = re.search(r"(?:^|/)((?:engine|tools|games|tests)/.*)$", name.split("vcpkg_installed")[0])
            if hit and "vcpkg_installed" not in name:
                users[hit[1].lower()].add(current)
    targets = collections.defaultdict(set)
    for objects in users.values():
        for o in objects:
            targets[o.split(".dir/")[0]].add(o)
    for objects in users.values():
        for o in [o for o in objects if "cmake_pch" in o]:
            objects |= targets[o.split(".dir/")[0]]
    return {f: len(users.get(f.lower(), ())) for f in WEIGHTS}


def measure_cpp(build, out):
    build = Path(build).resolve()
    result = json.loads(Path(out).read_text()) if Path(out).exists() else {}
    exe = next(p for p in (build / "bin/plana_tests.exe", build / "bin/plana_tests") if p.exists())

    def run():
        t, done = timed(["ninja", "-C", str(build), "plana_tests"], REPO)
        if done.returncode:
            sys.exit("BUILD FAILED\n" + done.stdout[-3000:])
        t2, test = timed([str(exe), "StringId*"], REPO)
        if test.returncode:
            sys.exit("TEST FAILED\n" + test.stdout[-2000:])
        return t + t2, len(re.findall(r"Building CXX object", done.stdout))

    print("warm-up", run(), "nothing changed", run(), flush=True)
    result.setdefault("fan_out", fan_out(build))
    result.setdefault("edits", {})
    for name in cpp_sample() + HEADERS:
        if name in result["edits"] or not (REPO / name).exists():
            continue
        times = []
        for _ in range(2 if name.endswith(".cpp") else 1):
            n = time.time_ns()
            line = f"\ninline constexpr long long PlanaMeasure{n} = {n % 1000};\n".encode()
            t, compiled = with_edit(REPO / name, lambda old: old + line, run)
            times.append(round(t, 1))
        run()
        result["edits"][name] = {"t": times, "compiled": compiled}
        print(name, times, "compiled", compiled, flush=True)
        Path(out).write_text(json.dumps(result))


CRATES = """game wholetest bevy_ui bevy_picking bevy_ecs bevy_reflect bevy_animation bevy_pbr bevy_render bevy_math
bevy_dev_tools bevy_remote bevy_app bevy_camera_controller bevy_gltf""".split()


def add_world_field(old, n):
    text = old.decode().replace("\r\n", "\n")
    text = text.replace("pub struct World {\n    id: WorldId,", f"pub struct World {{\n    id: WorldId,\n    #[allow(dead_code)] plana_m: [u64; {n}],", 1)
    new = text.replace("        let mut world = Self {\n            id: ", f"        let mut world = Self {{\n            plana_m: [0; {n}],\n            id: ", 1)
    assert new.count("plana_m") == 2
    return new.encode()


def measure_rust(bevy, out):
    bevy = Path(bevy).resolve()
    measure = bevy.parent / "measure"
    result = json.loads(Path(out).read_text()) if Path(out).exists() else {}

    def run():
        t, done = timed(["cargo", "test", "-p", "wholetest", "--test", "whole"], measure)
        if done.returncode:
            sys.exit("CARGO FAILED\n" + done.stdout[-1500:] + done.stderr[-3000:])
        return round(t, 1)

    print("warm-up", run(), "nothing changed", run(), flush=True)
    for crate in CRATES:
        if crate in result:
            continue
        path = {"game": measure / "game/src/lib.rs", "wholetest": measure / "wholetest/tests/whole.rs"}.get(crate, bevy / "crates" / crate / "src/lib.rs")
        times = []
        for _ in range(3):
            n = time.time_ns()
            code = f"\n#[doc(hidden)]\n#[inline(never)]\npub fn plana_measure_{n}(x: u64) -> u64 {{ x ^ {n} }}\n".encode()
            times.append(with_edit(path, lambda old: old + code, run))
        result[crate] = times
        print(crate, times, flush=True)
        Path(out).write_text(json.dumps(result))
        run()
    if "World field" not in result:
        world = bevy / "crates/bevy_ecs/src/world/mod.rs"
        result["World field"] = [with_edit(world, lambda old, n=n: add_world_field(old, n), run) for n in (3, 5)]
        print("World field", result["World field"], flush=True)
        Path(out).write_text(json.dumps(result))


MODULE = dict(ui="bevy_ui", physics="bevy_picking", world="bevy_ecs", render_extract="bevy_render", anim="bevy_animation", core="bevy_math", agent="bevy_remote", runtime="bevy_app", gameplay="bevy_camera_controller", asset="bevy_reflect", rhi="bevy_render", render="bevy_pbr")
TOOL = dict(editor="bevy_dev_tools", cooker="bevy_gltf", launcher="bevy_camera_controller")


def crate_of(f):
    p = f.split("/")
    if p[0] in ("tests", "games"):
        return "wholetest" if p[0] == "tests" else "game"
    if "Reflection" in f:
        return "bevy_reflect"
    if f.endswith(("ShaderInterop.h", "GpuTypes.h")):
        return "bevy_render"
    return TOOL.get(p[1], "game") if p[0] == "tools" else MODULE.get(p[1], "bevy_app")


def mean(values):
    values = list(values)
    return sum(values) / len(values)


def report(*files):
    rust = json.loads(Path(files[-1]).read_text())
    total = sum(WEIGHTS.values())

    def rust_time(f, world):
        if world and f.startswith("engine/world/") and f.endswith(".h"):
            return mean(rust["World field"])
        return mean(rust[crate_of(f)][-2:])

    low, high = (sum(w * rust_time(f, world) for f, w in WEIGHTS.items()) / total for world in (False, True))
    print(f"Rust mean {low:.1f} s (function added) to {high:.1f} s (World headers = World field)")
    for file in files[:-1]:
        data = json.loads(Path(file).read_text())
        edits, fan = data["edits"], data["fan_out"]
        cpp = mean(e["t"][-1] for f, e in edits.items() if f.endswith(".cpp"))
        points = [(e["compiled"], e["t"][-1]) for f, e in edits.items() if f.endswith(".h")] + [(1, cpp)]
        mx, my = mean(p[0] for p in points), mean(p[1] for p in points)
        slope = sum((x - mx) * (y - my) for x, y in points) / sum((x - mx) ** 2 for x, _ in points)

        def cpp_time(f):
            if f.endswith(".cpp"):
                return cpp
            return edits[f]["t"][-1] if f in edits else my + slope * (fan.get(f, 0) - mx)

        c = sum(w * cpp_time(f) for f, w in WEIGHTS.items()) / total
        print(f"{file}: C++ mean {c:.1f} s (.cpp {cpp:.1f} s, {slope:.3f} s per recompiled file); Rust is {low / c:.0%} to {high / c:.0%} of it, saves {c - high:.1f} to {c - low:.1f} s")


if __name__ == "__main__":
    {"cpp": measure_cpp, "rust": measure_rust, "report": report}[sys.argv[1]](*sys.argv[2:])
