#!/usr/bin/env python3
"""Code quality and AI-mistake trend, one row per week (or day). Report only: always exits 0.

    python3 -I scripts/ci/quality_trend.py                          # last 8 weeks (KST, Monday start)
    python3 -I scripts/ci/quality_trend.py --bucket day --count 14  # last 14 days
    python3 -I scripts/ci/quality_trend.py --summary FILE --json FILE  # CI: job summary + raw numbers

Needs git history (`fetch-depth: 0`), the GitHub CLI `gh` signed in (CI: GH_TOKEN) and, for the duplicate column,
Node.js (`--no-duplicates` skips it). Everything is recomputed from git and the GitHub API on every run, so nothing
is stored between runs.

Columns, per period (a pull request counts in the period it was opened):
- First CI pass: share of PRs whose first finished CI run (success or failure; cancelled runs skipped) passed.
- PRs with a failed run: share of PRs with at least one failed CI run.
- Extra commits per PR: non-merge commits after the first one (fix-ups after review or CI).
- Later-found regressions: PRs of this period that a later PR named in a `Fixes-regression-from: #N` line
  (see AGENTS.md `workflow`). This is the only column that sees mistakes CI did not catch.
- CI minutes (median / slowest 10%): wall time of passing PR runs, start to finish. Rises when checks are added;
  this is the column to watch for CI turning into a bottleneck.
- Queue minutes: the same for passing merge queue runs, without those of docs-only changes.
- Flaky commits: commits whose CI both failed and passed without a code change (a re-run or a second run on the
  same commit), i.e. a test or job that does not give the same answer twice.
- Failed main runs: CI runs on main pushes that failed (main was red).
- Hotspots (below the table): source files ranked by main commits touching them in the last 28 days x their
  current line count, the change-frequency-times-size hotspot measure that tools like CodeScene build on.
- Slowest tests (below the table): of the last passing merge queue run (scripts/ci/slow_tests.py).
- Code columns: the last main commit of the period. Source = C++ under engine/, games/, tools/ (tests/ apart);
  tests = TEST_CASE count under tests/; exemptions = NOLINT markers for readability-function-size.
"""

import argparse
import datetime
import importlib.util
import io
import json
import re
import shutil
import statistics
import subprocess
import sys
import tarfile
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KST = datetime.timezone(datetime.timedelta(hours=9))
CI_WORKFLOW = "ci.yml"
SOURCE_DIRS = ("engine", "games", "tools")
SOURCE_SUFFIXES = (".cpp", ".h", ".hpp", ".inl")
LARGE_FILE_LINES = 2000
DOCS_ONLY_MINUTES = 5  # a merge queue run that ends sooner built nothing
REGRESSION_LINE = re.compile(r"^\s*Fixes-regression-from:\s*((?:#\d+[\s,]*)+)$", re.IGNORECASE | re.MULTILINE)
TEST_CASE = re.compile(r"^\s*TEST_CASE\s*\(", re.MULTILINE)
FUNCTION_SIZE_EXEMPTION = re.compile(r"NOLINT\w*\([^)]*readability-function-size")


def parse_time(text: str) -> datetime.datetime:
    return datetime.datetime.fromisoformat(text.replace("Z", "+00:00"))


def period_start(moment: datetime.datetime, bucket: str) -> datetime.date:
    """First KST day of the period holding `moment` (weeks start on Monday)."""
    day = moment.astimezone(KST).date()
    return day - datetime.timedelta(days=day.weekday()) if bucket == "week" else day


def period_length(bucket: str) -> datetime.timedelta:
    return datetime.timedelta(days=7 if bucket == "week" else 1)


def regression_sources(body: str | None) -> list[int]:
    """PR numbers named in `Fixes-regression-from: #12, #34` lines of a PR description."""
    numbers: list[int] = []
    for match in REGRESSION_LINE.finditer(body or ""):
        numbers += [int(n) for n in re.findall(r"#(\d+)", match.group(1))]
    return numbers


