#!/usr/bin/env python3
"""Encodes an offline movie folder (`plana --write-movie <DIR>`, ARCHITECTURE 3.7 Offline Movie Output) into an MP4.

    python scripts/capture/encode_movie.py scratch/video/stage_clip
    python scripts/capture/encode_movie.py scratch/video/stage_clip --output scratch/video/stage_clip.mp4 --crf 20
    python scripts/capture/encode_movie.py movies/default movies/motion_matching --output compare.mp4  # side by side
    python scripts/capture/encode_movie.py movies/default movies/motion_matching --output compare_slow.mp4 --speed 0.5

Reads <DIR>/movie.json for the frame rate and file names, then runs ffmpeg: H.264 (yuv420p, plays everywhere) with
the folder's audio.wav as AAC. Several folders are placed side by side, left to right (same frame rate and height),
with the first folder's sound. --speed other than 1 plays slower or faster without sound. Output defaults to
<first DIR>.mp4 beside the folder. Needs ffmpeg on PATH (or --ffmpeg).
Standard library only.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys


def read_description(directory):
    """Returns the movie.json dict of a movie folder; raises ValueError when it is missing or incomplete."""
    path = os.path.join(directory, "movie.json")
    if not os.path.isfile(path):
        raise ValueError(f"{path} not found: is this a plana --write-movie folder?")
    with open(path, encoding="utf-8") as handle:
        description = json.load(handle)
    for key in ("frame_rate", "frame_pattern", "audio_path", "frame_count"):
        if key not in description:
            raise ValueError(f"{path} has no '{key}'")
    return description


def build_command(directories, descriptions, output, ffmpeg="ffmpeg", crf=18, speed=1.0):
    """Returns the ffmpeg argument list that encodes the folders' frames (side by side, left to right, when there are
    several) into output. At speed 1 the first folder's audio is kept; any other speed plays the frames slower or
    faster with no sound."""
    if len(directories) != len(descriptions) or not directories:
        raise ValueError("one movie.json per folder is needed")
    if speed <= 0:
        raise ValueError("speed must be positive")
    frame_rate = descriptions[0]["frame_rate"]
    for description in descriptions[1:]:
        if description["frame_rate"] != frame_rate:
            raise ValueError("side-by-side folders need the same frame rate")
    output_rate = frame_rate * speed
    rate_text = str(int(output_rate)) if float(output_rate).is_integer() else repr(output_rate)
    command = [ffmpeg, "-hide_banner", "-loglevel", "error", "-y"]
    for directory, description in zip(directories, descriptions, strict=True):
        command += ["-framerate", rate_text, "-i", os.path.join(directory, description["frame_pattern"])]
    with_audio = speed == 1.0
    if with_audio:
        command += ["-i", os.path.join(directories[0], descriptions[0]["audio_path"])]
    if len(directories) > 1:
        inputs = "".join(f"[{index}:v]" for index in range(len(directories)))
        command += ["-filter_complex", f"{inputs}hstack=inputs={len(directories)}:shortest=1[v]", "-map", "[v]"]
    else:
        command += ["-map", "0:v"]
    command += ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-crf", str(crf)]
    if with_audio:
        command += ["-map", f"{len(directories)}:a", "-c:a", "aac", "-b:a", "192k", "-shortest"]
    else:
        command += ["-an"]
    command.append(output)
    return command


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("directories", nargs="+", help="folders written by plana --write-movie (several: side by side)")
    parser.add_argument("--output", help="MP4 path (default: <first directory>.mp4)")
    parser.add_argument("--crf", type=int, default=18, help="H.264 quality, lower is better (default 18)")
    parser.add_argument("--speed", type=float, default=1.0, help="playback speed, e.g. 0.5 for half speed (no sound)")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="ffmpeg executable (default: ffmpeg on PATH)")
    parser.add_argument("--print-command", action="store_true", help="print the ffmpeg command and exit")
    args = parser.parse_args(argv)

    directories = [os.path.normpath(directory) for directory in args.directories]
    try:
        descriptions = [read_description(directory) for directory in directories]
        output = args.output or directories[0] + ".mp4"
        command = build_command(directories, descriptions, output, ffmpeg=args.ffmpeg, crf=args.crf, speed=args.speed)
    except ValueError as error:
        print(f"encode_movie: {error}", file=sys.stderr)
        return 1
    if args.print_command:
        print(subprocess.list2cmdline(command))
        return 0
    if shutil.which(args.ffmpeg) is None:
        print(f"encode_movie: '{args.ffmpeg}' not found; install ffmpeg or pass --ffmpeg", file=sys.stderr)
        return 1
    result = subprocess.run(command, check=False)
    if result.returncode != 0:
        return result.returncode
    frame_count = min(description["frame_count"] for description in descriptions)
    duration_sec = frame_count / (descriptions[0]["frame_rate"] * args.speed)
    print(f"{output}: {frame_count} frames, {duration_sec:.2f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
