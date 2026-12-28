"""Measures what each added clip does to motion matching (used by motion_variants.py clips): how long the search plays
it, which moves look less human without it, and whether the feet slide more. The clips themselves count as human here:
they were vetted, and the moves they fill are the ones no recorded person makes."""

import copy
import gzip
import json
import os

import motion_clips
import motion_trace
import numpy as np

CLIP_URL = "engine://models/mpfb2_human/mpfb2_human.glb/anim_"
EVERY_CLIP = "with_every_clip"
NO_CLIP = "without_new_clips"
# A move of 2 seconds changes by this much when the search lands on a neighbouring frame.
NOTICEABLE_PCT = 5.0


def _name(url):
    return url.rpartition("anim_")[2].removesuffix("Mirror")


def with_clips(variant, names):
    """Returns the variant with the named clips and their mirrors added to its motion matching search, for every situation."""
    graph = variant["PlayerComponents"]["AnimationGraphPlayer"]["Graph"]
    with open(
        os.path.join(motion_trace.ROOT, "engine", "content", graph.removeprefix("engine://")), encoding="utf-8"
    ) as handle:
        settings = json.load(handle).get("MotionMatching")
    if settings is None:
        raise ValueError(f"{graph} does not search clips by motion matching")
    result = copy.deepcopy(variant)
    patch = result.setdefault("GraphPatch", {}).setdefault("MotionMatching", {})
    added = {f"{CLIP_URL}{name}{mirror}": {} for name in names for mirror in ("", "Mirror")}
    patch["Clips"] = patch.get("Clips", settings["Clips"]) | added
    return result


def variants_of(variant, names):
    """Returns {variant id: variant}: no new clip, all of them, and all but one for each."""
    twice = sorted({name for name in names if names.count(name) > 1})
    if twice:
        raise ValueError(f"named twice: {', '.join(twice)}")
    result = {NO_CLIP: with_clips(variant, []), EVERY_CLIP: with_clips(variant, names)}
    for name in names:
        result[name] = with_clips(variant, [other for other in names if other != name])
    return result


def add_clips(reference, names):
    """Adds the named clips and their mirrors to the human reference."""
    for name in (f"{name}{mirror}" for name in names for mirror in ("", "Mirror")):
        path = os.path.join(motion_trace.CLIP_DIRECTORY, f"{name}.json.gz")
        if not os.path.isfile(path):
            raise ValueError(f"no clip {path}: copy it there, run generate_mpfb2_human.py and build first")
        with gzip.open(path, "rt", encoding="utf-8") as handle:
            clip = json.load(handle)
        reference.add_clip(name, motion_trace.clip_bones(clip), float(clip["fps"]))


def _flat_scenarios(trace_path):
    scenarios = motion_trace.read_trace(trace_path)[0]
    return [scenario for scenario in scenarios if not scenario.name.startswith(("jump", "stairs", "slope"))]


def fault_shares(limits, trace_path):
    """Returns {fault: average share of what people stay under} over the flat-ground scenarios of a trace."""
    shares = [
        limits.share_of_limit(
            {name: points[scenario.action_tick :] for name, points in scenario.bones.items()}, scenario.hz
        )
        for scenario in _flat_scenarios(trace_path)
    ]
    return {name: sum(share[name] for share in shares) / len(shares) for name in motion_clips.LIMITED_FAULTS}


def unlike_human_pct(reference, trace_path):
    """Returns {scenario name: share of the time unlike a recorded person} of every flat-ground scenario of a trace."""
    ticks = {}
    for scenario in _flat_scenarios(trace_path):
        distance = reference.distance(scenario.bones, scenario.hz)[0][scenario.action_tick :]
        ticks.setdefault(scenario.name, []).append(distance)
    return {name: 100.0 * float(np.mean(np.concatenate(values) > 1.0)) for name, values in ticks.items()}


def played_sec(trace_path):
    """Returns {clip name: {scenario name: seconds it was the chosen clip}}, mirrors counted with their clip."""
    result = {}
    for scenario in motion_trace.read_trace(trace_path)[0]:
        for url in scenario.animation[scenario.action_tick :]:
            moves = result.setdefault(_name(url), {})
            moves[scenario.name] = moves.get(scenario.name, 0.0) + 1.0 / scenario.hz
    return result


def _changes(before, after):
    changed = sorted(((after[name] - before[name], name) for name in before), key=lambda pair: -abs(pair[0]))
    return ", ".join(
        f"{name} {before[name]:.0f} -> {after[name]:.0f}%" for delta, name in changed if abs(delta) >= NOTICEABLE_PCT
    )


def _mean(shares):
    return sum(shares.values()) / len(shares)


def _faults_text(faults):
    return ", ".join(f"{name.rpartition('_')[0]} {share:.2f}" for name, share in faults.items())


def report(names, shares, faults, played):
    """shares: {variant id: {scenario: pct}}, faults: {variant id: fault_shares}, played: played_sec of EVERY_CLIP.
    Returns the lines to print."""
    every, none = shares[EVERY_CLIP], shares[NO_CLIP]
    lines = [
        f"unlike a person, average of {len(every)} moves: {_mean(none):.1f}% without the new clips, "
        f"{_mean(every):.1f}% with all of them",
        f"  {_changes(none, every) or 'no move changes noticeably'}",
        f"  of what people stay under (1.0): {_faults_text(faults[NO_CLIP])} without them, "
        f"{_faults_text(faults[EVERY_CLIP])} with them",
    ]
    keep = []
    for name in names:
        moves = played.get(name, {})
        if not moves:
            lines.append(f"\n{name}: never played. Leave it out")
            continue
        where = ", ".join(f"{move} {sec:.1f}s" for move, sec in sorted(moves.items(), key=lambda pair: -pair[1]))
        gain = _mean(shares[name]) - _mean(every)
        lines.append(f"\n{name}: played {sum(moves.values()):.1f}s ({where})")
        lines.append(
            f"  without it {gain:+.1f} points; {_changes(every, shares[name]) or 'no move changes noticeably'}"
        )
        lines.append(f"  faults without it: {_faults_text(faults[name])}")
        if gain > 0.0:
            keep.append(name)
        else:
            lines.append("  the others do as well without it: leave it out")
    lines.append(f"\nworth keeping: {' '.join(keep) or 'none'}")
    if len(keep) < len(names) and keep:
        lines.append("run clips again with only these: clips that stand in for each other both look useless here")
    elif keep:
        lines.append(f"then let a separate judge compare {NO_CLIP} and {EVERY_CLIP}")
    return lines