def first_finished_conclusion(runs: list[dict]) -> str | None:
    finished = sorted((r for r in runs if r["conclusion"] in ("success", "failure")), key=lambda r: r["created_at"])
    return finished[0]["conclusion"] if finished else None


def runs_of_pull_request(pull: dict, runs: list[dict]) -> list[dict]:
    """CI runs of one PR. GitHub leaves `pull_requests` empty on these runs, so match the branch and time window
    (branch names are reused by later PRs)."""
    closed = pull.get("closed_at") or "9999"
    return [
        r
        for r in runs
        if r["event"] == "pull_request"
        and r["head_branch"] == pull["head"]["ref"]
        and pull["created_at"] <= r["created_at"] <= closed
    ]


def run_minutes(run: dict) -> float:
    return (parse_time(run["updated_at"]) - parse_time(run["run_started_at"])).total_seconds() / 60


def percentile(values: list[float], fraction: float) -> float:
    ordered = sorted(values)
    return ordered[min(int(len(ordered) * fraction), len(ordered) - 1)]


def flaky_commits(runs: list[dict], earlier_attempt_failed) -> set[str]:
    """Commits whose CI failed and also passed on the same code. `earlier_attempt_failed(run)` says whether a re-run
    (run_attempt > 1) replaced a failed attempt; the run list only shows a run's latest attempt."""
    conclusions: dict[str, set[str]] = {}
    for run in runs:
        seen = conclusions.setdefault(run["head_sha"], set())
        seen.add(run["conclusion"])
        if run["conclusion"] == "success" and run.get("run_attempt", 1) > 1 and earlier_attempt_failed(run):
            seen.add("failure")
    return {sha for sha, seen in conclusions.items() if {"failure", "success"} <= seen}


def code_metrics(root: Path) -> dict:
    source_lines = 0
    test_cases = 0
    exemptions = 0
    largest = ("", 0)
    large_files = 0
    for top in (*SOURCE_DIRS, "tests"):
        folder = root / top
        if not folder.is_dir():
            continue
        for path in folder.rglob("*"):
            if path.suffix not in SOURCE_SUFFIXES or not path.is_file():
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            exemptions += len(FUNCTION_SIZE_EXEMPTION.findall(text))
            if top == "tests" or "tests" in path.relative_to(folder).parts:
                test_cases += len(TEST_CASE.findall(text))
                continue
            lines = text.count("\n")
            source_lines += lines
            large_files += lines > LARGE_FILE_LINES
            if lines > largest[1]:
                largest = (path.relative_to(root).as_posix(), lines)
    return {
        "source_lines": source_lines,
        "test_cases": test_cases,
        "tests_per_1000_lines": round(1000 * test_cases / source_lines, 2) if source_lines else 0.0,
        "largest_file": largest[0],
        "largest_file_lines": largest[1],
        "files_over_2000_lines": large_files,
        "function_size_exemptions": exemptions,
    }


def rank_hotspots(change_counts: dict[str, int], line_counts: dict[str, int], top: int) -> list[dict]:
    """Files ranked by commits x lines / 1000 (files that no longer exist are skipped)."""
    ranked = [
        {
            "file": path,
            "commits": commits,
            "lines": line_counts[path],
            "score": round(commits * line_counts[path] / 1000),
        }
        for path, commits in change_counts.items()
        if path in line_counts
    ]
    ranked.sort(key=lambda h: (-h["score"], h["file"]))
    return ranked[:top]


def hotspots(days: int = 28, top: int = 10) -> list[dict]:
    log = git("log", f"--since={days} days ago", "--format=", "--name-only", "refs/remotes/origin/main")
    change_counts: dict[str, int] = {}
    for path in log.splitlines():
        if path.startswith(tuple(f"{d}/" for d in SOURCE_DIRS)) and path.endswith(SOURCE_SUFFIXES):
            change_counts[path] = change_counts.get(path, 0) + 1
    line_counts = {}
    for path in change_counts:
        file = ROOT / path
        if file.is_file():
            line_counts[path] = file.read_text(encoding="utf-8", errors="replace").count("\n")
    return rank_hotspots(change_counts, line_counts, top)


