#!/usr/bin/env python3
"""Writes the standard mannequin's forward walk and run loops from gait parameters, at the speeds the game uses.

Planted feet roll over heel, sole and ball and move back at exactly the clip's speed, the legs reach them by IK, and
the swing leg, trunk and arms follow typical human joint angles. Every loop starts at the left heel strike and is the
same on both sides, so clips of neighbouring speeds blend without fighting each other. The output has the format of
scripts/retarget_humanoid_clips.py; run scripts/generate_mpfb2_human.py afterwards to bake it into the mannequin.

Usage:
  python scripts/author_gait_clips.py [--only WalkFwd ...]
Only the standard library is used.
"""

from __future__ import annotations

import argparse
import dataclasses
import gzip
import json
import math
import pathlib
import sys

sys.dont_write_bytecode = True  # importing a sibling script must leave no __pycache__

from retarget_humanoid_clips import (  # noqa: E402
    HUMANOID_ORDER,
    HUMANOID_PARENT,
    STANDING_HIPS_NORMALIZED,
    Mannequin,
    Quat,
    Vector,
    leg_segments,
    move_ankle,
    q_axis_angle,
    q_conj,
    q_identity,
    q_multiply,
    q_normalize,
    q_rotate,
    q_slerp,
    v_add,
)

FPS = 60
TOE_LENGTH_M = 0.065  # ball of the foot to the toe tip
HEEL_BACK_M = 0.045  # ankle to the rear edge of the heel, along the sole
KNEE_ARRIVAL = 0.6  # share of the stance knee's speed the swing leg lands with
TAU = 2.0 * math.pi


@dataclasses.dataclass
class Gait:
    """One forward gait. Angles in degrees; forward, up and toes-down are positive; phase 0 is the left heel strike."""

    name: str
    speed_mps: float
    cycle_frames: int  # one stride (two steps)
    duty: float  # share of the stride a foot is on the ground
    min_stance_knee: float  # sets the hips height
    bob_m: float  # hips rise and fall, from the middle
    highest_phase: float
    foot_half_width_m: float
    stance_pitch: list[tuple[float, float]]  # (share of stance, sole pitch)
    swing_thigh: list[tuple[float, float]]  # (share of swing, angle from vertical)
    swing_knee: list[tuple[float, float]]
    swing_pitch: list[tuple[float, float]]
    pelvis_pitch: float
    pelvis_yaw: float
    pelvis_list: float
    sway_m: float
    torso_lean: float
    shoulder_yaw: float
    arm_center: float
    arm_swing: float
    arm_out: float
    arm_in_turn: float  # turns the forearm in front of the body
    elbow: float
    elbow_swing: float


