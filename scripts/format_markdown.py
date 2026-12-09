#!/usr/bin/env python3
"""Formats (or checks) Markdown documents: one sentence per line (semantic line breaks).

    python3 scripts/format_markdown.py            # rewrite every tracked *.md in place
    python3 scripts/format_markdown.py --check    # exit 1 if any document is not formatted (used by CI)
    python3 scripts/format_markdown.py [--check] -- <files...>   # only the given files

A sentence ends at '.', '!' or '?' followed by a space and the start of the next sentence (a capital letter,
Hangul, a backtick, '[', '*', '"' or '('). Each sentence of a paragraph, list item or quote goes on its own line,
so two changes to different sentences of one paragraph never touch the same line and git merges them.
The rendered document does not change: Markdown joins the lines of a paragraph with a space.

Left as they are: fenced code, tables, headings, HTML, link definitions, text inside `code`, [link text] and
(parentheses), and splits after common abbreviations (e.g., i.e., vs., etc.).
A split never starts a line that Markdown would read as a new block (a list marker, '#', '>', '|', ...).
Lines are only split, never joined.
"""

from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent

FENCE = re.compile(r"^\s*(```|~~~)")
LIST_ITEM = re.compile(r"^(\s*(?:[-*+]|\d+[.)])\s+)(.*)$")
QUOTE = re.compile(r"^(\s*(?:>\s?)+)(.*)$")
SKIPPED_LINE = re.compile(r"^\s*(#|\||<|\[[^\]]+\]:|-{3,}\s*$|\*{3,}\s*$|_{3,}\s*$|={3,}\s*$)")
SENTENCE_START = re.compile(r"[A-Z가-힣`\[*\"(“]")
BLOCK_START = re.compile(r"([-+*]\s|\d+[.)]\s|#|>|\||=|<|```|~~~)")
ABBREVIATIONS = ("e.g.", "i.e.", "vs.", "etc.", "cf.", "approx.", "no.", "fig.", "mr.", "ms.", "dr.", "st.")
CLOSERS = "\"'”’*_"


def split_sentences(text: str) -> list[str]:
    """Splits one line of prose at sentence ends that sit outside code spans, brackets and parentheses."""
    pieces: list[str] = []
    start = 0
    depth = 0
    index = 0
    length = len(text)
    while index < length:
        character = text[index]
        if character == "`":
            run = len(text[index:]) - len(text[index:].lstrip("`"))
            close = text.find("`" * run, index + run)
            index = length if close < 0 else close + run
            continue
        if character in "[(":
            depth += 1
        elif character in "])":
            depth = max(depth - 1, 0)
        elif character in ".!?" and depth == 0:
            end = index + 1
            while end < length and text[end] in CLOSERS:
                end += 1
            gap = end
            while gap < length and text[gap] == " ":
                gap += 1
            if gap > end and gap < length and is_sentence_end(text, start, end, gap):
                pieces.append(text[start:end])
                start = gap
                index = gap
                continue
        index += 1
    pieces.append(text[start:])
    return pieces


def is_sentence_end(text: str, start: int, end: int, next_start: int) -> bool:
    if not SENTENCE_START.match(text, next_start) or BLOCK_START.match(text, next_start):
        return False
    words = text[start:end].rstrip(CLOSERS).split()
    if not words:
        return False
    last_word = words[-1].lower().lstrip("(\"'*_[")
    if last_word in ABBREVIATIONS:
        return False
    # A single-letter initial ("J. Smith") or a list-like number ("1. Next") is not a sentence end.
    return not re.fullmatch(r"[a-z0-9]\.", last_word)


def format_text(text: str) -> str:
    output: list[str] = []
    in_fence = False
    in_list = False
    previous_blank = True
    for line in text.split("\n"):
        if FENCE.match(line):
            in_fence = not in_fence
            output.append(line)
            previous_blank = False
            continue
        if in_fence or not line.strip() or SKIPPED_LINE.match(line) or line.endswith("  "):
            if not line.strip():
                previous_blank = True
            elif not in_fence and previous_blank and not line.startswith(" "):
                in_list = False
            output.append(line)
            if line.strip():
                previous_blank = False
            continue
        list_match = LIST_ITEM.match(line)
        quote_match = QUOTE.match(line)
        if list_match:
            in_list = True
            first_prefix = list_match.group(1)
            next_prefix = " " * len(first_prefix)
            body = list_match.group(2)
        elif quote_match:
            first_prefix = next_prefix = quote_match.group(1)
            body = quote_match.group(2)
        else:
            indent = line[: len(line) - len(line.lstrip(" "))]
            if previous_blank and not indent:
                in_list = False
            if len(indent) >= 4 and not in_list:
                # Indented code block.
                output.append(line)
                previous_blank = False
                continue
            first_prefix = next_prefix = indent
            body = line[len(indent) :]
        previous_blank = False
        sentences = split_sentences(body)
        output.append(first_prefix + sentences[0])
        output.extend(next_prefix + sentence for sentence in sentences[1:])
    return "\n".join(output)


def tracked_documents() -> list[str]:
    result = subprocess.run(
        ["git", "ls-files", "--", "*.md"], cwd=REPO_ROOT, capture_output=True, text=True, check=True
    )
    return [name for name in result.stdout.splitlines() if name]


def main(arguments: list[str]) -> int:
    check = False
    files: list[str] = []
    while arguments:
        argument = arguments.pop(0)
        if argument == "--check":
            check = True
        elif argument == "--":
            files = arguments
            break
        else:
            print(f"usage: {sys.argv[0]} [--check] [-- files...]", file=sys.stderr)
            return 2
    if not files:
        files = tracked_documents()
    unformatted: list[str] = []
    for name in files:
        path = Path(name) if Path(name).is_absolute() else REPO_ROOT / name
        if not path.is_file():
            continue
        original = path.read_text(encoding="utf-8")
        formatted = format_text(original)
        if formatted == original:
            continue
        if check:
            unformatted.append(name)
        else:
            path.write_text(formatted, encoding="utf-8", newline="\n")
    if unformatted:
        print("\n".join(f"not one sentence per line: {name}" for name in unformatted), file=sys.stderr)
        print(
            f"error: {len(unformatted)} Markdown file(s) not formatted (AGENTS.md rule `mechanical-formatting`). "
            "Run scripts/format.sh (or scripts/format.ps1).",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
