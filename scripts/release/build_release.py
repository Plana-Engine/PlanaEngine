#!/usr/bin/env python3
"""Builds the files of one engine release, which the launcher (tools/launcher) installs on other people's PCs.

    python -B scripts/release/build_release.py --version 0.1.12 --title "새 소식 제목" --notes "첫째; 둘째" \
        --bin target/release --launcher target/launcher/shipping --slang <folder of a Slang release> \
        --runtime <Visual C++ CRT folder> --licenses licenses.txt --code-tools <folder> \
        --previous manifest.json --output ../release

Writes to --output: PlanaEngineSetup.exe (the one file to hand out), the launcher that it fetches, one .tar.gz per pack
with what changed in it since --previous, manifest.json and contents.txt, the list of everything a user receives.
Only files that git tracks, cooker output and build output go in, and the script stops when local-only content could
have been cooked. .github/workflows/release.yml runs it and uploads the result.
"""

import argparse
import datetime
import gzip
import hashlib
import json
import re
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA_VERSION = 1
MAX_NEWS_LINES = 8
INSTALLER_FILE_NAME = "PlanaEngineSetup.exe"
LAUNCHER_FILE_NAME = "PlanaLauncher.exe"
ENGINE = "plana.exe"
COOK_RECORD = "cooked_sources.json"  # Which files the cooker read for each asset.
PROGRAM_FILES = [ENGINE, "plana_dylib.dll", "plana_cooker.exe", "plana_player.exe"]
# What compiling to SPIR-V needs of the 180 MB of a Slang release.
SLANG_FILES = ["slangc.exe", "slang.dll", "slang-compiler.dll", "slang-glslang.dll"]
# Folder -> what of it makes models from recipes, with the recipes to learn from.
MODEL_MAKER_FILES = {
    "scripts/content": ["make_model.py", "make_model_requirements.txt", "cc0_assets.py", "model_kit"],
    "samples/showcase": ["model_recipes"],
}
GAMES_FOR_ALL = {"template_3d"}  # The start of a new game. The launcher downloads every other one when the user asks.
GAMES_WITH_LEVELS = {"showcase"}  # Every scene of theirs is a product with a pack of its own.
# The launcher gets it by itself for a game with code of its own (tools/launcher/src/my_games.rs).
CODE_TOOLS_PRODUCT = {
    "name": "code_tools",
    "display_name": "게임 코드 도구",
    "description": "게임에 넣은 Rust 코드를 빌드합니다.",
    "executable": "rust/bin/cargo.exe",
    "default_scene": "",
    "is_game": False,
    "packs": ["rust", "sdk"],
}
EDITOR_PRODUCT = {
    "name": "editor",
    "display_name": "프라나 엔진 에디터",
    "description": "씬을 배치하고 재질과 조명을 고치며 바로 실행해 보는 제작 도구입니다.",
    "executable": ENGINE,
    "default_scene": "engine://scenes/default_sandbox.scene.json",
    "is_game": False,
    "packs": [],
}


def hash_of(path: Path) -> str:
    with path.open("rb") as file:
        return hashlib.file_digest(file, "sha256").hexdigest()


def find_local_only_content(root: Path) -> list[Path]:
    return [
        path for path in [root / "engine/content" / "local", *root.glob("samples/*/content/local")] if path.exists()
    ]


def content_files(content: Path, root: Path) -> list[Path]:
    """Without what only the cooker reads, such as images and models. Materials and their shaders are read again."""
    record = content / "cooked" / COOK_RECORD
    # The cooker writes none where it found nothing to cook.
    sources = json.loads(record.read_text(encoding="utf-8"))["sources"] if record.is_file() else {}
    read_by_cooker = {content / name for files in sources.values() for name in files}
    tracked = tracked_files(root, content.relative_to(root).as_posix())
    return [path for path in tracked if path not in read_by_cooker or path.suffix in {".json", ".slang"}]


def cooked_files(content: Path) -> list[Path]:
    """Without the cooker's record of the sources, which have other write times once they are installed."""
    return [path for path in files_below(content / "cooked") if path.name != COOK_RECORD]


def tracked_files(root: Path, folder: str) -> list[Path]:
    listing = subprocess.run(
        ["git", "ls-files", "-z", "--", folder], cwd=root, check=True, capture_output=True, encoding="utf-8"
    )
    return [root / name for name in listing.stdout.split("\0") if name]