# fmt: off
GAITS = [
    Gait(
        name="WalkFwd", speed_mps=0.9, cycle_frames=74, duty=0.63, min_stance_knee=6.0,
        bob_m=0.014, highest_phase=0.31, foot_half_width_m=0.082,
        stance_pitch=[(0.0, -15.0), (0.16, 0.0), (0.6, 0.0), (0.82, 14.0), (1.0, 48.0)],
        swing_thigh=[(0.32, 10.0), (0.66, 22.0)], swing_knee=[(0.30, 56.0), (0.68, 25.0)],
        swing_pitch=[(0.14, 56.0), (0.5, 12.0), (0.8, -12.0)],
        pelvis_pitch=2.0, pelvis_yaw=7.0, pelvis_list=3.0, sway_m=0.022, torso_lean=1.0, shoulder_yaw=3.0,
        arm_center=-2.0, arm_swing=12.0, arm_out=11.0, arm_in_turn=6.0, elbow=20.0, elbow_swing=5.0,
    ),
    Gait(
        name="WalkFast", speed_mps=1.6, cycle_frames=60, duty=0.59, min_stance_knee=7.0,
        bob_m=0.026, highest_phase=0.30, foot_half_width_m=0.078,
        stance_pitch=[(0.0, -22.0), (0.14, 0.0), (0.52, 0.0), (0.78, 18.0), (1.0, 58.0)],
        swing_thigh=[(0.30, 12.0), (0.64, 28.0)], swing_knee=[(0.28, 64.0), (0.68, 29.0)],
        swing_pitch=[(0.13, 66.0), (0.5, 12.0), (0.8, -18.0)],
        pelvis_pitch=3.0, pelvis_yaw=9.0, pelvis_list=4.0, sway_m=0.018, torso_lean=3.0, shoulder_yaw=6.0,
        arm_center=-3.0, arm_swing=22.0, arm_out=11.0, arm_in_turn=7.0, elbow=28.0, elbow_swing=10.0,
    ),
    Gait(
        name="RunFwd", speed_mps=2.7, cycle_frames=44, duty=0.40, min_stance_knee=16.0,
        bob_m=0.036, highest_phase=0.45, foot_half_width_m=0.058,
        stance_pitch=[(0.0, -8.0), (0.15, 0.0), (0.5, 0.0), (0.75, 20.0), (1.0, 58.0)],
        swing_thigh=[(0.40, 12.0), (0.72, 34.0)], swing_knee=[(0.38, 86.0), (0.72, 53.0)],
        swing_pitch=[(0.2, 78.0), (0.45, 56.0), (0.75, 10.0)],
        pelvis_pitch=5.0, pelvis_yaw=9.0, pelvis_list=4.0, sway_m=0.010, torso_lean=6.0, shoulder_yaw=9.0,
        arm_center=-12.0, arm_swing=24.0, arm_out=16.0, arm_in_turn=20.0, elbow=82.0, elbow_swing=8.0,
    ),
    Gait(
        name="RunFast", speed_mps=4.0, cycle_frames=42, duty=0.32, min_stance_knee=16.0,
        bob_m=0.040, highest_phase=0.41, foot_half_width_m=0.052,
        stance_pitch=[(0.0, -6.0), (0.12, 0.0), (0.45, 0.0), (0.75, 26.0), (1.0, 64.0)],
        swing_thigh=[(0.38, 8.0), (0.70, 46.0)], swing_knee=[(0.40, 108.0), (0.70, 72.0)],
        swing_pitch=[(0.2, 94.0), (0.45, 80.0), (0.75, 22.0)],
        pelvis_pitch=7.0, pelvis_yaw=10.0, pelvis_list=5.0, sway_m=0.008, torso_lean=9.0, shoulder_yaw=13.0,
        arm_center=-14.0, arm_swing=34.0, arm_out=18.0, arm_in_turn=20.0, elbow=90.0, elbow_swing=12.0,
    ),
]
# fmt: on


def rotation(axis: str, angle_deg: float) -> Quat:
    return q_axis_angle([float(axis == name) for name in "xyz"], math.radians(angle_deg))


def rotations(*steps: tuple[str, float]) -> Quat:
    """Product of axis rotations, the last one applied first."""
    result = q_identity()
    for axis, angle_deg in steps:
        result = q_multiply(result, rotation(axis, angle_deg))
    return q_normalize(result)


def spline(knots: list[tuple[float, float]], start_slope: float, end_slope: float, x: float) -> float:
    """Cubic spline through the knots with the given end slopes (smooth speed and acceleration)."""
    n = len(knots) - 1
    h = [knots[i + 1][0] - knots[i][0] for i in range(n)]
    slope = [(knots[i + 1][1] - knots[i][1]) / h[i] for i in range(n)]
    # Solve the tridiagonal system for the second derivatives.
    diagonal = [2.0 * h[0]] + [2.0 * (h[i - 1] + h[i]) for i in range(1, n)] + [2.0 * h[-1]]
    right = [slope[0] - start_slope] + [slope[i] - slope[i - 1] for i in range(1, n)] + [end_slope - slope[-1]]
    right = [6.0 * r for r in right]
    for i in range(1, n + 1):
        factor = h[i - 1] / diagonal[i - 1]
        diagonal[i] -= factor * h[i - 1]
        right[i] -= factor * right[i - 1]
    second = [0.0] * (n + 1)
    second[n] = right[n] / diagonal[n]
    for i in range(n - 1, -1, -1):
        second[i] = (right[i] - h[i] * second[i + 1]) / diagonal[i]
    i = max(0, min(n - 1, sum(1 for k in knots[1:] if k[0] <= x)))
    a, b = knots[i + 1][0] - x, x - knots[i][0]
    return (
        (second[i] * a**3 + second[i + 1] * b**3) / (6.0 * h[i])
        + (knots[i][1] / h[i] - second[i] * h[i] / 6.0) * a
        + (knots[i + 1][1] / h[i] - second[i + 1] * h[i] / 6.0) * b
    )


