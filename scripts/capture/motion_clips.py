#!/usr/bin/env python3
"""Finds, vets and prepares clips for the moves a character controller makes and no recorded take covers.

    python scripts/capture/motion_clips.py find downloads/takes.zip --trace scratch/variants/a/results/a_x.trace.json \
        --prefix SYN_Takes --source "Takes 1.0 (Jane Doe)" --license "CC BY 4.0" --out scratch/clips/takes

Sources are BVH files, folders of them or zip archives of them, any skeleton retarget_humanoid_clips.py reads. The
controller's speeds and turn rate come from a trace that motion_variants.py measured, so the clips fit what the game
really does. Every take is compared with every uncovered move (motion_coverage.py) by its pelvis path alone, both ways
round. The closest ones are then posed on the mannequin and vetted: a foot that slides or a limb that jitters more
than in 95 % of the recorded takes at that speed, or a foot under the floor. What passes is cut to the move, mirrored
and written to the out folder with its entries for humanoid_clip_sources.json and a sheet to look at.
"""

import argparse
import concurrent.futures
import functools
import gzip
import json
import os
import re
import sys
import tempfile
import zipfile

import motion_coverage
import motion_sheet
import motion_trace
import numpy as np

CLIPS = "scripts/content/mpfb2_human_clips"
TAKE_HZ = 30.0
# Takes further than this from a move (1.0 = close enough to cover it) are not worth posing.
WORTH_POSING = 1.5
POSED_PER_MOVE = 12
KEPT_PER_MOVE = 2
LEAD_SEC, TAIL_SEC = 0.6, 0.6
PLANTED_M = 0.025
FLOOR_TOLERANCE_M = 0.03
VET_SEC = 1.2
LIMIT_SHARE = 0.95
SPEED_STEP_MPS = 0.5
MIN_WINDOWS = 200
LIMITED_FAULTS = ("foot_slide_mps", "jitter_mps3")


class Skeleton:
    """The hierarchy of a BVH file, read once for all takes that share it."""

    def __init__(self, header):
        retargeter = motion_trace.retargeter()
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "rest.bvh")
            width = sum(int(count) for count in re.findall(r"CHANNELS\s+(\d+)", header))
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(f"{header}MOTION\nFrames: 1\nFrame Time: 0.0333333\n{'0 ' * width}\n")
            take = retargeter.read_bvh(retargeter.pathlib.Path(path), TAKE_HZ)
        rest, _ = take.world(take.rest_translation, take.rest_rotation)
        bones = retargeter.map_humanoid(take, rest)
        self.parents, self.offsets, self.width = take.parents, np.array(take.rest_translation), width
        self.channels, first = [], 0
        for names in re.findall(r"CHANNELS\s+\d+\s+(.+)", header):
            self.channels.append((first, names.split()))
            first += len(names.split())
        self.hips, self.left, self.right = bones["hips"], bones["leftUpperLeg"], bones["rightUpperLeg"]
        # Metres per unit of the file, from the legs: the mannequin's are as long as an adult's.
        leg = np.linalg.norm(np.array(rest[bones["leftUpperLeg"]]) - rest[bones["leftFoot"]])
        self.metres = sum(motion_trace.mannequin().leg_lengths["left"]) / leg

    def joint(self, joint, values):
        """Returns (rotation [frames, 3, 3], position [frames, 3]) in the file's units."""
        first, names = self.channels[joint]
        rotation = np.broadcast_to(np.eye(3), (len(values), 3, 3))
        offset = np.broadcast_to(self.offsets[joint], (len(values), 3)).copy()
        for index, name in enumerate(names):
            axis, value = "XYZ".index(name[0].upper()), values[:, first + index]
            if name.lower().endswith("position"):
                offset[:, axis] = value
            else:
                rotation = rotation @ _axis_rotation(axis, np.radians(value))
        if self.parents[joint] < 0:
            return rotation, offset
        parent_rotation, parent_position = self.joint(self.parents[joint], values)
        return parent_rotation @ rotation, parent_position + np.einsum("fij,fj->fi", parent_rotation, offset)


def _axis_rotation(axis, angle):
    cos, sin = np.cos(angle), np.sin(angle)
    result = np.zeros((len(angle), 3, 3))
    result[:, axis, axis] = 1.0
    a, b = (axis + 1) % 3, (axis + 2) % 3
    result[:, a, a], result[:, b, b], result[:, a, b], result[:, b, a] = cos, cos, -sin, sin
    return result