def files_below(folder: Path) -> list[Path]:
    return [path for path in folder.rglob("*") if path.is_file()]


def read_released_games(root: Path) -> list[dict]:
    projects = sorted(root.glob("samples/*/*.plana"))
    return [json.loads(path.read_text(encoding="utf-8")) for path in projects]


def game_product(game: dict) -> dict:
    return {
        "name": game["name"],
        "display_name": game["display_name"],
        "description": game["description"],
        "executable": ENGINE,
        "game": game["name"],
        "default_scene": game["default_scene"],
        "is_game": True,
        "packs": [] if game["name"] in GAMES_FOR_ALL else [f"{game['name']}_program", game["name"]],
    }


def game_products(root: Path, game: dict, levels: list[str]) -> list[dict]:
    """One product, or one for each of the levels."""
    product = game_product(game)
    if not levels:
        return [product]
    language = root / "samples" / game["name"] / "content" / "localization" / f"{game['default_language']}.json"
    texts = json.loads(language.read_text(encoding="utf-8"))
    for text in [f"level.{level}{ending}" for level in levels for ending in ["", ".note"]]:
        if text not in texts:
            raise ValueError(f"{language} has no '{text}': the launcher shows each level's name and description")
    return [
        product
        | {
            "name": f"{game['name']}_{level}",
            "display_name": f"{texts['level.' + level]} {game['display_name']}",
            "description": texts[f"level.{level}.note"],
            "default_scene": f"game://scenes/{level}.scene.json",
            "packs": [*product["packs"], f"{game['name']}_{level}"],
        }
        for level in levels
    ]


def list_level_files(root: Path, bin_folder: Path, game: str) -> dict[str, list[str]]:
    """Level name -> the files, relative to the game's content folder, that no other level uses."""
    cooker = [bin_folder / "plana_cooker.exe", "--list-level-files", "--input", root / "samples" / game]
    return json.loads(subprocess.run(cooker, check=True, stdout=subprocess.PIPE, encoding="utf-8").stdout)


def collect_products_and_packs(
    root: Path, bin_folder: Path, slang: Path, runtime: Path, licenses: Path, code_tools: Path
) -> tuple[list[dict], dict[str, dict[str, Path]]]:
    """The products, and pack name -> path in the engine folder -> source file. Files that change together share a pack.

    What the cooker takes for a level decides both.
    """
    products = [EDITOR_PRODUCT, CODE_TOOLS_PRODUCT]

    packs = {"program": {name: bin_folder / name for name in PROGRAM_FILES}}
    packs["program"]["licenses/libraries.txt"] = licenses
    shaders = root / "engine" / "render" / "shaders"
    packs["program"] |= {f"shaders/{path.relative_to(shaders).as_posix()}": path for path in files_below(shaders)}

    packs["libraries"] = {path.name: path for path in [*bin_folder.glob("std-*.dll"), *runtime.glob("*.dll")]}
    packs["libraries"] |= {f"slang/bin/{name}": slang / "bin" / name for name in SLANG_FILES}
    packs["libraries"]["licenses/slang.txt"] = slang / "LICENSE"

    # Run by the person's own Blender, never by the engine: GPL, so its license and a readable form go along.
    packs["model_maker"] = {
        f"model_maker/{path.relative_to(root / folder).as_posix()}": path
        for folder, names in MODEL_MAKER_FILES.items()
        for name in names
        for path in tracked_files(root, f"{folder}/{name}")
    }

    # Apart, because the compiler changes only with the version of Rust.
    tools = {path.relative_to(code_tools).as_posix(): path for path in files_below(code_tools)}
    packs["rust"] = {path: file for path, file in tools.items() if path.startswith("rust/")}
    packs["sdk"] = {path: file for path, file in tools.items() if path not in packs["rust"]}

    content = root / "engine/content"
    packs["content"] = {
        f"content/{path.relative_to(content).as_posix()}": path for path in content_files(content, root)
    }
    cooked = content / "cooked"
    packs["cooked"] = {f"content/cooked/{path.relative_to(cooked).as_posix()}": path for path in cooked_files(content)}
    for game in read_released_games(root):
        # Apart from the content, which changes far less often than the program.
        program = "program" if game["name"] in GAMES_FOR_ALL else f"{game['name']}_program"
        packs.setdefault(program, {})[f"{game['name']}.dll"] = bin_folder / f"{game['name']}.dll"
        project = f"samples/{game['name']}/{game['name']}.plana"
        folder = f"samples/{game['name']}/content"
        shared = {
            path.relative_to(root).as_posix(): path
            for path in [*content_files(root / folder, root), *cooked_files(root / folder)]
        }
        shared[project] = root / project
        packs[game["name"]] = shared
        levels = list_level_files(root, bin_folder, game["name"]) if game["name"] in GAMES_WITH_LEVELS else {}
        for level, names in levels.items():
            paths = [f"{folder}/{name}" for name in names]
            packs[f"{game['name']}_{level}"] = {path: shared.pop(path) for path in paths if path in shared}
        products += game_products(root, game, list(levels))
    empty = [name for name, files in packs.items() if not files]
    if empty:
        raise ValueError(f"nothing to put in: {', '.join(empty)}. Build the engine first")
    return products, packs


