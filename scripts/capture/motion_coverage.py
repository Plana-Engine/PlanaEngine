"""Finds which moves of a character controller the motion capture takes never perform (used by motion_variants.py).

Every move (start, stop, turn or speed change of a walk or a run) is turned into the path the controller will drive
the capsule along, and compared with the path of the pelvis at every moment of every take. A move no recorded person
comes near is a gap: motion matching can only slide or warp something else there, and no search setting fixes that.
"""

import numpy as np

PATH_SEC = np.array([0.2, 0.4, 0.6, 0.8, 1.0])
LEAD_SEC = 0.3
CLOSE_PATH_M = 0.15
CLOSE_FACING_RAD = np.radians(25.0)
SWAY_WINDOW_SEC = 0.4
STEP_SEC = 1.0 / 60.0
MAX_SWING_RAD = 1.75  # core::GroundMaxSwingRad


def _step_velocity(velocity, desired, yaw, controller):
    """core::StepGroundVelocity over STEP_SEC; velocity and desired are (left, forward)."""
    if controller["face_before_accelerating"] and np.any(desired):
        facing = np.array([np.sin(yaw), np.cos(yaw)])
        desired = desired * np.clip(facing @ desired / np.linalg.norm(desired), 0.0, 1.0)
    goal_mps, speed_mps = float(np.linalg.norm(desired)), float(np.linalg.norm(velocity))
    slowing = goal_mps == 0.0 or (goal_mps < speed_mps and desired @ velocity > 0.0)
    limit = controller["ground_deceleration_mps2" if slowing else "ground_acceleration_mps2"] * STEP_SEC
    friction = controller["ground_turn_friction_per_sec"]
    turn_rate = np.radians(controller["turn_speed_deg_per_sec"])
    if friction > 0.0 and turn_rate > 0.0 and goal_mps > 1e-4 and speed_mps > 1e-4:
        turn = np.arctan2(velocity[1] * desired[0] - velocity[0] * desired[1], velocity @ desired)
        if 0.01 < abs(turn) < MAX_SWING_RAD:
            step = np.clip(turn * min(1.0, friction * STEP_SEC), -turn_rate * STEP_SEC, turn_rate * STEP_SEC)
            cos, sin = np.cos(step), np.sin(step)
            swung = np.array([velocity[0] * cos + velocity[1] * sin, velocity[1] * cos - velocity[0] * sin])
            return swung * (1.0 + np.clip(goal_mps - speed_mps, -limit, limit) / speed_mps)
    change = desired - velocity
    length = float(np.linalg.norm(change))
    return desired if length <= max(limit, 1e-5) else velocity + change * (limit / length)


def _turn_toward(yaw, goal, turn_rate):
    """core::FacingTurnStepRad over STEP_SEC."""
    step = turn_rate * STEP_SEC
    remaining = (goal - yaw + np.pi) % (2.0 * np.pi) - np.pi
    return yaw + float(np.clip(remaining * min(1.0, 3.0 * step / np.pi), -step, step))


def controller_path(speed_mps, goal_mps, angle_deg, controller):
    """Returns [path point, (left m, forward m, yaw)] after the stick changes, and the speed before it changed."""
    velocity = np.array([0.0, speed_mps])
    angle = np.radians(angle_deg)
    goal = goal_mps * np.array([np.sin(angle), np.cos(angle)])
    position, yaw, points = np.zeros(2), 0.0, []
    times = iter(PATH_SEC)
    wanted = next(times)
    for step in range(1, round(PATH_SEC[-1] / STEP_SEC) + 1):
        velocity = _step_velocity(velocity, goal, yaw, controller)
        position = position + velocity * STEP_SEC
        if goal_mps > 0.0:
            yaw = _turn_toward(yaw, angle, np.radians(controller["turn_speed_deg_per_sec"]))
        if step * STEP_SEC >= wanted - 1e-6:
            points.append([position[0], position[1], yaw])
            wanted = next(times, np.inf)
    return np.array(points)


def moves(controller):
    """Returns [(kind, Korean label, speed before, speed after, turn in degrees)]."""
    walk, run = controller["walk_speed_mps"], controller["sprint_speed_mps"]
    result = []
    for gait, speed in (("걷기", walk), ("달리기", run)):
        for angle in (0, 45, 90, 135, 180):
            result.append(("start", f"서 있다가 {angle}° 방향으로 {gait} 시작", 0.0, speed, angle))
        for angle in (45, 90, 135, 180):
            result.append(("turn", f"{gait} 중 {angle}° 방향 전환", speed, speed, angle))
        result.append(("steady", f"{gait} 유지", speed, speed, 0))
        result.append(("stop", f"{gait}에서 멈추기", speed, 0.0, 0))
    result.append(("speed", "걷다가 달리기", walk, run, 0))
    result.append(("speed", "달리다가 걷기", run, walk, 0))
    return result