_skeleton = functools.lru_cache(maxsize=8)(Skeleton)


def pelvis_bones(text):
    """Returns ({Hips, LeftUpperLeg, RightUpperLeg: [frames, 3] metres}, hz): all a path needs, without the pose."""
    header, _, motion = text.partition("MOTION")
    skeleton = _skeleton(header)
    lines = motion.strip().split("\n", 2)
    hz = 1.0 / float(lines[1].split(":")[1])
    values = np.array(lines[2].split(), dtype=np.float64).reshape(-1, skeleton.width)
    step = max(1, round(hz / TAKE_HZ))
    joints = {"Hips": skeleton.hips, "LeftUpperLeg": skeleton.left, "RightUpperLeg": skeleton.right}
    return {
        name: skeleton.joint(joint, values[::step])[1] * skeleton.metres for name, joint in joints.items()
    }, hz / step


_archive = functools.lru_cache(maxsize=4)(zipfile.ZipFile)


def list_takes(sources):
    """Returns [(archive or None, path)] of every BVH file."""
    takes = []
    for source in sources:
        if source.lower().endswith(".zip"):
            with zipfile.ZipFile(source) as archive:
                takes += [(source, name) for name in archive.namelist() if name.lower().endswith(".bvh")]
        elif os.path.isdir(source):
            for folder, _, names in sorted(os.walk(source)):
                takes += [(None, os.path.join(folder, name)) for name in sorted(names) if name.lower().endswith(".bvh")]
        else:
            takes.append((None, source))
    if not takes:
        raise ValueError(f"no .bvh file in {', '.join(sources)}")
    return takes


def read_take(take):
    archive, path = take
    if archive is None:
        with open(path, encoding="utf-8", errors="replace") as handle:
            return handle.read()
    return _archive(archive).read(path).decode("utf-8", errors="replace")


def uncovered_moves(trace_path):
    """Returns (the controller's moves that no recorded take makes, their paths)."""
    _, controller = motion_trace.read_trace(trace_path)
    reference = motion_trace.HumanReference(motion_trace.load_takes())
    coverage = motion_coverage.Coverage(reference, motion_trace.body_path)
    moves = [row for row in coverage.moves(controller) if row["recordings"] == 0]
    return moves, [
        motion_coverage.controller_path(row["speed_mps"], row["goal_mps"], row["turn_deg"], controller) for row in moves
    ]


def _matches(moves, wanted_paths, takes):
    """Returns ([(move, misfit, take, second)], takes that could not be read): each take's best moment for each move it
    comes near, either way round."""
    found, unreadable = [], 0
    for take in takes:
        try:
            bones, hz = pelvis_bones(read_take(take))
        except (ValueError, IndexError, SystemExit):
            unreadable += 1
            continue
        moments, paths, speeds = motion_coverage.paths_of(bones, hz, motion_trace.body_path)
        if len(moments) == 0:
            continue
        for index, (move, wanted) in enumerate(zip(moves, wanted_paths, strict=True)):
            misfits = [
                motion_coverage.misfit(paths, speeds, wanted * [side, 1.0, side], move["speed_mps"])[0]
                for side in (1.0, -1.0)
            ]
            misfit = np.minimum(*misfits)
            best = int(np.argmin(misfit))
            if misfit[best] < WORTH_POSING:
                found.append((index, float(misfit[best]), take, float(moments[best] / hz)))
    return found, unreadable


def _windowed(values, hz):
    frames = max(1, min(len(values), round(VET_SEC * hz)))
    return np.convolve(values, np.full(frames, 1.0 / frames), mode="valid")


def faults(bones, hz):
    """Returns {name: one value per frame} of what makes a clip unusable whatever it shows."""
    toes = np.stack([bones["LeftToes"], bones["RightToes"]], axis=1)
    floor = float(np.quantile(toes[..., 1], 0.05))
    speed = np.linalg.norm(np.diff(toes[..., [0, 2]], axis=0), axis=2) * hz
    planted = (toes[1:, :, 1] < floor + PLANTED_M) & (toes[:-1, :, 1] < floor + PLANTED_M)
    body = np.stack([points - bones["Hips"] for name, points in bones.items() if name != "Hips"], axis=1)
    jerk = np.linalg.norm(np.diff(body, 3, axis=0), axis=2).max(axis=1) * hz**3
    return {
        "foot_slide_mps": np.where(planted, speed, 0.0).max(axis=1),
        "jitter_mps3": np.pad(jerk, (0, 2), mode="edge"),
        "foot_sink_m": np.maximum(0.0, -toes[1:, :, 1].min(axis=1)),
    }


