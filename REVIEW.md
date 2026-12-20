# Review instructions

Only AI agents write this code and pull requests merge on their own once CI passes, so a review is the one place a person-like reader looks at a change.

## What counts as a failure

A finding is Important only when the change makes the engine or a game behave wrongly, or breaks a rule in AGENTS.md section 3.1, which only review catches.
Everything else is a Nit at most.

## Always say when a check gets weaker

These files decide what passes: `.github/`, `cmake/Check*.cmake`, `cmake/VerifyModuleDag.cmake`, `.clang-tidy`, `.clang-format`, `scripts/ci/`, `scripts/check/check.sh`, `.claude/`.
When a pull request changes one of them, say in the summary which check now lets more through, or that none does.
This is a note for the owner, not a reason to block the merge.

## Evidence

Every finding cites the `file:line` it rests on; a claim inferred from a name alone is not a finding.

## Do not report

What CI already checks: formatting, clang-tidy, build errors, failing tests, changed-line coverage, mutation score, and the rules in AGENTS.md sections 3.2 and 3.3.

## Nits

Report at most five Nits per review.