def _smooth(values, frames):
    frames = max(1, frames | 1)
    padded = np.pad(values, ((frames // 2, frames // 2), (0, 0)), mode="edge")
    sums = np.cumsum(np.concatenate([np.zeros((1, values.shape[1])), padded]), axis=0)
    return (sums[frames:] - sums[:-frames]) / frames


def take_paths(reference, body_path):
    """Returns (paths [moments, path point, (left, forward, yaw)], speed before [moments], performance [moments])."""
    paths, speeds, performances = [], [], []
    for take, bones in enumerate(reference.bones):
        hz = reference.hz[take]
        lead = round(LEAD_SEC * hz)
        ahead = np.round(PATH_SEC * hz).astype(int)
        window = round(SWAY_WINDOW_SEC * hz)
        ground = _smooth(bones["Hips"][:, [0, 2]], window)
        yaw = _smooth(body_path(bones)[1][:, None], window)[:, 0]
        moments = np.arange(lead, len(ground) - ahead[-1])
        if len(moments) == 0:
            continue
        cos, sin = np.cos(yaw[moments]), np.sin(yaw[moments])
        steps = ground[moments[:, None] + ahead] - ground[moments][:, None]
        left = cos[:, None] * steps[..., 0] - sin[:, None] * steps[..., 1]
        forward = sin[:, None] * steps[..., 0] + cos[:, None] * steps[..., 1]
        paths.append(np.stack([left, forward, yaw[moments[:, None] + ahead] - yaw[moments][:, None]], axis=2))
        speeds.append(np.linalg.norm(ground[moments] - ground[moments - lead], axis=1) / LEAD_SEC)
        performances.append(np.full(len(moments), reference.performances[take], dtype=object))
    return np.concatenate(paths), np.concatenate(speeds), np.concatenate(performances)


class Coverage:
    """How close the recorded people come to a path of the capsule."""

    def __init__(self, reference, body_path):
        self.body_path = body_path
        self.paths, self.speeds, self.performances = take_paths(reference, body_path)

    def fit(self, wanted, speed_mps):
        """wanted: [path point, (left m, forward m, yaw)] at PATH_SEC, after moving at speed_mps."""
        path_m = np.linalg.norm(self.paths[..., :2] - wanted[None, :, :2], axis=2).mean(axis=1)
        path_m = path_m + np.abs(self.speeds - speed_mps) * LEAD_SEC
        facing = np.abs(self.paths[..., 2] - wanted[None, :, 2]).mean(axis=1)
        misfit = np.maximum(path_m / CLOSE_PATH_M, facing / CLOSE_FACING_RAD)
        best = int(np.argmin(misfit))
        return {
            "closest_path_cm": round(float(100.0 * path_m[best]), 1),
            "closest_facing_deg": round(float(np.degrees(facing[best])), 1),
            "misfit": round(float(misfit[best]), 2),
            "recordings": len(set(self.performances[misfit <= 1.0])),
            "closest_recording": str(self.performances[best]),
        }

    def moves(self, controller):
        """Returns one row per move of moves(controller)."""
        return [
            {"kind": kind, "label": label, "speed_mps": speed, "goal_mps": goal, "turn_deg": angle}
            | self.fit(controller_path(speed, goal, angle, controller), speed)
            for kind, label, speed, goal, angle in moves(controller)
        ]

    def at_tick(self, scenario, tick):
        """The fit of what the capsule of a trace did from tick on; None when the trace ends within the path."""
        ahead = np.round(PATH_SEC * scenario.hz).astype(int)
        lead = round(LEAD_SEC * scenario.hz)
        if tick < lead or tick + ahead[-1] >= len(scenario.capsule_m):
            return None
        ground = scenario.capsule_m[:, [0, 2]]
        yaw = _smooth(self.body_path(scenario.bones)[1][:, None], round(SWAY_WINDOW_SEC * scenario.hz))[:, 0]
        steps = ground[tick + ahead] - ground[tick]
        cos, sin = np.cos(yaw[tick]), np.sin(yaw[tick])
        left, forward = cos * steps[:, 0] - sin * steps[:, 1], sin * steps[:, 0] + cos * steps[:, 1]
        speed_mps = float(np.linalg.norm(ground[tick] - ground[tick - lead])) / LEAD_SEC
        return self.fit(np.stack([left, forward, yaw[tick + ahead] - yaw[tick]], axis=1), speed_mps)
