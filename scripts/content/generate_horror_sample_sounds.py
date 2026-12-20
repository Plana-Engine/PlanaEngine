"""Writes the horror sample's synthesized sound effects into games/horror_sample/content/audio/ (no recorded
material, so they carry no license terms). Each sound is built from tones and seeded noise, so the files come out the
same on every run.

Run it again after changing a sound; the files are committed."""

import math
import os
import random
import sys

sys.dont_write_bytecode = True  # Importing sibling scripts must not leave __pycache__ behind.
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "check"))
from format_json import write_canonical  # noqa: E402
from generate_engine_sounds import SAMPLE_RATE_HZ, write_mono_wav  # noqa: E402

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
SOUNDS = os.path.join(ROOT, "games", "horror_sample", "content", "audio")


def frames(duration_sec):
    return int(duration_sec * SAMPLE_RATE_HZ)


def envelope(frame, frame_count, attack_sec, release_sec):
    attack = max(1, frames(attack_sec))
    release = max(1, frames(release_sec))
    return max(0.0, min(1.0, frame / attack, (frame_count - 1 - frame) / release))


def low_pass(samples, cutoff_hz):
    alpha = 1.0 - math.exp(-2.0 * math.pi * cutoff_hz / SAMPLE_RATE_HZ)
    out, state = [], 0.0
    for value in samples:
        state += alpha * (value - state)
        out.append(state)
    return out


def noise(random_source, count):
    return [random_source.uniform(-1.0, 1.0) for _ in range(count)]


def door_open(random_source):
    """A creaking hinge: a buzzy tone whose pitch wanders, over a little air."""
    count = frames(0.9)
    hiss = low_pass(noise(random_source, count), 2500.0)
    samples, phase = [], 0.0
    for frame in range(count):
        t = frame / SAMPLE_RATE_HZ
        pitch = 180.0 + 90.0 * math.sin(2.0 * math.pi * 1.3 * t) + 40.0 * math.sin(2.0 * math.pi * 7.0 * t)
        phase += pitch / SAMPLE_RATE_HZ
        saw = 2.0 * (phase - math.floor(phase + 0.5))
        samples.append(envelope(frame, count, 0.05, 0.2) * (0.25 * saw + 0.08 * hiss[frame]))
    return low_pass(samples, 3000.0)


def thud(random_source, duration_sec, pitch_hz, level):
    """A low knock: a falling sine and a short burst of dull noise."""
    count = frames(duration_sec)
    burst = low_pass(noise(random_source, count), 900.0)
    samples = []
    for frame in range(count):
        t = frame / SAMPLE_RATE_HZ
        body = math.sin(2.0 * math.pi * pitch_hz * t * (1.0 - 0.4 * t / duration_sec)) * math.exp(-t * 18.0)
        samples.append(
            level * envelope(frame, count, 0.002, 0.05) * (0.8 * body + 0.6 * burst[frame] * math.exp(-t * 40.0))
        )
    return samples


def door_close(random_source):
    return thud(random_source, 0.45, 70.0, 0.9)


def footstep(random_source):
    return thud(random_source, 0.18, 95.0, 0.7)


def door_locked(random_source):
    """A rattling handle: three quick metallic clicks."""
    count = frames(0.5)
    samples = [0.0] * count
    for start_sec in (0.0, 0.13, 0.24):
        start = frames(start_sec)
        click = low_pass(noise(random_source, frames(0.06)), 6000.0)
        for offset, value in enumerate(click):
            t = offset / SAMPLE_RATE_HZ
            ring = math.sin(2.0 * math.pi * 1800.0 * t)
            samples[start + offset] += 0.5 * math.exp(-t * 70.0) * (value + 0.6 * ring)
    return samples


def drawer_slide(random_source):
    """A wooden drawer running out: rough noise that swells and stops with a knock."""
    count = frames(0.45)
    scrape = low_pass(noise(random_source, count), 1200.0)
    samples = []
    for frame in range(count):
        t = frame / SAMPLE_RATE_HZ
        grain = 0.6 + 0.4 * math.sin(2.0 * math.pi * 31.0 * t)
        samples.append(0.7 * envelope(frame, count, 0.08, 0.04) * grain * scrape[frame])
    knock = thud(random_source, 0.12, 160.0, 0.5)
    for offset, value in enumerate(knock):
        samples[count - len(knock) + offset] += value
    return samples


def key_pickup(random_source):
    """Keys on a ring: a few bright pings."""
    count = frames(0.5)
    samples = [0.0] * count
    for start_sec, pitch_hz in ((0.0, 3100.0), (0.06, 4300.0), (0.15, 3700.0), (0.22, 5200.0)):
        start = frames(start_sec)
        for offset in range(count - start):
            t = offset / SAMPLE_RATE_HZ
            samples[start + offset] += 0.18 * math.exp(-t * 22.0) * math.sin(2.0 * math.pi * pitch_hz * t)
    return samples


def paper(random_source):
    """A sheet of paper picked up: crackling bursts of thin noise."""
    count = frames(0.4)
    hiss = noise(random_source, count)
    smooth = low_pass(hiss, 4000.0)
    crackle = [1.0 if random_source.random() < 0.02 else 0.3 for _ in range(count)]
    return [
        0.6 * envelope(frame, count, 0.02, 0.1) * crackle[frame] * (hiss[frame] - smooth[frame])
        for frame in range(count)
    ]