def stance_pitch(gait: Gait, share: float) -> float:
    """Sole pitch on the ground: monotone between the knots, so a flat sole stays exactly flat."""
    knots = gait.stance_pitch
    for (x0, y0), (x1, y1) in zip(knots, knots[1:], strict=False):
        if share <= x1:
            t = (share - x0) / (x1 - x0)
            if y1 > 0.0:  # heel lifting: keeps accelerating until the toes leave the ground
                rise = y1 - y0
                start_slope, end_slope = 0.0 if y0 == 0.0 else 0.6 * rise, 1.45 * rise
                eased = rise * (3.0 * t**2 - 2.0 * t**3)
                return y0 + eased + start_slope * (t - 2.0 * t**2 + t**3) + end_slope * (t**3 - t**2)
            return y0 + (y1 - y0) * (1.0 - (1.0 - t) ** 2)
    return knots[-1][1]


def toe_lift(pitch: float) -> float:
    """Pitch of the toes themselves while the foot rolls off them."""
    over = max(0.0, pitch - 25.0)
    return over * over / (over + 25.0)


class Walker:
    def __init__(self, gait: Gait, mannequin: Mannequin) -> None:
        self.gait = gait
        self.mannequin = mannequin
        self.cycle_sec = gait.cycle_frames / FPS
        self.hips_height_m = mannequin.pelvis_height_m
        self.ball_ahead_m = math.sqrt(
            mannequin.foot_length["left"] ** 2 - (mannequin.ankle_height_m - mannequin.ball_height_m["left"]) ** 2
        )
        # The foot's path on the ground is placed where the legs reach it with the hips highest.
        low, high = -0.3, 0.1
        for _ in range(24):
            first, second = low + (high - low) / 3.0, high - (high - low) / 3.0
            if self.reach_height(first) < self.reach_height(second):
                low = first
            else:
                high = second
        self.hips_height_m = self.reach_height(0.5 * (low + high))

    # -- trunk

    def hips_at(self, phase: float) -> tuple[Vector, Quat]:
        gait = self.gait
        bob = gait.bob_m * math.cos(2.0 * TAU * (phase - gait.highest_phase))
        sway = gait.sway_m * math.cos(TAU * (phase - 0.5 * gait.duty))
        turn = rotations(
            ("y", -gait.pelvis_yaw * math.cos(TAU * phase)),
            ("z", gait.pelvis_list * math.sin(TAU * (phase + 0.07))),
            ("x", gait.pelvis_pitch),
        )
        return [sway, self.hips_height_m + bob, 0.0], turn

    def hip_joint(self, phase: float) -> Vector:
        """Left hip joint (the right one is the same, half a cycle later, mirrored)."""
        hips, turn = self.hips_at(phase)
        return v_add(hips, q_rotate(turn, self.mannequin.hip_offset["left"]))

    # -- left leg, seen from the side

    def stance_ankle(self, share: float) -> tuple[float, float, float]:
        """Ankle (ahead of the hips, height) and sole pitch while the foot is on the ground."""
        gait = self.gait
        length = gait.speed_mps * gait.duty * self.cycle_sec
        ahead = self.stance_center_m + length * (0.5 - share)
        pitch = stance_pitch(gait, share)
        angle = math.radians(pitch)
        if pitch < 0.0:
            pivot, arm = (-HEEL_BACK_M, 0.0), (HEEL_BACK_M, self.mannequin.ankle_height_m)
        else:
            ball_height = self.mannequin.ball_height_m["left"]
            toes = math.radians(toe_lift(pitch))  # late in the push-off the ball lifts too and the toe tip holds
            pivot = (
                self.ball_ahead_m + TOE_LENGTH_M * (1.0 - math.cos(toes)),
                ball_height + TOE_LENGTH_M * math.sin(toes),
            )
            arm = (-self.ball_ahead_m, self.mannequin.ankle_height_m - ball_height)
        z = pivot[0] + arm[0] * math.cos(angle) + arm[1] * math.sin(angle)
        y = pivot[1] - arm[0] * math.sin(angle) + arm[1] * math.cos(angle)
        return ahead + z, y, pitch

    def stance_angles(self, share: float) -> tuple[float, float, float]:
        """Thigh angle, knee flexion and sole pitch that put the ankle on its ground path."""
        z, y, pitch = self.stance_ankle(share)
        hip = self.hip_joint(share * self.gait.duty)
        dz, dy = z - hip[2], y - hip[1]
        upper, lower = self.mannequin.leg_lengths["left"]
        distance = min(math.hypot(dz, dy), 0.9999 * (upper + lower))
        knee = math.pi - math.acos((upper**2 + lower**2 - distance**2) / (2.0 * upper * lower))
        lead = math.acos((upper**2 + distance**2 - lower**2) / (2.0 * upper * distance))
        return math.degrees(math.atan2(dz, -dy) + lead), math.degrees(knee), pitch

    def reach_height(self, stance_center_m: float) -> float:
        """Hips height at which the straightest supporting knee keeps min_stance_knee."""
        self.stance_center_m = stance_center_m
        low, high = 0.8 * self.mannequin.pelvis_height_m, 1.05 * self.mannequin.pelvis_height_m
        for _ in range(24):
            self.hips_height_m = 0.5 * (low + high)
            straightest = min(self.stance_angles(k / 40.0)[1] for k in range(41))
            if straightest > self.gait.min_stance_knee:
                low = self.hips_height_m
            else:
                high = self.hips_height_m
        return low

    def leg_angles(self, phase: float) -> tuple[float, float, float]:
        gait = self.gait
        phase %= 1.0
        if phase <= gait.duty:
            return self.stance_angles(phase / gait.duty)
        share = (phase - gait.duty) / (1.0 - gait.duty)
        lift, strike = self.stance_angles(1.0), self.stance_angles(0.0)
        step = 0.01
        before, after = self.stance_angles(1.0 - step), self.stance_angles(step)
        scale = (1.0 - gait.duty) / gait.duty / step
        result = []
        for k, knots in enumerate((gait.swing_thigh, gait.swing_knee, gait.swing_pitch)):
            path = [(0.0, lift[k]), *knots, (1.0, strike[k])]
            # The knee starts to give only at the impact: arriving at its full speed would overextend it first.
            arrival = KNEE_ARRIVAL if k == 1 else 1.0
            end_slope = (after[k] - strike[k]) * scale * arrival
            result.append(spline(path, (lift[k] - before[k]) * scale, end_slope, share))
        return result[0], result[1], result[2]

    # -- whole pose

    def pose(self, phase: float) -> tuple[Vector, dict[str, Quat]]:
        gait = self.gait
        hips, pelvis = self.hips_at(phase)
        world = {"hips": pelvis}
        chest = rotations(
            ("y", gait.shoulder_yaw * math.cos(TAU * phase)),
            ("z", -0.4 * gait.pelvis_list * math.sin(TAU * (phase + 0.07))),
            ("x", gait.torso_lean + (0.8 + 0.25 * gait.torso_lean) * math.cos(2.0 * TAU * (phase - 0.1))),
        )
        head = rotations(("y", 0.15 * gait.shoulder_yaw * math.cos(TAU * phase)), ("x", 0.25 * gait.torso_lean))
        world["spine"] = q_slerp(pelvis, chest, 0.4)
        world["chest"] = q_slerp(pelvis, chest, 0.8)
        world["upperChest"] = chest
        world["neck"] = q_slerp(chest, head, 0.5)
        world["head"] = head
        for side, sign, start in (("left", 1.0, 0.0), ("right", -1.0, 0.5)):
            self.add_arm(world, chest, side, sign, phase + start)
            thigh, knee, _ = self.leg_angles(phase + start)
            world[f"{side}UpperLeg"] = rotation("x", -thigh)
            world[f"{side}LowerLeg"] = rotation("x", knee - thigh)
            pitch = self.leg_angles(phase + start)[2]
            out = rotation("y", 5.0 * sign)
            world[f"{side}Foot"] = q_multiply(out, rotation("x", pitch))
            world[f"{side}Toes"] = q_multiply(out, rotation("x", self.toe_pitch(phase + start, pitch)))
        pose = {bone: self.local(world, bone) for bone in HUMANOID_ORDER}
        for side, sign in (("left", 1.0), ("right", -1.0)):
            leg = leg_segments(hips, pose, self.mannequin, side)
            ankle_x = leg[0][0] + leg[1][0] + leg[2][0]
            move_ankle(pose, side, leg, [sign * gait.foot_half_width_m - ankle_x, 0.0, 0.0])
        return hips, pose

    def toe_pitch(self, phase: float, pitch: float) -> float:
        """Toes stay flat while the heel lifts, then line up with the foot during the swing."""
        phase %= 1.0
        if phase <= self.gait.duty:
            return min(pitch, 0.0) + toe_lift(pitch)
        share = min(1.0, (phase - self.gait.duty) / (1.0 - self.gait.duty) / 0.35)
        lifted = toe_lift(max(pitch, 0.0))
        return lifted + (pitch - lifted) * share * share * (3.0 - 2.0 * share)

    def add_arm(self, world: dict[str, Quat], chest: Quat, side: str, sign: float, phase: float) -> None:
        """The arm swings against the leg of its side; phase is that leg's. The forearm lags a little behind."""
        gait = self.gait
        forward = -math.cos(TAU * (phase - 0.03))
        swing = gait.arm_center + gait.arm_swing * forward
        elbow = gait.elbow - gait.elbow_swing * math.cos(TAU * (phase - 0.08))
        shoulder = rotation("y", -sign * 0.12 * gait.arm_swing * forward)
        world[f"{side}Shoulder"] = q_normalize(q_multiply(chest, shoulder))
        upper = rotations(("x", -swing), ("z", -sign * (90.0 - gait.arm_out)), ("x", gait.arm_in_turn))
        world[f"{side}UpperArm"] = q_normalize(q_multiply(chest, upper))
        world[f"{side}LowerArm"] = q_normalize(q_multiply(world[f"{side}UpperArm"], rotation("y", -sign * elbow)))
        hand = rotation("y", -sign * (6.0 - 5.0 * math.cos(TAU * (phase - 0.14))))
        world[f"{side}Hand"] = q_normalize(q_multiply(world[f"{side}LowerArm"], hand))

    def local(self, world: dict[str, Quat], bone: str) -> Quat:
        parent = HUMANOID_PARENT[bone]
        return q_normalize(q_multiply(q_conj(world[parent]), world[bone])) if parent else world[bone]