@dataclass
class Period:
    start: datetime.date
    pull_numbers: list[int] = field(default_factory=list)
    first_pass: int = 0
    first_finished: int = 0
    with_failure: int = 0
    extra_commits: list[int] = field(default_factory=list)
    changed_lines: list[int] = field(default_factory=list)
    regressions: list[tuple[int, int]] = field(default_factory=list)  # (fixing PR, PR that introduced it)
    failed_main_runs: int = 0
    ci_minutes: list[float] = field(default_factory=list)
    queue_minutes: list[float] = field(default_factory=list)
    flaky_commits: int = 0
    code: dict = field(default_factory=dict)
    duplicated_percent: float | None = None

    def row(self) -> dict:
        count = len(self.pull_numbers)
        return {
            "period": self.start.isoformat(),
            "pull_requests": count,
            "first_ci_pass_percent": round(100 * self.first_pass / self.first_finished)
            if self.first_finished
            else None,
            "failed_run_percent": round(100 * self.with_failure / self.first_finished) if self.first_finished else None,
            "extra_commits_per_pull_request": round(statistics.mean(self.extra_commits), 2)
            if self.extra_commits
            else None,
            "median_changed_lines": int(statistics.median(self.changed_lines)) if self.changed_lines else None,
            "later_found_regressions": len(self.regressions),
            "regressions_per_100_pull_requests": round(100 * len(self.regressions) / count, 1) if count else None,
            "ci_minutes_median": round(statistics.median(self.ci_minutes)) if self.ci_minutes else None,
            "ci_minutes_slowest_10_percent": round(percentile(self.ci_minutes, 0.9)) if self.ci_minutes else None,
            "queue_minutes_median": round(statistics.median(self.queue_minutes)) if self.queue_minutes else None,
            "queue_minutes_slowest_10_percent": round(percentile(self.queue_minutes, 0.9))
            if self.queue_minutes
            else None,
            "flaky_commits": self.flaky_commits,
            "failed_main_runs": self.failed_main_runs,
            "duplicated_percent": self.duplicated_percent,
            **self.code,
        }


def gh_pages(path: str) -> list:
    """All pages of a list endpoint through `gh api` (its own --paginate can stop after the first page)."""
    items: list = []
    page = 1
    while True:
        separator = "&" if "?" in path else "?"
        out = subprocess.run(
            ["gh", "api", f"{path}{separator}per_page=100&page={page}"],
            capture_output=True,
            encoding="utf-8",
            check=True,
        ).stdout
        data = json.loads(out)
        batch = data["workflow_runs"] if isinstance(data, dict) else data
        items += batch
        if len(batch) < 100:
            return items
        page += 1


def git(*args: str) -> str:
    return subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, encoding="utf-8", check=True).stdout


def extra_commit_count(pull: dict) -> int | None:
    """Non-merge commits after the first, read from the fetched refs/pull/N/head (no API call per PR)."""
    ref = f"refs/remotes/pull/{pull['number']}"
    try:
        out = git("rev-list", "--no-merges", "--count", f"{pull['base']['sha']}..{ref}")
    except subprocess.CalledProcessError:
        return None
    return max(int(out.strip()) - 1, 0)


def changed_line_count(pull: dict) -> int | None:
    """Added + deleted lines between the PR's base and its head (binary files count 0)."""
    ref = f"refs/remotes/pull/{pull['number']}"
    try:
        out = git("diff", "--numstat", f"{pull['base']['sha']}...{ref}")
    except subprocess.CalledProcessError:
        return None
    total = 0
    for line in out.splitlines():
        added, deleted, _ = line.split("\t", 2)
        if added.isdigit() and deleted.isdigit():
            total += int(added) + int(deleted)
    return total


