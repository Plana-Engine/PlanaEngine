#!/usr/bin/env python3
"""Builds a before/after comparison page from two lookdev_capture.py runs (docs/LOOKDEV.md).

    python scripts/capture/lookdev_compare.py --before scratch/lookdev/before --after scratch/lookdev/after
    python scripts/capture/lookdev_compare.py --after scratch/lookdev/chisa            # one run: a plain contact sheet

Writes <out>/index.html plus before/ and after/ image copies (default out: scratch/lookdev/compare_<b>_vs_<a>/).
Open index.html in a browser, or publish the folder as one page (images go beside it as files). The page shows
each preset x shot x view as side by side, a drag slider, or an amplified difference computed in the browser.
"""

import argparse
import html
import json
import os
import shutil
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TEMPLATE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "lookdev_compare.html")


def load_run(path):
    manifest_path = os.path.join(path, "manifest.json")
    if not os.path.isfile(manifest_path):
        sys.exit(f"{manifest_path} not found (run scripts/capture/lookdev_capture.py first)")
    with open(manifest_path, encoding="utf-8") as handle:
        return json.load(handle)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--before", default=None, help="capture folder of the reference run")
    parser.add_argument("--after", required=True, help="capture folder of the changed run")
    parser.add_argument("--out", default=None)
    parser.add_argument("--title", default=None, help="page heading (default: '<before> vs <after>')")
    args = parser.parse_args()

    runs = {"after": (args.after, load_run(args.after))}
    if args.before:
        runs["before"] = (args.before, load_run(args.before))
    labels = {side: manifest["label"] for side, (_, manifest) in runs.items()}
    default_name = (
        f"compare_{labels['before']}_vs_{labels['after']}" if "before" in runs else f"sheet_{labels['after']}"
    )
    output_directory = os.path.abspath(args.out or os.path.join(ROOT, "scratch", "lookdev", default_name))
    os.makedirs(output_directory, exist_ok=True)

    keys = []
    available = {}
    for side, (folder, manifest) in runs.items():
        os.makedirs(os.path.join(output_directory, side), exist_ok=True)
        available[side] = set()
        for image in manifest["images"]:
            shutil.copyfile(os.path.join(folder, image["file"]), os.path.join(output_directory, side, image["file"]))
            key = (image["preset"], image["shot"], image["view"], image["file"])
            available[side].add(image["file"])
            if key not in keys:
                keys.append(key)

    items = [
        {
            "preset": p,
            "shot": s,
            "view": v,
            "file": f,
            "before": f in available.get("before", ()),
            "after": f in available["after"],
        }
        for p, s, v, f in keys
    ]
    meta = {
        side: {k: manifest.get(k) for k in ("label", "git", "exe", "width", "height", "patches", "seconds")}
        for side, (_, manifest) in runs.items()
    }
    title = args.title or (f"{labels['before']} vs {labels['after']}" if "before" in runs else labels["after"])
    with open(TEMPLATE, encoding="utf-8") as handle:
        page = handle.read()
    page = page.replace("__TITLE__", html.escape(title))
    page = page.replace("__DATA__", json.dumps({"items": items, "runs": meta}).replace("</", "<\\/"))
    with open(os.path.join(output_directory, "index.html"), "w", encoding="utf-8", newline="\n") as handle:
        handle.write(page)
    print(f"[lookdev_compare] {len(items)} entries -> {os.path.join(output_directory, 'index.html')}")


if __name__ == "__main__":
    main()