def _speeds(bones, hz):
    return np.linalg.norm(np.diff(bones["Hips"][:, [0, 2]], axis=0), axis=1) * hz


class FaultLimits:
    """The slide and jitter LIMIT_SHARE of the recorded takes stay under while they move as fast: a run always shakes
    more than a walk, and motion matching plays those takes already."""

    def __init__(self, takes):
        windows = {name: [] for name in ("speed_mps", *LIMITED_FAULTS)}
        for _, _, bones, hz in takes:
            found = faults(bones, hz) | {"speed_mps": _speeds(bones, hz)}
            for name, values in windows.items():
                values.append(_windowed(found[name], hz))
        speeds = np.concatenate(windows.pop("speed_mps"))
        edges = np.arange(float(speeds.min()), float(speeds.max()) + SPEED_STEP_MPS, SPEED_STEP_MPS)
        groups = [np.flatnonzero((speeds >= low) & (speeds < low + SPEED_STEP_MPS)) for low in edges]
        groups = [group for group in groups if len(group) >= MIN_WINDOWS]
        self.speeds = np.array([speeds[group].mean() for group in groups])
        self.limits = {
            name: np.array([np.quantile(np.concatenate(values)[group], LIMIT_SHARE) for group in groups])
            for name, values in windows.items()
        }

    def share_of_limit(self, bones, hz):
        """Returns {fault: its average as a share of the limit at the same speed}; a trace is sampled like the takes."""
        step = max(1, round(hz / TAKE_HZ))
        bones, hz = {name: points[::step] for name, points in bones.items()}, hz / step
        found, speeds = faults(bones, hz), _windowed(_speeds(bones, hz), hz)
        return {
            name: float(np.mean(_windowed(found[name], hz) / np.interp(speeds, self.speeds, limits)))
            for name, limits in self.limits.items()
        }

    def reasons(self, bones, hz):
        """Returns one text per fault that is over its limit anywhere in the clip."""
        found = faults(bones, hz)
        speeds = _windowed(_speeds(bones, hz), hz)
        result = []
        for name, limits in self.limits.items():
            values = _windowed(found[name], hz)
            allowed = np.interp(speeds, self.speeds, limits)
            worst = int(np.argmax(values - allowed))
            if values[worst] > allowed[worst]:
                result.append(
                    f"{name} {values[worst]:.3g}, people moving {speeds[worst]:.1f} m/s stay under {allowed[worst]:.3g}"
                )
        sink_m = float(found["foot_sink_m"].max())
        return result + ([f"foot {100.0 * sink_m:.0f} cm under the floor"] if sink_m > FLOOR_TOLERANCE_M else [])


def prepare(take, second, options):
    """Poses a take on the mannequin and cuts it to the move at second; returns (clip, its spec entry, bones)."""
    retargeter = motion_trace.retargeter()
    mannequin = motion_trace.mannequin()
    with tempfile.TemporaryDirectory() as folder:
        path = retargeter.pathlib.Path(folder) / "take.bvh"
        path.write_text(read_take(take), encoding="utf-8")
        source = retargeter.read_bvh(path, TAKE_HZ)
    last = (len(source.frame_rotation) - 1) / source.fps
    window = [max(0.0, second - LEAD_SEC), min(last, second + motion_coverage.PATH_SEC[-1] + TAIL_SEC)]
    entry = {
        "file": f"{options.prefix}/{os.path.basename(take[1])}",
        "find_loop": False,
        "fps": round(source.fps),
        "in_place": False,
        "license": options.license,
        "loop": False,
        "match_torso_lean": True,
        "mirror": True,
        "name": _clip_name(options.prefix, take),
        "source_label": f"{options.source}, take {os.path.splitext(os.path.basename(take[1]))[0]}",
        "window_sec": [round(float(value), 3) for value in window],
    }
    clip = retargeter.build_clip(retargeter.retarget(source, mannequin, match_lean=True), entry, mannequin)
    return clip, entry, motion_trace.clip_bones(clip)


def _vetted(take, second, options, limits):
    clip, entry, bones = prepare(take, second, options)
    return clip, entry, bones, limits.reasons(bones, clip["fps"])


