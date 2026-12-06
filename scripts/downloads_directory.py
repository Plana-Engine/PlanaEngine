"""Location of the raw downloads that scripts read again (motion capture, source models): downloads/ at the
repository root, gitignored and never committed (AGENTS.md rule `local-only-content`). A git worktree has no copy of
its own, so a worktree falls back to the main checkout's downloads/."""

import pathlib
import subprocess

REPO_ROOT = pathlib.Path(__file__).resolve().parent.parent


def downloads_directory() -> pathlib.Path:
    local = REPO_ROOT / "downloads"
    if local.is_dir():
        return local
    result = subprocess.run(
        ["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    if result.returncode == 0 and result.stdout.strip():
        shared = pathlib.Path(result.stdout.strip()).parent / "downloads"
        if shared.is_dir():
            return shared
    return local