def fridge_hum(random_source):
    """A refrigerator's hum: 50 Hz and its harmonics with a slow wobble, a whole number of cycles of every part so it
    loops without a seam."""
    duration_sec = 2.0
    count = frames(duration_sec)
    samples = []
    for frame in range(count):
        t = frame / SAMPLE_RATE_HZ
        wobble = 1.0 + 0.15 * math.sin(2.0 * math.pi * 0.5 * t)
        tone = 0.5 * math.sin(2.0 * math.pi * 50.0 * t) + 0.3 * math.sin(2.0 * math.pi * 100.0 * t)
        tone += 0.15 * math.sin(2.0 * math.pi * 150.0 * t) + 0.05 * math.sin(2.0 * math.pi * 300.0 * t)
        samples.append(0.25 * wobble * tone)
    return samples


def drip(random_source):
    """A drop of water: a short tone sliding up, then a faint ring."""
    count = frames(0.35)
    samples = []
    phase = 0.0
    for frame in range(count):
        t = frame / SAMPLE_RATE_HZ
        pitch = 900.0 + 1400.0 * min(1.0, t / 0.04)
        phase += pitch / SAMPLE_RATE_HZ
        samples.append(0.4 * math.exp(-t * 18.0) * math.sin(2.0 * math.pi * phase))
    return samples


def chaser_sting(random_source):
    """The chaser's reveal (games/horror_sample/content/sequences/chaser_reveal.sequence.json): a low, uneasy drone
    while the body lies still and rises, a hit with a dissonant high cluster when the close-up cuts in at 4.6 s, and a
    ringing tail into the last shot."""
    count = frames(7.4)
    hit_sec = 4.6
    hiss = low_pass(noise(random_source, count), 2500.0)
    crack = noise(random_source, count)
    samples = []
    for frame in range(count):
        t = frame / SAMPLE_RATE_HZ
        drone = min(1.0, t / 3.0) * (1.0 - 0.6 * max(0.0, min(1.0, (t - hit_sec) / 2.0)))
        drone *= envelope(frame, count, 0.05, 0.8)
        tone = 0.45 * math.sin(2.0 * math.pi * 55.0 * t) + 0.3 * math.sin(2.0 * math.pi * 58.3 * t)
        value = 0.35 * drone * (tone + 0.25 * hiss[frame])
        since_hit = t - hit_sec
        if since_hit >= 0.0:
            ring = math.exp(-since_hit / 1.1)
            cluster = sum(math.sin(2.0 * math.pi * pitch * t) for pitch in (622.3, 659.3, 698.5, 740.0)) / 4.0
            boom = math.sin(2.0 * math.pi * (38.0 + 30.0 * math.exp(-since_hit * 8.0)) * since_hit)
            value += 0.35 * ring * cluster + 0.5 * math.exp(-since_hit / 0.5) * boom
            value += 0.4 * math.exp(-since_hit / 0.04) * crack[frame]
        samples.append(max(-1.0, min(1.0, value)))
    return samples


SOUND_MAKERS = {
    "door_open": door_open,
    "door_close": door_close,
    "door_locked": door_locked,
    "drawer_slide": drawer_slide,
    "key_pickup": key_pickup,
    "paper": paper,
    "footstep_1": footstep,
    "footstep_2": footstep,
    "footstep_3": footstep,
    "fridge_hum": fridge_hum,
    "drip": drip,
    "chaser_sting": chaser_sting,
}
SOUND_CUES = {
    "door_open": (["door_open"], {"max_distance_m": 20.0}),
    "door_close": (["door_close"], {"max_distance_m": 25.0}),
    "door_locked": (["door_locked"], {"max_distance_m": 15.0}),
    "drawer_slide": (["drawer_slide"], {"max_distance_m": 10.0}),
    "key_pickup": (["key_pickup"], {"max_distance_m": 8.0}),
    "paper": (["paper"], {"max_distance_m": 6.0}),
    "footstep": (["footstep_1", "footstep_2", "footstep_3"], {"max_distance_m": 25.0, "volume_variation_db": 3.0}),
    "fridge_hum": (["fridge_hum"], {"max_distance_m": 8.0, "volume_db": -6.0}),
    "drip": (["drip"], {"max_distance_m": 12.0, "volume_variation_db": 4.0}),
}


def main():
    os.makedirs(SOUNDS, exist_ok=True)
    for name, make in SOUND_MAKERS.items():
        write_mono_wav(os.path.join(SOUNDS, f"{name}.wav"), make(random.Random(name)))
    for name, (sounds, keys) in SOUND_CUES.items():
        cue = {"schema_version": 1, "sounds": [f"game://audio/{sound}.wav" for sound in sounds], **keys}
        write_canonical(os.path.join(SOUNDS, f"{name}.soundcue.json"), cue)
    print(f"wrote {len(SOUND_MAKERS)} sounds and {len(SOUND_CUES)} sound cues into games/horror_sample/content/audio")


if __name__ == "__main__":
    main()
