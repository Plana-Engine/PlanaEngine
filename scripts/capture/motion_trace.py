"""Compares the poses a motion variant played with real motion capture (used by motion_variants.py).

A trace (<id>.trace.json, written by samples/third_person_sample/tests/all/motion/quality.rs) holds every bone of every
tick. The human side is every whole motion capture take of the standard mannequin (scripts/content/mpfb2_human_clips/
MM_*.json.gz), whether or not a graph plays it; generated clips have another prefix (SYN_), so they never count as a
person. Both become the same features: limb directions as the pelvis sees them, how fast those change, hips height, and
how fast the body travels and turns. A tick's human distance is how far its features are from the closest moment of any
take, in units of what separates people: 1.0 is the distance that 95 % of motion capture frames stay under when compared
with the other takes only. A pose no person takes, a pop between two clips and legs that do not fit the travel speed all
raise it. It says nothing about style or response: people judge those by watching.
"""

import functools
import gzip
import hashlib
import json
import math
import os
import sys

import numpy as np

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
CLIP_DIRECTORY = os.path.join(ROOT, "scripts", "content", "mpfb2_human_clips")
MANNEQUIN_GLB = os.path.join(ROOT, "engine", "content", "models", "mpfb2_human", "mpfb2_human.glb")
CACHE_DIRECTORY = os.path.join(ROOT, "scratch", "motion_reference")

SEGMENTS = (
    ("LeftUpperArm", "LeftLowerArm"),
    ("LeftLowerArm", "LeftHand"),
    ("RightUpperArm", "RightLowerArm"),
    ("RightLowerArm", "RightHand"),
    ("LeftUpperLeg", "LeftLowerLeg"),
    ("LeftLowerLeg", "LeftFoot"),
    ("LeftFoot", "LeftToes"),
    ("RightUpperLeg", "RightLowerLeg"),
    ("RightLowerLeg", "RightFoot"),
    ("RightFoot", "RightToes"),
    ("Hips", "Head"),
)
REFERENCE_HZ = 30.0
# The controller's flat-ground moves; the takes hold no jumps, stairs or slopes to compare with.
SCORED_SCENARIOS = ("idle", "walk", "sprint", "walk_turn90", "walk_turn180", "sprint_turn180")
HUMAN_SHARE = 0.95
# Keeps a feature that never changes in the takes (a test's stick figure) from outweighing every other.
MIN_SPREAD = 0.02
FEATURE_VERSION = 1


def _rotate(quaternions, vector):
    """Rotates one vector, or one per frame, by [frames, xyzw] quaternions."""
    axis, w = quaternions[:, :3], quaternions[:, 3:4]
    vectors = np.broadcast_to(np.asarray(vector, dtype=np.float64), axis.shape)
    twice = 2.0 * np.cross(axis, vectors)
    return vectors + w * twice + np.cross(axis, twice)


def _multiply(a, b):
    av, aw, bv, bw = a[:, :3], a[:, 3:4], b[:, :3], b[:, 3:4]
    product = np.concatenate(
        [aw * bv + bw * av + np.cross(av, bv), aw * bw - np.sum(av * bv, axis=1, keepdims=True)], 1
    )
    return product / np.linalg.norm(product, axis=1, keepdims=True)


def _camel(name):
    return name[0].lower() + name[1:]


def clip_bones(clip):
    """Returns {bone: [frames, 3] metres} of a clip file posed on the body."""
    frames, body = clip["frames"], mannequin()
    retargeting = retargeter()
    hips = np.array([frame["hips"] for frame in frames])
    hips *= body.pelvis_height_m / retargeting.STANDING_HIPS_NORMALIZED
    parent_of = retargeting.HUMANOID_PARENT
    world = {}
    for bone, parent in parent_of.items():
        local = np.array([frame["rotations"][bone] for frame in frames], dtype=np.float64)
        world[bone] = local if parent is None else _multiply(world[parent], local)
    bones = {"Hips": hips, "Spine": hips + _rotate(world["hips"], body.pelvis_to_spine)}
    for child, parent in (("chest", "spine"), ("upperChest", "chest"), ("neck", "upperChest"), ("head", "neck")):
        offset = body.segment_offset[(parent, child)]
        bones[child[0].upper() + child[1:]] = bones[parent[0].upper() + parent[1:]] + _rotate(world[parent], offset)
    for side, sign in (("Left", 1.0), ("Right", -1.0)):
        lower = side.lower()
        shoulder = bones["UpperChest"] + _rotate(world["upperChest"], [0.03 * sign, 0.14, 0.03])
        bones[f"{side}Shoulder"] = shoulder
        bones[f"{side}UpperArm"] = shoulder + _rotate(world[f"{lower}Shoulder"], [0.14 * sign, 0.0, 0.0])
        for start, end, length in (("UpperArm", "LowerArm", 0.27), ("LowerArm", "Hand", 0.25)):
            direction = body.segment_direction[(lower + start, lower + end)]
            bones[side + end] = bones[side + start] + length * _rotate(world[lower + start], direction)
        bones[f"{side}UpperLeg"] = hips + _rotate(world["hips"], body.hip_offset[lower])
        upper, shin = body.leg_lengths[lower]
        for start, end, length in (
            ("UpperLeg", "LowerLeg", upper),
            ("LowerLeg", "Foot", shin),
            ("Foot", "Toes", body.foot_length[lower]),
        ):
            direction = body.segment_direction[(lower + start, lower + end)]
            if start == "Foot":
                direction = retargeting.q_rotate(body.foot_correction[lower], direction)
            bones[side + end] = bones[side + start] + length * _rotate(world[lower + start], direction)
    return bones


