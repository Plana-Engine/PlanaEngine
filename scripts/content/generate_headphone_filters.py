#!/usr/bin/env python3
"""Makes engine/content/audio/headphones/ku100.filters, the head-related filters headphone sound is placed with, from
the SADIE II measurements of a Neumann KU 100 dummy head (University of York, Apache-2.0).

    python3 scripts/content/generate_headphone_filters.py <sadie_d1.sofa>
Needs h5py and numpy. The measurement file (36 MB) is not committed; Valve keeps a copy of it at
https://github.com/ValveSoftware/steam-audio/blob/v4.8.1/core/data/hrtf/sadie_d1.sofa

Each measured response becomes an arrival delay and a minimum-phase filter, which 64 samples hold to about 0.3 dB.
Both ears are averaged into one left ear, and the engine mirrors it for the right one, so nothing pulls to a side.
The layout is read by engine/audio/src/headphones.rs.
"""

from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

import h5py
import numpy as np

REPO_ROOT = Path(__file__).resolve().parents[2]
OUTPUT_PATH = REPO_ROOT / "engine/content" / "audio" / "headphones" / "ku100.filters"

SAMPLE_RATE_HZ = 48000
TAP_COUNT = 64
ELEVATIONS_DEG = range(-90, 91, 15)
AZIMUTHS_DEG = range(0, 360, 5)
TAP_SCALE = 8192
DELAY_SCALE = 256
FFT_SIZE = 1024
# The measurement says nothing reliable outside this range: below it the room and the short window, above it the
# microphone.
MEASURED_FROM_HZ = 200
MEASURED_TO_HZ = 18000
ARRIVAL_BELOW_HZ = 3000


def minimum_phase(magnitude: np.ndarray) -> np.ndarray:
    full = np.concatenate([magnitude, magnitude[-2:0:-1]])
    cepstrum = np.fft.ifft(np.log(full)).real
    fold = np.zeros(FFT_SIZE)
    fold[0] = fold[FFT_SIZE // 2] = 1.0
    fold[1 : FFT_SIZE // 2] = 2.0
    return np.fft.ifft(np.exp(np.fft.fft(cepstrum * fold))).real


def arrival_frames(measured: np.ndarray, minimum: np.ndarray) -> float:
    """How much later the measured response comes than its minimum-phase version: their best match below 3 kHz, where
    a listener hears arrival times and one peak stands out."""
    upsample = 16
    spectrum = np.fft.rfft(measured, FFT_SIZE) * np.conj(np.fft.rfft(minimum, FFT_SIZE))
    spectrum *= np.fft.rfftfreq(FFT_SIZE, 1.0 / SAMPLE_RATE_HZ) < ARRIVAL_BELOW_HZ
    correlation = np.fft.irfft(spectrum, FFT_SIZE * upsample)
    return int(np.argmax(correlation[: FFT_SIZE * upsample // 2])) / upsample


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("sofa", help="the measurements, a .sofa file")
    with h5py.File(parser.parse_args().sofa) as sofa:
        if sofa["Data.SamplingRate"][0] != SAMPLE_RATE_HZ:
            raise ValueError(f"expected responses at {SAMPLE_RATE_HZ} Hz")
        # SOFA azimuth turns left from the front, elevation goes up.
        positions = np.round(sofa["SourcePosition"][:, :2], 1)
        responses = sofa["Data.IR"][:]

    frequencies = np.fft.rfftfreq(FFT_SIZE, 1.0 / SAMPLE_RATE_HZ)
    low, high = np.searchsorted(frequencies, [MEASURED_FROM_HZ, MEASURED_TO_HZ])

    def response(azimuth: int, elevation: int, ear: int) -> np.ndarray:
        turn = np.abs((positions[:, 0] - azimuth + 180.0) % 360.0 - 180.0)
        if abs(elevation) == 90:
            turn[:] = 0.0
        distance = turn + np.abs(positions[:, 1] - elevation)
        nearest = int(np.argmin(distance))
        if distance[nearest] > 0.5:
            raise ValueError(f"no measurement at azimuth {azimuth}, elevation {elevation}")
        return responses[nearest, ear]

    def spectrum_of(measured: np.ndarray) -> np.ndarray:
        magnitude = np.abs(np.fft.rfft(measured, FFT_SIZE))
        magnitude[:low] = magnitude[low]
        magnitude[high:] = magnitude[high]
        return np.maximum(magnitude, 1.0e-3)

    magnitudes = np.zeros((len(ELEVATIONS_DEG), len(AZIMUTHS_DEG), FFT_SIZE // 2 + 1))
    delays = np.zeros(magnitudes.shape[:2])
    for row, elevation in enumerate(ELEVATIONS_DEG):
        for column, azimuth in enumerate(AZIMUTHS_DEG):
            ears = [response(azimuth, elevation, 0), response(-azimuth % 360, elevation, 1)]
            spectra = [spectrum_of(ear) for ear in ears]
            magnitudes[row, column] = np.sqrt(spectra[0] * spectra[1])
            delays[row, column] = np.mean(
                [arrival_frames(ear, minimum_phase(spectrum)) for ear, spectrum in zip(ears, spectra, strict=True)]
            )
    delays -= delays.min()

    # A sound from everywhere at once is as loud as without the filters.
    ring_areas = np.maximum(np.cos(np.radians(list(ELEVATIONS_DEG))), 1.0e-3)
    power = (magnitudes**2).mean(axis=(1, 2)) @ ring_areas / ring_areas.sum()
    magnitudes /= np.sqrt(power)

    fade_count = TAP_COUNT // 4
    fade = np.cos(np.linspace(0.0, np.pi / 2.0, fade_count)) ** 2
    header = struct.pack("<4sIIII", b"PHPF", SAMPLE_RATE_HZ, TAP_COUNT, len(ELEVATIONS_DEG), len(AZIMUTHS_DEG))
    body = bytearray()
    for row in range(len(ELEVATIONS_DEG)):
        for column in range(len(AZIMUTHS_DEG)):
            taps = minimum_phase(magnitudes[row, column])[:TAP_COUNT].copy()
            taps[-fade_count:] *= fade
            values = np.concatenate([[delays[row, column] * DELAY_SCALE], taps * TAP_SCALE]).round()
            if np.abs(values).max() > np.iinfo(np.int16).max:
                raise ValueError("a value does not fit 16 bits")
            body += values.astype("<i2").tobytes()
    OUTPUT_PATH.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT_PATH.write_bytes(header + bytes(body))
    print(f"{OUTPUT_PATH}: {len(header) + len(body)} bytes, longest delay {delays.max():.1f} frames")
    return 0


if __name__ == "__main__":
    sys.exit(main())
