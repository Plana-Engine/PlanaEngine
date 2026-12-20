"""Writes the engine's small synthesized sounds into content/audio/ (no recorded material, so they carry no license
terms): blip.wav, a 0.1 s 1 kHz tone with a short fade in and out that tests and samples play as a one-shot sound,
and hum.wav, a 1 s 220 Hz tone long enough for tests to watch a sound change while it plays.

Run it again after changing a sound; the files are committed."""

import math
import os
import struct
import wave

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
AUDIO = os.path.join(ROOT, "content", "audio")
SAMPLE_RATE_HZ = 48000


def write_mono_wav(path, samples):
    with wave.open(path, "wb") as output:
        output.setnchannels(1)
        output.setsampwidth(2)
        output.setframerate(SAMPLE_RATE_HZ)
        output.writeframes(b"".join(struct.pack("<h", round(max(-1.0, min(1.0, value)) * 32767)) for value in samples))


def tone(duration_sec, pitch_hz):
    frame_count = round(SAMPLE_RATE_HZ * duration_sec)
    fade_frames = SAMPLE_RATE_HZ // 200
    samples = []
    for frame in range(frame_count):
        envelope = min(1.0, frame / fade_frames, (frame_count - 1 - frame) / fade_frames)
        samples.append(0.5 * envelope * math.sin(2.0 * math.pi * pitch_hz * frame / SAMPLE_RATE_HZ))
    return samples


def main():
    write_mono_wav(os.path.join(AUDIO, "blip.wav"), tone(0.1, 1000.0))
    write_mono_wav(os.path.join(AUDIO, "hum.wav"), tone(1.0, 220.0))
    print("wrote content/audio/blip.wav and hum.wav")


if __name__ == "__main__":
    main()
