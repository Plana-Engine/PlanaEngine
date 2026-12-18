#!/usr/bin/env python3
"""CI only: names what made a job fail, read from that job's log, so a failure can be read from its required check
(the check's annotations, its log and its job summary) instead of from a job log of thousands of lines.
scripts/ci/preset_result.sh runs it for each failed job of a preset. It only reports: it never changes whether a check
passes. Standard library only.
    python3 -B scripts/ci/failure_summary.py <job log file> <job name> [<job url>]
It prints a Markdown summary of the failure to stdout and adds it to the job summary ($GITHUB_STEP_SUMMARY, when set),
then prints a GitHub `::error` workflow command for each of the first causes, which becomes an annotation of the check.
It finds:
- compiler, linker and clang-tidy errors (`path:line:column: error: ...`, `path(line): error C1234: ...`);
- Catch2 failures (`path:line: FAILED:` or `path(line): FAILED:`, with the expression and its expansion) and the CTest
  list of failed tests (`The following tests FAILED:`);
- sanitizer reports (`SUMMARY: ThreadSanitizer: ...`);
- the changed-line coverage gate of scripts/ci/coverage.sh (diff-cover's `Missing lines`);
- failures of the runner or the network (a package that apt cannot find, a host that cannot be resolved, a full disk),
  marked as such: re-run the job instead of changing the code.
When it finds none of them it quotes the last lines before the step's `##[error]` line.
"""

import os
import re
import sys

# GitHub shows at most 10 error annotations for each step; the rest of the causes stay in the summary.
MAXIMUM_ANNOTATIONS = 10
MAXIMUM_SUMMARY_ITEMS = 40
MAXIMUM_MESSAGE_LENGTH = 400
FALLBACK_LINE_COUNT = 25

TIMESTAMP = re.compile(r"^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d+)?Z ?")
# The checkout on a runner: /home/runner/work/<repository>/<repository>/ on Linux, D:\a\<repository>\<repository>\
# (or with forward slashes) on Windows.
WORKSPACE = re.compile(r"^(?:[A-Za-z]:)?[\\/](?:a|home[\\/]runner[\\/]work)[\\/][^\\/]+[\\/][^\\/]+[\\/]")
SOURCE_PATH = r"(?P<path>(?:[A-Za-z]:)?[^\s:()\"']+\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx|inl|ixx|slang|py|cmake|txt))"
# clang, GCC and clang-tidy: path:line:column: error: message [check]; MSVC: path(line[,column]): error C1234: message.
DIAGNOSTIC = re.compile(
    SOURCE_PATH
    + r"(?::(?P<line>\d+)(?::(?P<column>\d+))?|\((?P<msvc_line>\d+)(?:,(?P<msvc_column>\d+))?\))"
    + r"\s*:\s*(?:fatal )?error(?: (?P<code>[A-Z]+\d+))?\s*:\s*(?P<message>.+)$"
)
LINKER_ERROR = re.compile(r"(?:\berror LNK\d+:|undefined reference to |ld(?:\.lld)?: error:)\s*(?P<message>.*)$")
CATCH_FAILURE = re.compile(SOURCE_PATH + r"(?::(?P<line>\d+)|\((?P<msvc_line>\d+)\)): FAILED:$")
CATCH_RULE = re.compile(r"^-{60,}$")
CATCH_END = re.compile(r"^(?:={60,}|\.{60,})$")
CTEST_FAILED_HEADER = "The following tests FAILED:"
CTEST_FAILED_TEST = re.compile(r"^\s*\d+ - (?P<name>.+) \((?P<reason>[^()]+)\)(?:\s+[\w \t]*)?$")
SANITIZER_SUMMARY = re.compile(r"^SUMMARY: (?P<message>\w+Sanitizer: .+)$")
COVERAGE_MISSING = re.compile(r"^(?P<path>\S+) \((?P<percent>[\d.]+)%\): Missing lines (?P<lines>[\d,\- ]+)$")
COVERAGE_TOTAL = re.compile(r"^Coverage: (?P<percent>[\d.]+)%$")
STEP_ERROR = "##[error]"
INFRASTRUCTURE = (
    "Unable to locate package",
    "has no installation candidate",
    "Could not resolve host",
    "Temporary failure resolving",
    "Failed to fetch",
    "No space left on device",
    "The runner has received a shutdown signal",
    "The operation was canceled",
    "Connection reset by peer",
    "503 Service Unavailable",
    "502 Bad Gateway",
)