def _write_clip(folder, clip):
    data = gzip.compress((json.dumps(clip, separators=(",", ":")) + "\n").encode(), mtime=0)
    with open(os.path.join(folder, f"{clip['name']}.json.gz"), "wb") as handle:
        handle.write(data)


def _clip_name(prefix, take):
    return f"{prefix}_{re.sub(r'[^A-Za-z0-9]+', '', os.path.splitext(os.path.basename(take[1]))[0])}"


def find(options):
    """Writes the clips, sources.json and sheet.png into options.out; returns what to do next."""
    moves, wanted_paths = uncovered_moves(options.trace)
    if not moves:
        return "every move of this controller has a recording: no clip is missing"
    takes = list_takes(options.sources)
    groups = [takes[start : start + 200] for start in range(0, len(takes), 200)]
    os.makedirs(options.out, exist_ok=True)
    limits = FaultLimits(motion_trace.load_takes())
    kept, rows = {}, []
    with concurrent.futures.ProcessPoolExecutor() as pool:
        searched = list(pool.map(_matches, [moves] * len(groups), [wanted_paths] * len(groups), groups))
        unreadable = sum(count for _, count in searched)
        print(f"{len(takes)} takes read" + (f", {unreadable} of them are no humanoid BVH" if unreadable else ""))
        for index, move in enumerate(moves):
            near = sorted((match for found, _ in searched for match in found if match[0] == index), key=lambda m: m[1])
            closest = f"the closest has misfit {near[0][1]:.2f}, 1.0 covers it" if near else "none comes near"
            print(f"\n{move['label']}: {sum(match[1] <= 1.0 for match in near)} takes cover it; {closest}")
            near = near[:POSED_PER_MOVE]
            vetted = pool.map(
                functools.partial(_vetted, options=options, limits=limits),
                [take for _, _, take, _ in near],
                [second for _, _, _, second in near],
            )
            passed = 0
            for (_, misfit, _, _), (clip, entry, bones, reasons) in zip(near, vetted, strict=True):
                if reasons:
                    print(f"  rejected {clip['name']} (misfit {misfit:.2f}): {', '.join(reasons)}")
                    continue
                if passed == KEPT_PER_MOVE:
                    break
                passed += 1
                if clip["name"] in kept:
                    print(f"  {clip['name']} (misfit {misfit:.2f}) is kept for another move already")
                    continue
                kept[clip["name"]] = entry
                for side in (clip, motion_trace.retargeter().mirror_clip(clip)):
                    _write_clip(options.out, side)
                print(f"  kept {clip['name']} (misfit {misfit:.2f}, {len(clip['frames']) / clip['fps']:.1f} s)")
                move_text = f"{move['speed_mps']:.1f} to {move['goal_mps']:.1f} m/s, {move['turn_deg']} deg"
                rows.append(motion_sheet.clip_row(bones, clip["fps"], f"{clip['name']}  {move_text}"))
    if not kept:
        return "no take is close and clean enough: search other sources, or slow the controller's turn"
    with open(os.path.join(options.out, "sources.json"), "w", encoding="utf-8", newline="\n") as handle:
        json.dump(list(kept.values()), handle, ensure_ascii=False, indent=1)
        handle.write("\n")
    sheet = motion_sheet.stack(rows, os.path.join(options.out, "sheet.png"))
    return (
        f"look at {sheet} and delete the clips that look wrong. Then copy the others into {CLIPS}, run "
        "scripts/content/generate_mpfb2_human.py, build, and see what each one changes with "
        "motion_variants.py clips. Only clips that help stay; their takes and entries go into "
        "scripts/content/humanoid_clip_sources.json"
    )


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    command = parser.add_subparsers(dest="command", required=True).add_parser("find", help="find, vet and cut clips")
    command.add_argument("sources", nargs="+", help=".bvh files, folders or .zip archives of them")
    command.add_argument("--trace", required=True, help="a <id>.trace.json that motion_variants.py measured")
    command.add_argument("--prefix", required=True, help="clip name prefix: MM_ is recorded people, SYN_ generated")
    command.add_argument("--source", required=True, help="who made the takes, for the credits")
    command.add_argument("--license", required=True)
    command.add_argument("--out", required=True)
    options = parser.parse_args(argv)
    try:
        print("\n" + find(options))
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        print(f"motion_clips: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