def build_clip(gait: Gait, mannequin: Mannequin) -> dict:
    walker = Walker(gait, mannequin)
    to_normalized = STANDING_HIPS_NORMALIZED / mannequin.pelvis_height_m
    frames = []
    for frame in range(gait.cycle_frames + 1):
        hips, pose = walker.pose((frame % gait.cycle_frames) / gait.cycle_frames)
        frames.append(
            {
                "hips": [round(v * to_normalized, 5) for v in hips],
                "rotations": {bone: [round(c, 5) for c in pose[bone]] for bone in HUMANOID_ORDER},
            }
        )
    return {
        "name": gait.name,
        "source": "PlanaEngine, scripts/author_gait_clips.py",
        "license": "CC0 1.0",
        "fps": FPS,
        "loop": True,
        "speed_mps": gait.speed_mps,
        "velocity_mps": [0.0, gait.speed_mps],
        "frames": frames,
    }


def main() -> None:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    model_directory = repo_root / "content" / "models" / "mpfb2_human"
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=pathlib.Path, default=model_directory / "clips")
    parser.add_argument("--only", nargs="*", default=None, help="clip names to write (default: all)")
    args = parser.parse_args()
    mannequin = Mannequin(model_directory / "mpfb2_human.glb")
    for gait in GAITS:
        if args.only and gait.name not in args.only:
            continue
        text = json.dumps(build_clip(gait, mannequin), separators=(",", ":")) + "\n"
        (args.out / f"{gait.name}.json.gz").write_bytes(gzip.compress(text.encode("utf-8"), mtime=0))
        print(f"[gait] {gait.name}: {gait.cycle_frames} frames, {gait.speed_mps:.2f} m/s")


if __name__ == "__main__":
    main()