def retargeter():
    sys.path.insert(0, os.path.join(ROOT, "scripts", "content"))
    try:
        import retarget_humanoid_clips
    finally:
        sys.path.pop(0)
    return retarget_humanoid_clips


@functools.lru_cache(maxsize=1)
def mannequin():
    """The standard mannequin's proportions."""
    retargeting = retargeter()
    return retargeting.Mannequin(retargeting.pathlib.Path(MANNEQUIN_GLB))


def _derivative(values, hz):
    return np.gradient(values, axis=0) * hz


def body_path(bones):
    """Returns (left [frames, 3], yaw_rad [frames]) of the pelvis on the ground plane."""
    left = bones["LeftUpperLeg"] - bones["RightUpperLeg"]
    left = left * np.array([1.0, 0.0, 1.0])
    left /= np.maximum(np.linalg.norm(left, axis=1, keepdims=True), 1e-9)
    return left, np.unwrap(np.arctan2(-left[:, 2], left[:, 0]))


def features(bones, hz):
    """Returns [frames, features], split as FEATURE_GROUPS."""
    left, yaw = body_path(bones)
    up = np.broadcast_to(np.array([0.0, 1.0, 0.0]), left.shape)
    forward = np.cross(left, up)
    axes = np.stack([left, up, forward], axis=1)
    leg_m = np.median(
        np.linalg.norm(bones["LeftUpperLeg"] - bones["LeftLowerLeg"], axis=1)
        + np.linalg.norm(bones["LeftLowerLeg"] - bones["LeftFoot"], axis=1)
    )
    directions = []
    for start, end in SEGMENTS:
        segment = bones[end] - bones[start]
        segment = segment / np.maximum(np.linalg.norm(segment, axis=1, keepdims=True), 1e-9)
        directions.append(np.einsum("fij,fj->fi", axes, segment))
    pose = np.concatenate(directions, axis=1)
    travel = np.einsum("fij,fj->fi", axes, _derivative(bones["Hips"], hz)) / leg_m
    height = bones["Hips"][:, 1:2] / leg_m
    turn = _derivative(yaw[:, None], hz)
    return np.concatenate([pose, _derivative(pose, hz), height, travel, turn], axis=1).astype(np.float32)


POSE_SIZE = 3 * len(SEGMENTS)
# (name, first column, end column, weight of the whole group)
FEATURE_GROUPS = (
    ("pose", 0, POSE_SIZE, 1.0),
    ("pose_speed", POSE_SIZE, 2 * POSE_SIZE, 1.0),
    ("height", 2 * POSE_SIZE, 2 * POSE_SIZE + 1, 0.25),
    ("travel", 2 * POSE_SIZE + 1, 2 * POSE_SIZE + 4, 1.0),
    ("turn", 2 * POSE_SIZE + 4, 2 * POSE_SIZE + 5, 0.25),
)


def nearest(queries, rows):
    """Returns (distance, index) of the closest row to each query."""
    squares = np.einsum("ij,ij->i", rows, rows)
    distances = np.empty(len(queries), dtype=np.float32)
    indices = np.empty(len(queries), dtype=np.int64)
    for start in range(0, len(queries), 512):
        chunk = queries[start : start + 512]
        table = squares[None, :] + np.einsum("ij,ij->i", chunk, chunk)[:, None] - 2.0 * chunk @ rows.T
        best = np.argmin(table, axis=1)
        indices[start : start + 512] = best
        distances[start : start + 512] = np.linalg.norm(chunk - rows[best], axis=1)
    return distances, indices