def clean_lines(text):
    """The log's lines without the runner's timestamps."""
    return [TIMESTAMP.sub("", line.rstrip("\r")) for line in text.splitlines()]


def repository_path(path):
    """The path relative to the checkout with forward slashes, or None when it lies outside the checkout."""
    stripped = WORKSPACE.sub("", path, count=1)
    if stripped == path and (path.startswith("/") or re.match(r"^[A-Za-z]:", path)):
        return None
    return stripped.replace("\\", "/")


def shorten(text):
    text = " ".join(text.split())
    return text if len(text) <= MAXIMUM_MESSAGE_LENGTH else text[: MAXIMUM_MESSAGE_LENGTH - 3] + "..."


def make_cause(kind, message, path=None, line=None):
    return {"kind": kind, "message": shorten(message), "path": path, "line": line}


def find_diagnostics(lines):
    causes = []
    seen = set()
    for line in lines:
        match = DIAGNOSTIC.search(line)
        if match:
            path = repository_path(match.group("path"))
            line_number = match.group("line") or match.group("msvc_line")
            code = match.group("code")
            message = f"{code}: {match.group('message')}" if code else match.group("message")
            key = (path or match.group("path"), line_number, message)
            if key not in seen:
                seen.add(key)
                shown_path = path or match.group("path")
                causes.append(make_cause("error", f"{shown_path}:{line_number}: {message}", path, line_number))
            continue
        match = LINKER_ERROR.search(line)
        if match and line not in seen:
            seen.add(line)
            causes.append(make_cause("link error", line.strip()))
    return causes


def catch_test_name(lines, failure_index):
    """The test case name of a Catch2 failure: the lines between the two dashed rules above it (Catch2 wraps a long
    name, and lists the sections under it), joined."""
    rules = []
    for index in range(failure_index - 1, max(failure_index - 40, -1), -1):
        if CATCH_RULE.match(lines[index]):
            rules.append(index)
            if len(rules) == 2:
                return " ".join(line.strip() for line in lines[rules[1] + 1 : rules[0]] if line.strip())
    return None


def find_test_failures(lines):
    causes = []
    for index, line in enumerate(lines):
        match = CATCH_FAILURE.search(line)
        if not match:
            continue
        details = []
        for detail in lines[index + 1 : index + 12]:
            if not detail.strip() or CATCH_END.match(detail):
                break
            details.append(detail.strip())
        path = repository_path(match.group("path"))
        line_number = match.group("line") or match.group("msvc_line")
        name = catch_test_name(lines, index)
        where = f"{path or match.group('path')}:{line_number}"
        prefix = f"test '{name}' failed at {where}" if name else f"test failed at {where}"
        causes.append(make_cause("test", f"{prefix}: {' '.join(details)}", path, line_number))
    return causes


def find_failed_tests(lines):
    """The CTest list of failed tests, in its order."""
    names = []
    for index, line in enumerate(lines):
        if line.strip() != CTEST_FAILED_HEADER:
            continue
        for entry in lines[index + 1 :]:
            match = CTEST_FAILED_TEST.match(entry)
            if not match:
                break
            names.append(f"{match.group('name')} ({match.group('reason')})")
    return list(dict.fromkeys(names))


def find_sanitizer_reports(lines):
    reports = [SANITIZER_SUMMARY.match(line) for line in lines]
    return [make_cause("sanitizer", report.group("message")) for report in reports if report]


def find_coverage_gaps(lines):
    causes = []
    for line in lines:
        match = COVERAGE_MISSING.match(line.strip())
        if match and float(match.group("percent")) < 100.0:
            first_line = re.match(r"\d+", match.group("lines")).group(0)
            message = f"changed lines no test runs: {match.group('path')} lines {match.group('lines').strip()}"
            causes.append(make_cause("coverage", message, match.group("path"), first_line))
    if causes:
        totals = [COVERAGE_TOTAL.match(line.strip()) for line in lines]
        percents = [total.group("percent") for total in totals if total]
        if percents:
            causes.insert(0, make_cause("coverage", f"changed-line coverage {percents[-1]}%, below the minimum"))
    return causes