def load_script(name: str):
    """A script beside this one: CI runs this with `python3 -I`, which does not look here for imports."""
    module_specification = importlib.util.spec_from_file_location(name, ROOT / "scripts" / "ci" / f"{name}.py")
    module = importlib.util.module_from_spec(module_specification)
    sys.modules[name] = module
    module_specification.loader.exec_module(module)
    return module


def snapshot_metrics(commit: str, duplicates) -> tuple[dict, float | None]:
    """Code metrics (and jscpd duplicate share) of one commit, read from a `git archive` copy."""
    folder = Path(tempfile.mkdtemp(prefix="plana-trend-"))
    try:
        present = [name for name in (*SOURCE_DIRS, "tests", "scripts") if git("ls-tree", commit, name).strip()]
        data = subprocess.run(
            ["git", "-C", str(ROOT), "archive", commit, "--", *present], capture_output=True, check=True
        ).stdout
        with tarfile.open(fileobj=io.BytesIO(data)) as archive:
            archive.extractall(folder, filter="data")
        code = code_metrics(folder)
        percent = None
        if duplicates is not None:
            report = duplicates.run_jscpd(folder / ".jscpd-out", root=folder)
            if report is not None:
                percent = round(report["statistics"]["total"]["percentage"], 2)
        return code, percent
    finally:
        shutil.rmtree(folder, ignore_errors=True)


def repository_name() -> str:
    """owner/name on GitHub."""
    viewed = subprocess.run(
        ["gh", "repo", "view", "--json", "nameWithOwner", "-q", ".nameWithOwner"],
        capture_output=True,
        encoding="utf-8",
        check=False,
    ).stdout.strip()
    return viewed or git("remote", "get-url", "origin").strip().removesuffix(".git").split("github.com/")[-1]


def read_runs(repo: str, first_day: datetime.date, last_day: datetime.date) -> list[dict]:
    """The CI runs created on each day. One request a day: GitHub returns at most 1,000 runs for a request."""
    runs: list[dict] = []
    day = first_day
    while day <= last_day:
        runs += gh_pages(f"repos/{repo}/actions/workflows/{CI_WORKFLOW}/runs?created={day.isoformat()}")
        day += datetime.timedelta(days=1)
    return runs


class PeriodTable:
    """The reported periods, oldest first."""

    def __init__(self, bucket: str, count: int) -> None:
        self.bucket = bucket
        self.today = period_start(datetime.datetime.now(datetime.timezone.utc), bucket)
        starts = [self.today - period_length(bucket) * i for i in reversed(range(count))]
        self.by_start = {start: Period(start) for start in starts}

    def at(self, moment: str) -> Period | None:
        return self.by_start.get(period_start(parse_time(moment), self.bucket))


def add_regressions(table: PeriodTable, pulls: list[dict]) -> None:
    """Counts a later-found regression in the period of the pull request that caused it."""
    by_number = {pull["number"]: pull for pull in pulls}
    for pull in pulls:
        for source in regression_sources(pull.get("body")):
            origin = by_number.get(source)
            period = table.at(origin["created_at"]) if origin else None
            if period is not None:
                period.regressions.append((pull["number"], source))


def add_pull_request(period: Period, pull: dict, runs: list[dict]) -> None:
    period.pull_numbers.append(pull["number"])
    own_runs = runs_of_pull_request(pull, runs)
    conclusion = first_finished_conclusion(own_runs)
    if conclusion is not None:
        period.first_finished += 1
        period.first_pass += conclusion == "success"
        period.with_failure += any(run["conclusion"] == "failure" for run in own_runs)
    extra = extra_commit_count(pull)
    if extra is not None:
        period.extra_commits.append(extra)
    lines = changed_line_count(pull)
    if lines is not None:
        period.changed_lines.append(lines)


