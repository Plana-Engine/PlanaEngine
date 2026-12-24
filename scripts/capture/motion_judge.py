"""Turns the traces of a batch of motion variants into numbers, sheets and the next thing to fix (used by
motion_variants.py): how unlike a person each variant moves, where, why, and whether any recorded person makes that
move at all."""

import json
import os
import random

import motion_coverage
import motion_sheet
import motion_trace
import numpy as np

WORST_MOMENTS = 3
MOMENT_GAP_SEC = 0.5
# Added to <id>.metrics.json beside the engine's own numbers.
SHARE_METRIC = "unlike_human_time_pct"
PEAK_METRIC = "unlike_human_peak_ratio"
# People do shift their weight, so the human distance does not see a character that steps with no input.
UNASKED_STEP_METRIC = "idle.unasked_step_cm"
STANDING_FOOT_LIFT_CM = 1.0
CAUSES = {
    "pose": "a pose no recorded person takes (two clips blended, or a correction bends the body)",
    "pose_speed": "limbs jump faster than a person's (a clip switch or a correction snaps)",
    "height": "the hips are too high or too low",
    "travel": "the legs do not fit how fast the body travels (sliding)",
    "turn": "the body turns faster than the legs step",
}


def read_json(path):
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def write_json(path, value):
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        json.dump(value, handle, ensure_ascii=False, indent=1)
        handle.write("\n")


def unasked_step_cm(scenario):
    """How far a foot leaves the ground while nobody moves the character."""
    heights = np.stack([scenario.bones[f"{side}Foot"][:, 1] for side in ("Left", "Right")])
    return round(100.0 * float(np.max(heights - np.median(heights, axis=1, keepdims=True))), 2)