def write_archive(files: dict[str, Path], archive: Path) -> None:
    """The same files always give the same bytes: no times, no owners, sorted names."""
    with (
        archive.open("wb") as raw,
        gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0) as compressed,
        tarfile.open(fileobj=compressed, mode="w", format=tarfile.PAX_FORMAT) as tar,
    ):
        for name in sorted(files):
            entry = tarfile.TarInfo(name)
            entry.size = files[name].stat().st_size
            entry.mode = 0o644
            with files[name].open("rb") as source:
                tar.addfile(entry, source)


def archives_of(pack: dict) -> list[dict]:
    """Oldest first. A file's `earlier_archive` counts in them; a file without one is in the last."""
    return [*pack.get("earlier_archives", []), pack["archive"]]


def build_pack(name: str, files: dict[str, Path], previous: dict | None, tag: str, output: Path) -> dict:
    """Writes an archive of the files that the previous release's archives do not have, so an update stays small.

    `archive` is the newest one: a launcher from before `earlier_archives` finds files missing in it and stops, where an
    older one would leave it with old files under the new version.
    """
    entries = [
        {"path": path, "size": files[path].stat().st_size, "sha256": hash_of(files[path])} for path in sorted(files)
    ]
    archives = archives_of(previous) if previous else []
    found = {
        (file["path"], file["sha256"]): file.get("earlier_archive", len(archives) - 1)
        for file in (previous["files"] if previous else [])
    }
    changed = [entry for entry in entries if (entry["path"], entry["sha256"]) not in found]
    kept = [
        (archive, [entry for entry in entries if found.get((entry["path"], entry["sha256"])) == index])
        for index, archive in enumerate(archives)
    ]
    if changed or not archives:
        # Takes in the archives it outgrows: a first installation downloads few of them and little that is outdated.
        while kept and total_size(kept[-1][1]) <= total_size(changed):
            changed += kept.pop()[1]
        kept = [(archive, still_used) for archive, still_used in kept if still_used]
        file = output / f"{name}.tar.gz"
        write_archive({entry["path"]: files[entry["path"]] for entry in changed}, file)
        kept.append((describe_asset(file, tag), changed))
    for index, (_, still_used) in enumerate(kept[:-1]):
        for entry in still_used:
            entry["earlier_archive"] = index
    earlier = [archive for archive, _ in kept[:-1]]
    pack = {"name": name, "archive": kept[-1][0], "files": entries}
    return pack | ({"earlier_archives": earlier} if earlier else {})


def total_size(entries: list[dict]) -> int:
    return sum(entry["size"] for entry in entries)


def describe_asset(path: Path, tag: str) -> dict:
    return {"release_tag": tag, "file_name": path.name, "size": path.stat().st_size, "sha256": hash_of(path)}


def describe_contents(manifest: dict) -> str:
    lines = []
    for pack in manifest["packs"]:
        archives = ", ".join(
            f"{archive['size'] / 1e6:.1f} MB uploaded in {archive['release_tag']}" for archive in archives_of(pack)
        )
        lines.append(f"[{pack['name']}] {len(pack['files'])} files: {archives}")
        lines += [f"  {file['path']} ({file['size']:,} bytes)" for file in pack["files"]]
    return "\n".join(lines) + "\n"