def add_run(period: Period, run: dict) -> None:
    if run["event"] == "push" and run["head_branch"] == "main" and run["conclusion"] == "failure":
        period.failed_main_runs += 1
    if run["event"] == "pull_request" and run["conclusion"] == "success" and run.get("run_started_at"):
        period.ci_minutes.append(run_minutes(run))
    if run["event"] == "merge_group" and run["conclusion"] == "success" and run.get("run_started_at"):
        minutes = run_minutes(run)
        if minutes >= DOCS_ONLY_MINUTES:
            period.queue_minutes.append(minutes)


def add_flaky_commits(table: PeriodTable, repo: str, runs: list[dict]) -> None:
    def earlier_attempt_failed(run: dict) -> bool:
        previous = json.loads(
            subprocess.run(
                ["gh", "api", f"repos/{repo}/actions/runs/{run['id']}/attempts/{run['run_attempt'] - 1}"],
                capture_output=True,
                encoding="utf-8",
                check=True,
            ).stdout
        )
        return previous.get("conclusion") == "failure"

    first_run_of_commit: dict[str, dict] = {}
    for run in sorted(runs, key=lambda r: r["created_at"]):
        first_run_of_commit.setdefault(run["head_sha"], run)
    for sha in flaky_commits(runs, earlier_attempt_failed):
        period = table.at(first_run_of_commit[sha]["created_at"])
        if period is not None:
            period.flaky_commits += 1


def add_code_metrics(table: PeriodTable, with_duplicates: bool) -> None:
    """Measures the code as main had it at the end of each period."""
    duplicates = load_script("duplicate_report") if with_duplicates else None
    for start, period in table.by_start.items():
        end = datetime.datetime.combine(start + period_length(table.bucket), datetime.time(), KST)
        commit = git("rev-list", "-1", f"--before={end.isoformat()}", "refs/remotes/origin/main").strip()
        if commit:
            period.code, period.duplicated_percent = snapshot_metrics(commit, duplicates)


def collect(bucket: str, count: int, with_duplicates: bool) -> list[Period]:
    repo = repository_name()
    table = PeriodTable(bucket, count)
    pull_heads = "+refs/pull/*/head:refs/remotes/pull/*"
    git("fetch", "--quiet", "origin", pull_heads, "+refs/heads/main:refs/remotes/origin/main")
    pulls = gh_pages(f"repos/{repo}/pulls?state=all&sort=created&direction=desc")
    day_before = min(table.by_start) - datetime.timedelta(days=1)
    runs = read_runs(repo, day_before, table.today + period_length(bucket))

    add_regressions(table, pulls)
    for pull in pulls:
        period = table.at(pull["created_at"])
        if period is not None:
            add_pull_request(period, pull, runs)
    for run in runs:
        period = table.at(run["created_at"])
        if period is not None:
            add_run(period, run)
    add_flaky_commits(table, repo, runs)
    add_code_metrics(table, with_duplicates)
    return list(table.by_start.values())


COLUMNS = (
    ("period", "Period"),
    ("pull_requests", "PRs"),
    ("first_ci_pass_percent", "First CI pass %"),
    ("failed_run_percent", "PRs with a failed run %"),
    ("extra_commits_per_pull_request", "Extra commits / PR"),
    ("median_changed_lines", "Median changed lines"),
    ("later_found_regressions", "Later-found regressions"),
    ("ci_minutes_median", "CI minutes (median)"),
    ("ci_minutes_slowest_10_percent", "CI minutes (slowest 10%)"),
    ("queue_minutes_median", "Queue minutes (median)"),
    ("queue_minutes_slowest_10_percent", "Queue minutes (slowest 10%)"),
    ("flaky_commits", "Flaky commits"),
    ("failed_main_runs", "Failed main runs"),
    ("tests_per_1000_lines", "Tests / 1000 source lines"),
    ("duplicated_percent", "Duplicated %"),
    ("largest_file_lines", "Largest file lines"),
    ("files_over_2000_lines", "Files over 2000 lines"),
    ("function_size_exemptions", "Function-size exemptions"),
)