class HumanReference:
    """The motion capture takes as features, with the distance that counts as 1.0."""

    def __init__(self, takes):
        """takes: [(name, performance, {bone: positions}, hz)]; clips cut or mirrored from one recording share its
        performance."""
        self.names, self.performances, self.bones, self.hz, rows, self.first_row = [], [], [], [], [], []
        count = 0
        for name, performance, bones, hz in takes:
            self.names.append(name)
            self.performances.append(performance)
            self.bones.append(bones)
            self.hz.append(hz)
            self.first_row.append(count)
            rows.append(features(bones, hz))
            count += len(rows[-1])
        self.first_row.append(count)
        raw = np.concatenate(rows)
        self.scale = np.empty(raw.shape[1], dtype=np.float32)
        for _, first, end, weight in FEATURE_GROUPS:
            spread = math.sqrt(float(np.mean(np.var(raw[:, first:end], axis=0))))
            self.scale[first:end] = math.sqrt(weight / (end - first)) / max(spread, MIN_SPREAD)
        self.rows = raw * self.scale
        self.human_distance = self._distance_between_people()

    def _distance_between_people(self):
        performances = {}
        for take, performance in enumerate(self.performances):
            performances.setdefault(performance, []).append(take)
        if len(performances) < 2:
            raise ValueError("the human reference needs takes of at least two performances")
        distances = []
        for takes in performances.values():
            own = np.zeros(len(self.rows), dtype=bool)
            for take in takes:
                own[self.first_row[take] : self.first_row[take + 1]] = True
            first = self.first_row[takes[0]]
            sample = self.rows[first : self.first_row[takes[0] + 1] : 10]
            distances.append(nearest(sample, self.rows[~own])[0])
        return float(np.quantile(np.concatenate(distances), HUMAN_SHARE))

    def add_clip(self, name, bones, hz):
        """Counts a clip that was vetted against people as human too, without changing what 1.0 means."""
        self.names.append(name)
        self.performances.append(name)
        self.bones.append(bones)
        self.hz.append(hz)
        self.rows = np.concatenate([self.rows, features(bones, hz) * self.scale])
        self.first_row.append(len(self.rows))

    def distance(self, bones, hz):
        """Returns (human distance per frame, closest row per frame, {group: its share of the squared distance})."""
        queries = features(bones, hz) * self.scale
        distance, index = nearest(queries, self.rows)
        difference = np.square(queries - self.rows[index])
        parts = {name: difference[:, first:end].sum(axis=1) for name, first, end, _ in FEATURE_GROUPS}
        return distance / self.human_distance, index, parts

    def locate(self, row):
        """Returns (take, frame in the take) of a reference row."""
        take = int(np.searchsorted(self.first_row, row, side="right")) - 1
        return take, int(row) - self.first_row[take]


def _cache_key(paths):
    digest = hashlib.sha256(str(FEATURE_VERSION).encode())
    for path in (*paths, MANNEQUIN_GLB):
        with open(path, "rb") as handle:
            digest.update(hashlib.sha256(handle.read()).digest())
    return digest.hexdigest()[:16]


def load_takes(directory=CLIP_DIRECTORY):
    """Returns [(name, performance, bones, hz)] of the whole takes (MM_*), kept posed in scratch/motion_reference/."""
    paths = sorted(
        os.path.join(directory, name)
        for name in os.listdir(directory)
        if name.startswith("MM_") and name.endswith(".json.gz")
    )
    if not paths:
        raise ValueError(f"{directory} holds no MM_*.json.gz takes")
    cache = os.path.join(CACHE_DIRECTORY, _cache_key(paths) + ".npz")
    if os.path.isfile(cache):
        with np.load(cache) as stored:
            names = [str(name) for name in stored["names"]]
            bone_names = [str(name) for name in stored["bones"]]
            return [
                (
                    name,
                    str(stored["performances"][index]),
                    dict(zip(bone_names, np.moveaxis(stored[f"take{index}"], 1, 0), strict=True)),
                    float(stored["hz"][index]),
                )
                for index, name in enumerate(names)
            ]
    takes = []
    for path in paths:
        with gzip.open(path, "rt", encoding="utf-8") as handle:
            clip = json.load(handle)
        takes.append((clip["name"], clip["source"], clip_bones(clip), float(clip["fps"])))
    os.makedirs(CACHE_DIRECTORY, exist_ok=True)
    arrays = {f"take{index}": np.stack(list(bones.values()), 1) for index, (_, _, bones, _) in enumerate(takes)}
    np.savez(
        cache,
        names=np.array([name for name, _, _, _ in takes]),
        performances=np.array([performance for _, performance, _, _ in takes]),
        bones=np.array(list(takes[0][2])),
        hz=np.array([hz for _, _, _, hz in takes]),
        **arrays,
    )
    return takes


class Scenario:
    """One recorded input script of a trace."""

    def __init__(self, record, bone_names, hz):
        self.name = record["name"]
        self.start_stand_ticks = record["start_stand_ticks"]
        self.action_tick = record["action_tick"]
        self.animation = record["animation"]
        self.clip = record["clip"]
        self.hz = hz
        self.capsule_m = np.array(record["capsule_m"], dtype=np.float64).reshape(-1, 3)
        points = np.array(record["bones_m"], dtype=np.float64).reshape(len(self.capsule_m), len(bone_names), 3)
        self.bones = {name: points[:, index] for index, name in enumerate(bone_names)}


def read_trace(path):
    """Returns (scenarios, the character controller's speeds and accelerations)."""
    with open(path, encoding="utf-8") as handle:
        trace = json.load(handle)
    hz = 1.0 / trace["tick_sec"]
    return [Scenario(record, trace["bones"], hz) for record in trace["scenarios"]], trace["controller"]