def git_lines(root: Path, *arguments: str) -> list[str]:
    result = subprocess.run(["git", *arguments], cwd=root, check=True, capture_output=True, encoding="utf-8")
    return result.stdout.splitlines()


def list_changes(root: Path, released: str) -> list[str]:
    """The newest merged changes since a released commit, without the numbers of their pull requests.

    The launcher is in Korean, so a change with an English title is no news.
    """
    subjects = git_lines(root, "log", "--format=%s", f"{released}..HEAD")
    korean = [subject for subject in subjects if re.search("[가-힣]", subject)]
    return [re.sub(r" \(#\d+\)$", "", subject) for subject in korean[:MAX_NEWS_LINES]]


def build_release(arguments: argparse.Namespace, root: Path = REPO_ROOT) -> dict:
    local_only = find_local_only_content(root)
    if local_only:
        raise ValueError(
            f"{local_only[0]} exists: its files may not be redistributed, and the cooker may have used "
            "them. Build the release from a clean checkout"
        )
    arguments.output.mkdir(parents=True, exist_ok=True)
    tag = f"v{arguments.version}"
    previous = json.loads(arguments.previous.read_text(encoding="utf-8")) if arguments.previous else {"packs": []}
    previous_packs = {pack["name"]: pack for pack in previous["packs"]}

    products, packs = collect_products_and_packs(
        root, arguments.bin, arguments.slang, arguments.runtime, arguments.licenses, arguments.code_tools
    )
    notes = [note.strip() for note in arguments.notes.split(";") if note.strip()]
    if not notes and arguments.previous:
        notes = list_changes(root, previous["commit"])
    launcher = arguments.output / LAUNCHER_FILE_NAME
    installer = arguments.output / INSTALLER_FILE_NAME
    shutil.copyfile(arguments.launcher / "plana_launcher.exe", launcher)
    shutil.copyfile(arguments.launcher / "plana_installer.exe", installer)
    manifest = {
        "schema_version": SCHEMA_VERSION,
        "version": arguments.version,
        "commit": git_lines(root, "rev-parse", "HEAD")[0],
        "release_date": datetime.date.today().isoformat(),
        "title": arguments.title or f"새 버전 {arguments.version}",
        "notes": notes,
        "launcher": describe_asset(launcher, tag),
        "installer": describe_asset(installer, tag),
        "products": products,
        "packs": [
            build_pack(name, files, previous_packs.get(name), tag, arguments.output) for name, files in packs.items()
        ],
    }
    (arguments.output / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=1) + "\n", encoding="utf-8", newline="\n"
    )
    (arguments.output / "contents.txt").write_text(describe_contents(manifest), encoding="utf-8", newline="\n")
    return manifest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--version", required=True, help="such as 0.1.12; the release's tag is v0.1.12")
    parser.add_argument("--title", default="", help="headline of the launcher's news, the version when empty")
    parser.add_argument(
        "--notes", default="", help="lines of the news, separated by ';'; the changes since --previous when empty"
    )
    parser.add_argument("--bin", type=Path, required=True, help="folder that `cargo build --release` filled")
    parser.add_argument("--launcher", type=Path, required=True, help="folder of the launcher and the installer")
    parser.add_argument("--slang", type=Path, required=True, help="unpacked release of the Slang compiler for Windows")
    parser.add_argument("--licenses", type=Path, required=True, help="what cargo-about wrote")
    parser.add_argument("--code-tools", type=Path, required=True, help="folder that make_code_tools.py wrote")
    parser.add_argument("--runtime", type=Path, required=True, help="folder of the redistributable Visual C++ DLLs")
    parser.add_argument("--previous", type=Path, help="manifest.json of the release before this one")
    parser.add_argument("--output", type=Path, required=True)
    try:
        manifest = build_release(parser.parse_args())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(f"build_release: {error}", file=sys.stderr)
        return 1
    for pack in manifest["packs"]:
        is_new = pack["archive"]["release_tag"] == f"v{manifest['version']}"
        print(f"{'new      ' if is_new else 'unchanged'} {pack['name']}: {pack['archive']['size'] / 1e6:.1f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