def slowest_tests() -> str:
    """The table of the last passing merge queue run that ran the tests."""
    slow_tests = load_script("slow_tests")
    repo = repository_name()
    path = f"repos/{repo}/actions/workflows/{CI_WORKFLOW}/runs?event=merge_group&status=success&per_page=20"
    for run in json.loads(slow_tests.github(path))["workflow_runs"]:
        if times := slow_tests.test_times(repo, run["id"]):
            return slow_tests.table(times[: slow_tests.SHOWN])
    return "None found."


def build_markdown(periods: list[Period], bucket: str, hot: list[dict] | None = None, slowest: str = "") -> str:
    rows = [p.row() for p in periods]
    lines = [
        f"## Code quality trend (per {bucket}, KST, report only)",
        "",
        "| " + " | ".join(title for _, title in COLUMNS) + " |",
        "|---|" + "---:|" * (len(COLUMNS) - 1),
    ]
    for row in rows:
        cells = ["-" if row.get(key) is None else str(row.get(key)) for key, _ in COLUMNS]
        lines.append("| " + " | ".join(cells) + " |")
    largest = rows[-1].get("largest_file") if rows else None
    if largest:
        lines += ["", f"Largest file now: `{largest}` ({rows[-1]['largest_file_lines']} lines)."]
    found = [(p.start, fix, source) for p in periods for fix, source in p.regressions]
    lines += ["", "### Later-found regressions (`Fixes-regression-from:` lines)", ""]
    if found:
        lines += [f"- #{source} (opened in the period of {start}) fixed by #{fix}" for start, fix, source in found]
    else:
        lines.append("None recorded in these periods.")
    if hot:
        lines += [
            "",
            "### Hotspots (main commits in the last 28 days x lines)",
            "",
            "| File | Commits | Lines | Score |",
            "|---|---:|---:|---:|",
        ]
        lines += [f"| `{h['file']}` | {h['commits']} | {h['lines']} | {h['score']} |" for h in hot]
    if slowest:
        lines += ["", "### Slowest tests (last passing merge queue run)", "", slowest]
    lines += [
        "",
        "A PR counts in the period it was opened. Code columns read the last main commit of the period. "
        "More checks mean more chances to fail CI, and local pre-push checks hide failures from CI: read the "
        "first-pass column together with the regression column. Column definitions: `scripts/ci/quality_trend.py`.",
    ]
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bucket", choices=("week", "day"), default="week")
    parser.add_argument("--count", type=int, default=8, help="number of periods, newest last (default 8)")
    parser.add_argument("--no-duplicates", action="store_true", help="skip the jscpd column (no Node.js needed)")
    parser.add_argument("--summary", type=Path, help="append the Markdown report to this file")
    parser.add_argument("--json", type=Path, help="write the rows as JSON to this file")
    args = parser.parse_args()
    # A Windows console with a legacy code page (cp949) cannot print every character of file names and PR data.
    sys.stdout.reconfigure(errors="backslashreplace")

    try:
        periods = collect(args.bucket, args.count, not args.no_duplicates)
        slowest = slowest_tests()
    except (subprocess.CalledProcessError, FileNotFoundError) as error:
        stderr = getattr(error, "stderr", "") or ""
        print(f"quality trend: could not read git or GitHub data: {error}\n{stderr}")
        return 0
    hot = hotspots()
    text = build_markdown(periods, args.bucket, hot, slowest)
    print(text)
    if args.summary:
        with args.summary.open("a", encoding="utf-8") as f:
            f.write(text + "\n")
    if args.json:
        report = {"periods": [p.row() for p in periods], "hotspots": hot}
        args.json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