class Judge:
    """The human reference, loaded once for a batch."""

    def __init__(self, takes=None):
        self.reference = motion_trace.HumanReference(takes or motion_trace.load_takes())
        self.coverage = motion_coverage.Coverage(self.reference, motion_trace.body_path)

    def scored(self, trace_path):
        """Returns ([(scenario, distance, closest row, parts)], controller) of a trace's flat-ground scenarios."""
        scenarios, controller = motion_trace.read_trace(trace_path)
        rows = [
            (scenario, *self.reference.distance(scenario.bones, scenario.hz))
            for scenario in scenarios
            if scenario.name in motion_trace.SCORED_SCENARIOS
        ]
        if not rows:
            raise ValueError(f"{trace_path} holds none of the scenarios {', '.join(motion_trace.SCORED_SCENARIOS)}")
        return rows, controller

    def moments(self, rows):
        """Returns the WORST_MOMENTS least human ticks, one per scenario name and MOMENT_GAP_SEC, worst first."""
        ticks = [
            (float(distance[tick]), row, tick)
            for row, (scenario, distance, _, _) in enumerate(rows)
            for tick in range(scenario.action_tick, len(distance))
        ]
        ticks.sort(reverse=True)
        picked = []
        for value, row, tick in ticks:
            scenario, _, closest, parts = rows[row]
            time_sec = (tick - scenario.action_tick) / scenario.hz
            if any(p["scenario"] == scenario.name and abs(p["time_sec"] - time_sec) < MOMENT_GAP_SEC for p in picked):
                continue
            cause = max(parts, key=lambda name: float(parts[name][tick]))  # noqa: B023
            take, frame = self.reference.locate(closest[tick])
            picked.append(
                {
                    "scenario": scenario.name,
                    "row": row,
                    "tick": tick,
                    "time_sec": round(time_sec, 2),
                    "human_distance": round(value, 2),
                    "cause": cause,
                    "animation": scenario.animation[tick],
                    "switched_clip": scenario.animation[tick] != scenario.animation[max(0, tick - 2)],
                    "coverage": self.coverage.at_tick(scenario, tick),
                    "human": (take, frame),
                }
            )
            if len(picked) == WORST_MOMENTS:
                break
        return picked

    def judge(self, trace_path, sheet_path, title):
        """Writes the variant's sheet; returns {"metrics", "moments", "moves"}."""
        rows, controller = self.scored(trace_path)
        metrics = {}
        for name in motion_trace.SCORED_SCENARIOS:
            values = [d[s.action_tick :] for s, d, _, _ in rows if s.name == name]
            if values:
                metrics[f"{name}.{SHARE_METRIC}"] = round(100.0 * float(np.mean(np.concatenate(values) > 1.0)), 2)
                metrics[f"{name}.{PEAK_METRIC}"] = round(float(np.max(np.concatenate(values))), 2)
        every = np.concatenate([d[s.action_tick :] for s, d, _, _ in rows])
        metrics[f"all.{SHARE_METRIC}"] = round(100.0 * float(np.mean(every > 1.0)), 2)
        standing = [unasked_step_cm(scenario) for scenario, _, _, _ in rows if scenario.name == "idle"]
        if standing:
            metrics[UNASKED_STEP_METRIC] = max(standing)
        moments = self.moments(rows)
        motion_sheet.stack(self._sheet_rows(rows, moments, title), sheet_path)
        for moment in moments:
            del moment["row"], moment["human"]
        return {"metrics": metrics, "moments": moments, "moves": self.coverage.moves(controller)}

    def _sheet_rows(self, rows, moments, title):
        images = []
        for name in motion_trace.SCORED_SCENARIOS:
            same = [(s, d) for s, d, _, _ in rows if s.name == name]
            if same:
                scenario, distance = max(same, key=lambda pair: float(np.mean(pair[1][pair[0].action_tick :] > 1.0)))
                share = 100.0 * float(np.mean(distance[scenario.action_tick :] > 1.0))
                images.append(
                    motion_sheet.scenario_row(
                        scenario,
                        scenario.action_tick,
                        len(distance),
                        distance,
                        f"{title}  {name}: {share:.0f}% of the time unlike any recorded person",
                    )
                )
        for moment in moments:
            scenario, distance, _, _ = rows[moment["row"]]
            take, frame = moment["human"]
            images.append(
                motion_sheet.moment_row(
                    scenario,
                    moment["tick"],
                    distance,
                    motion_sheet.body_at(self.reference.bones[take], frame),
                    f"{moment['scenario']} {moment['time_sec']:+.2f}s  x{moment['human_distance']}: "
                    f"{CAUSES[moment['cause']]}  [{moment['animation']}]",
                )
            )
        return images

    def side_by_side(self, first_trace, second_trace, path):
        """Draws the same moments of two variants above each other, unnamed, with no numbers."""
        images = []
        pairs = zip(self.scored(first_trace)[0], self.scored(second_trace)[0], strict=True)
        seen = set()
        for (first, _, _, _), (second, _, _, _) in pairs:
            if first.name in seen:
                continue
            seen.add(first.name)
            for label, scenario in (("TOP", first), ("BOTTOM", second)):
                end = min(len(first.capsule_m), len(second.capsule_m))
                images.append(
                    motion_sheet.scenario_row(
                        scenario, scenario.action_tick, end, None, f"{label}  {first.name}", poses=16
                    )
                )
        return motion_sheet.stack(images, path)


def next_step(moment):
    """One line on what the worst moment needs; the order rules out what cannot help first."""
    coverage = moment["coverage"]
    if coverage and coverage["recordings"] == 0:
        return (
            f"no recording makes this move (the closest is {coverage['closest_path_cm']:.0f} cm and "
            f"{coverage['closest_facing_deg']:.0f} deg off): settings only trade one fault for another here. Slow the "
            "controller to a person's acceleration, or add a take of this move"
        )
    if moment["cause"] == "pose_speed" and moment["switched_clip"]:
        return "recordings of this move exist, but the switch into the clip snaps: change the search or the transition"
    if moment["cause"] == "travel":
        return "recordings of this move exist, but one of another speed plays: change the speed or trajectory weights"
    return "recordings of this move exist: find why the search does not pick them (search_cost in the trace)"


def blind_pair(folder, first, second, judge):
    """Writes the blind sheet of two variants and which one is on top; returns the sheet's path."""
    order = [first, second]
    random.SystemRandom().shuffle(order)
    results = os.path.join(folder, "results")
    sheet = os.path.join(results, "blind.png")
    judge.side_by_side(*(os.path.join(results, f"{variant}.trace.json") for variant in order), sheet)
    write_json(os.path.join(results, "blind.json"), {"top": order[0], "bottom": order[1]})
    return sheet
