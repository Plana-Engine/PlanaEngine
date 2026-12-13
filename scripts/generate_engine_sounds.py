"""Writes the engine's small synthesized sounds into content/audio/ (no recorded material, so they carry no license
terms): blip.wav, a 0.1 s 1 kHz tone with a short fade in and out that tests and samples play as a one-shot sound.

Run it again after changing a sound; the files are committed."""

import math
import os
import struct
import wave

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
AUDIO = os.path.join(ROOT, "content", "audio")
SAMPLE_RATE_HZ = 48000


def write_mono_wav(path, samples):
    with wave.open(path, "wb") as output:
        output.setnchannels(1)
        output.setsampwidth(2)
        output.setframerate(SAMPLE_RATE_HZ)
        output.writeframes(b"".join(struct.pack("<h", round(max(-1.0, min(1.0, value)) * 32767)) for value in samples))


def blip():
    frame_count = SAMPLE_RATE_HZ // 10
    fade_frames = SAMPLE_RATE_HZ // 200
    samples = []
    for frame in range(frame_count):
        envelope = min(1.0, frame / fade_frames, (frame_count - 1 - frame) / fade_frames)
        samples.append(0.5 * envelope * math.sin(2.0 * math.pi * 1000.0 * frame / SAMPLE_RATE_HZ))
    return samples


def main():
    write_mono_wav(os.path.join(AUDIO, "blip.wav"), blip())
    print("wrote content/audio/blip.wav")


if __name__ == "__main__":
    main()
