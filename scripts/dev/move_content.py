#!/usr/bin/env python3
"""Moves the engine's content from content/ to engine/content/ and changes everything in the checkout that names it.

    python3 -B scripts/dev/move_content.py [--check]

Run it on a clean checkout of the newest commit; the tree may have changed since the last run, so it searches by pattern
and says which rules met nothing and which lines it left alone although they name the folder. engine:// paths, the
content of the games, and the folders of an installed engine and of a game's package stay as they are.
"""

# ruff: noqa: E501
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TEXT = (".rs", ".py", ".ps1", ".md", ".txt", ".yml", ".toml", ".gitignore", ".gitattributes", ".bat", ".sh", ".slang")
# Records of their day, tests of an installed engine or package, and what tells about both.
UNTOUCHED = (
    "docs/research/",
    "content/",
    "engine/content/",
    "tools/launcher/",
    "scripts/dev/move_content.py",
    "tools/compare/cpp/",
)
# Python: what stands for the checkout before / "content" or , "content".
PYTHON_ROOT = r"\b(?:motion_trace\.ROOT|self\.root|REPO_ROOT|ROOT|repo_root|parents\[2\])"
# A path in prose, a comment or a string that starts with the folder.
PATH = r"(?<![\w/.<>*\\:\"-])content/"


def engine_path_in_game_document(match: re.Match) -> str:
    """A game's document writes content/ for its own folder too: the engine's is meant when only that has the file."""
    is_of_engine = (ROOT / "engine/content" / match[1]).exists()
    is_of_game = any(ROOT.glob(f"games/*/content/{match[1]}"))
    return f"`engine/content/{match[1]}`" if is_of_engine and not is_of_game else match[0]