def find_infrastructure(lines):
    found = [line.strip() for line in lines if any(marker in line for marker in INFRASTRUCTURE)]
    return [make_cause("infrastructure", line) for line in list(dict.fromkeys(found))[:5]]


def last_lines_before_error(lines):
    """The last lines before the first step error, for a failure none of the patterns names."""
    for index, line in enumerate(lines):
        if line.startswith(STEP_ERROR):
            before = [text for text in lines[max(0, index - FALLBACK_LINE_COUNT) : index] if text.strip()]
            error = line[len(STEP_ERROR) :]
            # "Process completed with exit code N" says nothing the failed check does not.
            return before if error.startswith("Process completed with exit code") else before + [error]
    return [line for line in lines if line.strip()][-FALLBACK_LINE_COUNT:]


def summarize(text):
    """Returns (causes, failed CTest tests, fallback lines); the fallback lines are empty when a cause was found."""
    lines = clean_lines(text)
    causes = (
        find_infrastructure(lines)
        + find_diagnostics(lines)
        + find_test_failures(lines)
        + find_sanitizer_reports(lines)
        + find_coverage_gaps(lines)
    )
    failed_tests = find_failed_tests(lines)
    fallback = [] if causes or failed_tests else last_lines_before_error(lines)
    return causes, failed_tests, fallback


def escape_data(text):
    return text.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def escape_property(text):
    return escape_data(text).replace(":", "%3A").replace(",", "%2C")


def annotations(job_name, causes, failed_tests, fallback):
    """The `::error` workflow commands for the first causes."""
    commands = []
    title = escape_property(job_name)
    for cause in causes[:MAXIMUM_ANNOTATIONS]:
        properties = f"title={title}"
        if cause["path"] and cause["line"]:
            properties = f"file={escape_property(cause['path'])},line={cause['line']},{properties}"
        commands.append(f"::error {properties}::{escape_data(cause['kind'] + ': ' + cause['message'])}")
    if not causes and failed_tests:
        commands.append(f"::error title={title}::{escape_data('failed tests: ' + '; '.join(failed_tests))}")
    if not causes and not failed_tests and fallback:
        commands.append(f"::error title={title}::{escape_data(shorten(fallback[-1]))}")
    return commands


def markdown(job_name, job_url, causes, failed_tests, fallback):
    heading = f"[{job_name}]({job_url})" if job_url else job_name
    text = [f"### {heading} failed", ""]
    if any(cause["kind"] == "infrastructure" for cause in causes):
        text.append("The log shows a runner or network failure, not a code failure: re-run the failed jobs once.")
        text.append("")
    for cause in causes[:MAXIMUM_SUMMARY_ITEMS]:
        quoted = cause["message"].replace("`", "'")
        text.append(f"- **{cause['kind']}**: `{quoted}`")
    if len(causes) > MAXIMUM_SUMMARY_ITEMS:
        text.append(f"- ... and {len(causes) - MAXIMUM_SUMMARY_ITEMS} more in the job log")
    if failed_tests:
        text.append("")
        text.append("Failed tests (CTest):")
        text.extend(f"- {name}" for name in failed_tests)
    if fallback:
        text.append("No known failure pattern; the last lines before the error:")
        text.append("```")
        # Indented, so that no quoted line starts a workflow command when this summary is printed to the log.
        text.extend("  " + line for line in fallback)
        text.append("```")
    text.append("")
    return "\n".join(text)


def main(arguments):
    if len(arguments) not in (2, 3):
        print(__doc__, file=sys.stderr)
        return 2
    # A log can hold characters the console encoding lacks; a summary with a replaced character still reads.
    sys.stdout.reconfigure(errors="replace")
    log_path, job_name = arguments[0], arguments[1]
    job_url = arguments[2] if len(arguments) == 3 else ""
    with open(log_path, encoding="utf-8", errors="replace") as handle:
        causes, failed_tests, fallback = summarize(handle.read())
    summary = markdown(job_name, job_url, causes, failed_tests, fallback)
    # The summary quotes the log: no line of it may run as a workflow command, so commands stop while it is printed.
    resume_token = f"failure-summary-{os.getpid()}"
    print(f"::stop-commands::{resume_token}")
    print(summary)
    print(f"::{resume_token}::")
    if os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as handle:
            handle.write(summary + "\n")
    for command in annotations(job_name, causes, failed_tests, fallback):
        print(command)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
