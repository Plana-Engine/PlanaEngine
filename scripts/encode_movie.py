#!/usr/bin/env python3
"""Encodes an offline movie folder (`plana --write-movie <DIR>`, ARCHITECTURE 3.6 Offline Movie Output) into an MP4.

    python scripts/encode_movie.py scratch/video/stage_clip
    python scripts/encode_movie.py scratch/video/stage_clip --output scratch/video/stage_clip.mp4 --crf 20

Reads <DIR>/movie.json for the frame rate and file names, then runs ffmpeg: H.264 (yuv420p, plays everywhere) with
the folder's audio.wav as AAC. Output defaults to <DIR>.mp4 beside the folder. Needs ffmpeg on PATH (or --ffmpeg).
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


def build_command(directory, description, output, ffmpeg="ffmpeg", crf=18):
    """Returns the ffmpeg argument list that muxes the folder's frames and audio into output."""
    frame_rate = description["frame_rate"]
    rate_text = str(int(frame_rate)) if float(frame_rate).is_integer() else repr(frame_rate)
    return [
        ffmpeg,
        "-hide_banner",
        "-loglevel",
        "error",
        "-y",
        "-framerate",
        rate_text,
        "-i",
        os.path.join(directory, description["frame_pattern"]),
        "-i",
        os.path.join(directory, description["audio_path"]),
        "-c:v",
        "libx264",
        "-pix_fmt",
        "yuv420p",
        "-crf",
        str(crf),
        "-c:a",
        "aac",
        "-b:a",
        "192k",
        "-shortest",
        output,
    ]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("directory", help="folder written by plana --write-movie")
    parser.add_argument("--output", help="MP4 path (default: <directory>.mp4)")
    parser.add_argument("--crf", type=int, default=18, help="H.264 quality, lower is better (default 18)")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="ffmpeg executable (default: ffmpeg on PATH)")
    parser.add_argument("--print-command", action="store_true", help="print the ffmpeg command and exit")
    args = parser.parse_args(argv)

    directory = os.path.normpath(args.directory)
    try:
        description = read_description(directory)
    except ValueError as error:
        print(f"encode_movie: {error}", file=sys.stderr)
        return 1
    output = args.output or directory + ".mp4"
    command = build_command(directory, description, output, ffmpeg=args.ffmpeg, crf=args.crf)
    if args.print_command:
        print(subprocess.list2cmdline(command))
        return 0
    if shutil.which(args.ffmpeg) is None:
        print(f"encode_movie: '{args.ffmpeg}' not found; install ffmpeg or pass --ffmpeg", file=sys.stderr)
        return 1
    result = subprocess.run(command, check=False)
    if result.returncode != 0:
        return result.returncode
    seconds = description["frame_count"] / description["frame_rate"]
    print(f"{output}: {description['frame_count']} frames, {seconds:.2f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