# (files, pattern, replacement, whether it must meet something)
RULES = [
    # Rust: from a crate's own folder or from a file in it.
    (r"engine/[^/]+/.*\.rs", r"(?<!/)(\"(?:\{\})?/?)\.\./\.\./content\b", r"\1../content", True),
    (r"tools/[^/]+/.*\.rs", r"(?<!/)(\"/?)\.\./\.\./content\b", r"\1../../engine/content", True),
    (r"tools/.*\.rs", r"\.\./\.\./\.\./\.\./content/", "../../../../engine/content/", True),
    (r"engine/.*\.rs", r"(include_\w+!\(\"(?:\.\./)+)\.\./content/", r"\1content/", True),
    (r"(engine|tools)/.*\.rs", r"\b(repository(?:\(\))?)\.join\(\"content(?=[\"/])", r'\1.join("engine/content', True),
    (r"(engine/(core/tests/all/json|particles/tests/all/files|ui/tests/all/components))\.rs",
     r"\broot\.join\(\"content\"\)", 'root.join("engine/content")', True),
    (r"tools/cooker/tests/all/game_packages\.rs", r"\[\"games/demo\", \"content\"", '["games/demo", "engine/content"', True),
    (r"tools/cli/src/cooking\.rs", r"\bcheckout\.join\(\"content\"\)", 'checkout.join("engine/content")', True),
    (r"tools/compare/compare_levels\.py", r"for source in \(ROOT / content\)\.iterdir\(\):",
     'for source in (ROOT / ("engine/content" if content == "content" else content)).iterdir():', True),
    (r"\.github/workflows/outside-game-trial\.yml", r"@\('content'\)", "@('engine/content')", False),
    (r"tools/playtest/src/drawn\.rs", r"\bcook\(\"content\"\)", 'cook("engine/content")', True),
    (r"tools/cooker/tests/all/.*\.rs", r"\"\.\./scripts/content/", '"../../scripts/content/', True),
    # The engine finds it: beside a program as content/, in a checkout as engine/content/.
    (r"engine/platform/src/file_system\.rs", r"files\.mount_content_of\(executable_folder, ",
     'files.mount_content_of(executable_folder, "content", ', True),
    (r"engine/platform/src/file_system\.rs",
     r"    fn mount_content_of\(&mut self, root: &Path, priority: i32, config: &FileSystemConfig\) \{\n"
     r"        self\.mount_folder\(\"engine\", &root\.join\(\"content\"\), priority, Access::ReadWrite\);\n",
     "    fn mount_content_of(\n        &mut self,\n        root: &Path,\n        engine_content: &str,\n        priority: i32,\n"
     "        config: &FileSystemConfig,\n    ) {\n        let content = root.join(engine_content);\n"
     '        self.mount_folder("engine", &content, priority, Access::ReadWrite);\n', True),
    (r"engine/platform/src/file_system\.rs", r"&root\.join\(\"content/cooked\"\)", '&content.join("cooked")', True),
    (r"engine/platform/src/file_system\.rs",
     r"            if folder\.join\(\"content\"\)\.exists\(\) \{\n                self\.mount_content_of\(folder, priority, config\);",
     '            let content = if is_repository {\n                "engine/content"\n            } else {\n                "content"\n'
     "            };\n            if folder.join(content).exists() {\n"
     "                self.mount_content_of(folder, content, priority, config);", True),
    (r"engine/platform/tests/all/file_system\.rs", r"root\.join\(\"content/ui", 'root.join("engine/content/ui', True),
    (r"engine/platform/src/crash\.rs", r"\[\"Cargo\.toml\", \"content\", \"engine\"\]", '["Cargo.toml", "engine/content"]', True),
    (r"engine/platform/tests/all/crash\.rs",
     r"checkout\.join\(\"content\"\)\)\.unwrap\(\);\n\s*std::fs::create_dir_all\(checkout\.join\(\"engine\"\)\)",
     'checkout.join("engine/content"))', True),
    (r"engine/world/src/prefab/template\.rs", r"the root content/ folder", "the engine's content/ folder", True),
    # Packages keep their folders; only where the packager reads the engine's files changes.
    (r"tools/cooker/tests/all/game_packages\.rs", r"(?<![\w/])\"content/(?!cooked\"|scenes/level)", '"engine/content/', True),
    (r"tools/cooker/tests/all/game_packages\.rs", r"write_cooked_assets\(&folder, \"content\"", 'write_cooked_assets(&folder, "engine/content"', True),
    (r"tools/cooker/tests/all/game_packages\.rs", r"folder\.path\(\"content\"\)", 'folder.path("engine/content")', True),
    (r"tools/cooker/tests/all/game_packages\.rs", r"in \[\"content\", \"bin/content\"\]", 'in ["engine/content", "bin/content"]', True),
    # Python and PowerShell.
    (r".*\.py", PYTHON_ROOT + r" / (f?)\"content(?=[\"/])", lambda m: m[0].replace('"content', '"engine/content'), True),
    (r".*\.py", r"(os\.path\.join\(\s*)(" + PYTHON_ROOT + r"), \"content\"", r'\1\2, "engine", "content"', True),
    (r"scripts/dev/launcher\.ps1", r"(Join-Path \$(?:RepoRoot|Dir\.FullName)) \"content\"", r'\1 "engine/content"', True),
    (r"scripts/check/format_json\.py", r"(?<=\")content/", "engine/content/", True),
    (r"scripts/dev/clean_leftovers\.py", r"\"content/local\"", '"engine/content/local"', True),
    (r"tests/scripts/test_clean_leftovers\.py", r"(?:(?<![\w/*])|(?<=\\n)|(?<=\\n/))content/local", "engine/content/local", True),
    (r"tests/scripts/test_clean_leftovers\.py", r"os\.path\.join\((merged, |repo, |)\"content\"", r'os.path.join(\1"engine", "content"', True),
    (r"tests/scripts/test_committed_scenes_are_prefab_instances\.py", r"\"content(?=[\"/])", '"engine/content', True),
    (r"tests/scripts/test_format_code\.py", r"\"content/", '"engine/content/', True),
    (r"tests/scripts/test_format_code\.py", r"\(self\.root / \"engine\"\)\.mkdir\(\)", '(self.root / "engine").mkdir(exist_ok=True)', True),
    (r"scripts/release/\w+\.py", r"\broot / \"content\"", 'root / "engine/content"', True),
    # A release has the folder as content/, as before, so nobody downloads it again.
    (r"scripts/release/build_release\.py",
     r"path\.relative_to\(root\)\.as_posix\(\): path for path in tracked_files\(root, \"content\"\)",
     'f"content/{path.relative_to(content).as_posix()}": path for path in tracked_files(root, "engine/content")', True),
    (r"scripts/release/build_release\.py",
     r"    packs\[\"cooked\"\] = \{path\.relative_to\(root\)\.as_posix\(\): path for path in files_below\(root / \"engine/content\" / \"cooked\"\)\}",
     '    cooked = content / "cooked"\n'
     '    packs["cooked"] = {f"content/cooked/{path.relative_to(cooked).as_posix()}": path for path in files_below(cooked)}', True),
    (r"scripts/release/build_release\.py", r"(?m)^    packs\[\"content\"\] = ", '    content = root / "engine/content"\n    packs["content"] = ', True),
    (r"scripts/release/check_release\.py",
     r"    for cooked in \[\"content/cooked\", (f\"games/\{name\}/content/cooked\")\]:\n        for file in build_release\.files_below\(root / cooked\):\n"
     r"            link\(file, build / cooked / file\.relative_to\(root / cooked\)\)",
     '    for source, cooked in [\n        ("engine/content/cooked", "content/cooked"),\n        (\\1, \\1),\n    ]:\n'
     "        for file in build_release.files_below(root / source):\n"
     "            link(file, build / cooked / file.relative_to(root / source))", True),
    (r"scripts/dev/package_game\.py", r"BUILD / content\.relative_to\(REPO_ROOT\) / \"cooked\"",
     'BUILD / content.relative_to(REPO_ROOT / "engine" if content == contents[0] else REPO_ROOT) / "cooked"', True),
    (r"tests/scripts/test_build_release\.py", r"self\.root / \"content/", 'self.root / "engine/content/', False),
    (r"\.github/workflows/release\.yml", r"@\(\"content\"\)", '@("engine/content")', True),
    (r"\.gitignore", r"(?m)^/content/", "/engine/content/", True),
    # The tests of the repository.
    (r"tests/repository/.*/document_paths\.rs", r"\"content/\", ", "", True),
    (r"tests/repository/.*/document_paths\.rs", r"PATH_STARTS: \[&str; 8\]", "PATH_STARTS: [&str; 7]", False),
    (r"tests/repository/.*/document_paths\.rs", r"NOT_PATHS: \[&str; 5\]", "NOT_PATHS: [&str; 4]", False),
    (r"tests/repository/.*/document_paths\.rs", r" *\"content/ui\", .*\n", "", True),
    (r"tests/repository/.*/(content_paths|string_tables|document_paths)\.rs", r"(?<!/)\"content(?=[\"/])(?!/ui\")", '"engine/content', True),
    (r"tests/repository/.*/content_paths\.rs", r"format!\(\"content\{\}\"", 'format!("engine/content{}"', True),
    # Comments and documents.
    (r"((scripts|tests/scripts)/.*\.py|docs/ARCHITECTURE\.md|AGENTS\.md|\.gitignore|scripts/content/.*\.md)", PATH, "engine/content/", True),
    (r"games/[^/]+/README\.md", r"`content/([^`]*)`", engine_path_in_game_document, True),
    (r"scripts/content/.*\.md", r"\]\(\.\./\.\./\.\./content/", "](../../../engine/content/", True),
    (r"docs/ARCHITECTURE\.md", r"\]\(\.\./content/", "](../engine/content/", True),
    (r"docs/ARCHITECTURE\.md", r"루트 `engine/content/`", "`engine/content/`", True),
]  # fmt: skip
# Lines that mean something else: put back after the rules.
GAME_OR_SCRIPTS = re.compile(
    r"game's (own )?engine/content/|`dev/`.*engine/content/|goes? to\s+engine/content/ \(of the game"
)


def git(*arguments: str) -> str:
    done = subprocess.run(["git", *arguments], cwd=ROOT, check=True, stdout=subprocess.PIPE, encoding="utf-8")
    return done.stdout


def change_texts(files: list[str]) -> list[int]:
    met = [0] * len(RULES)
    for name in files:
        path = ROOT / name
        if name.startswith(UNTOUCHED) or not (path.suffix in TEXT or path.name in TEXT) or not path.is_file():
            continue
        before = text = path.read_bytes().decode("utf-8")
        for number, (place, pattern, replacement, _) in enumerate(RULES):
            if re.fullmatch(place, name):
                text, count = re.subn(pattern, replacement, text)
                met[number] += count
        text = "\n".join(
            line.replace("engine/content/", "content/") if GAME_OR_SCRIPTS.search(line) else line
            for line in text.split("\n")
        )
        if text != before:
            path.write_bytes(text.encode("utf-8"))
    return met


def lines_left(files: list[str]) -> list[str]:
    """What still names a content folder at the root: read them after a run on a tree that changed."""
    suspicious = re.compile(PATH + r"|(?<!engine\", )\"content\"|(?<!engine)/\.\./content\b|ROOT / f?\"content")
    found = []
    for name in files:
        path = ROOT / name
        if name.startswith(UNTOUCHED) or not (path.suffix in TEXT or path.name in TEXT) or not path.is_file():
            continue
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            if suspicious.search(line):
                found.append(f"{name}:{number}: {line.strip()[:150]}")
    return found


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--check", action="store_true", help="only list the lines that name content/ now")
    is_check = parser.parse_args().check
    if is_check:
        print("\n".join(lines_left(git("ls-files").splitlines())))
        return
    if git("status", "--porcelain", "--untracked-files=no"):
        sys.exit("The checkout has changes: commit them first")
    if (ROOT / "engine" / "content").exists():
        sys.exit("engine/content exists: it was moved already")
    ignored = [ROOT / "content" / name for name in ("local", "models/mpfb2_human/source")]
    present = [path for path in ignored if path.exists() or path.is_symlink()]
    if present:
        sys.exit(f"Move these by hand first, git does not know them: {', '.join(map(str, present))}")
    git("mv", "content", "engine/content")
    cooked = ROOT / "content" / "cooked"
    if cooked.is_dir():  # not in git
        cooked.rename(ROOT / "engine" / "content" / "cooked")
    if (ROOT / "content").is_dir() and not any((ROOT / "content").iterdir()):
        (ROOT / "content").rmdir()
    files = git("ls-files").splitlines()
    met = change_texts(files)
    idle = [rule for rule, count in zip(RULES, met, strict=True) if rule[3] and not count]
    print(f"{sum(met)} places changed")
    print("Left as they are, read them:", *lines_left(files), sep="\n  ")
    if idle:
        print(
            "FAILED, the tree has changed: these rules met nothing",
            *(f"{rule[0]}: {rule[1]}" for rule in idle),
            sep="\n  ",
        )
        sys.exit(1)


if __name__ == "__main__":
    main()
