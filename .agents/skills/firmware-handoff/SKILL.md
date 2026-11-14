---
name: firmware-handoff
description: Final checks and human handoff for completed firmware/build changes. Use after implementation and self-review; excludes read-only audits and reviewer tasks.
---

# Firmware handoff

Run after implementation and main-agent self-review, before calling a firmware
change ready or making an approved local commit. The main agent owns the result;
any independent reviewer output is evidence, not authority.

## 1. Prepare the review candidate

Record the human requirement, comparison base, changed files, and current diff,
including uncommitted work and any SDK changes. Account for every hunk and
identify unrelated user work. Finish self-review, relevant tests, and
`./bin/clang-format-fix -g` before review. Build early only when needed to
resolve a concrete compilation or build-configuration question; the required
final build belongs after review fixes.

**Done when:** the candidate meets the requirement, every hunk is accounted for,
and checks run or unavailable checks with their reasons are recorded.

## 2. Review the change

The main agent reviews the diff against the requirement and applicable risks:
correctness, architecture, embedded resources and hardware, and user-facing
strings and documentation. Use the relevant rubrics when they add useful detail;
an axis with no affected behavior needs no separate review:

- [review-correctness](../review-correctness/SKILL.md)
- [review-architecture](../review-architecture/SKILL.md)
- [review-embedded](../review-embedded/SKILL.md)
- [review-i18n-docs](../review-i18n-docs/SKILL.md)

Work directly by default. Consider one focused independent reviewer when a
specific high-impact or uncertain risk benefits from a fresh perspective enough
to justify the extra context and coordination. Combine related risks in one
review; do not dispatch one reviewer per axis by default. If delegation is
requested or warranted, give each reviewer a compact packet: requirement and
constraints, repository path, comparison base, candidate diff and revision,
specific question, and relevant check results. Include this scope:
"Inspect code, diffs, history, and recorded checks only. No file writes, tests,
builds, or new diagnostics; request needed checks from the main agent."
Reviewers read relevant rule sections and do not run handoff or publish.

Keep the candidate unchanged while independent reviews run, and collect their
results before editing.

**Done when:** applicable risks are reviewed against the candidate and any
independent results are recorded.

## 3. Resolve findings as one batch

Collapse duplicates by root cause and verify findings against reachable code.
Explain rejected findings and keep unresolved disagreements visible. Decide
which advisory cleanups belong to the requirement; defer unrelated improvements.
Apply all accepted fixes together, then verify the whole diff yourself.

Reassess fixes that change behavior, ownership, resource costs, interfaces,
persistent formats, build compatibility, or user-facing information. The main
agent normally verifies follow-up changes. If an independent follow-up is
needed, reuse the reviewer for at most one targeted round limited to the changed
diff and relevant findings. Run affected checks and report substantive
unresolved concerns rather than starting automatic additional rounds.

**Done when:** verified findings are resolved and review covers the final
substantive changes.

## 4. Complete final checks

Run formatting and any affected tests not already green for the final change.
Build each relevant firmware target once after the final substantive firmware or
build edit, including configuration, code-generation sources, and translations.
Follow the [testing rule](../../rules/testing-debugging.md). Preserve green
results after formatting, comments, or documentation alone; repeat a check only
when a change or failure invalidates it. Record commands, outcomes, and concrete
reasons for unavailable checks; an unavailable check is not a pass.

**Done when:** relevant tests, formatting, and final firmware builds have passed,
or missing verification is explicitly reported and handoff remains incomplete.

## 5. Hand off the actual design

Explain old and new behavior, state/resource ownership, affected files, the
important tradeoff, checks, and remaining risks in plain English. Point to the
diff. Ask the human to accept the specific behavior and design tradeoff just
explained, including responsibility for maintaining it. Name the relevant choice:
for example, bounded temporary storage and a fallback when allocation fails.
For a straightforward fix, ask whether the new behavior and its state ownership
match their intent; do not invent a tradeoff. A generic understanding/ownership
question does not complete handoff. Prescribe no confirmation phrase. Recognize
explicit acceptance already given for this logical change; record it once and
reopen only after a material design change. Continuation or commit approval alone
does not establish understanding and ownership.

Give applicable hardware steps with expected results and likely failure signs,
including orientations, resources, and caches when affected. Hardware testing is
the human's responsibility and must happen before a PR is opened. Never claim
hardware verification yourself. Publication follows the root guide's human
ownership policy and the [Git rule](../../rules/git-workflow.md).

**Done when:** checks and review cover the final change, no verified
finding remains, and explicit human acceptance covers the described behavior,
architecture, and maintenance responsibility. The hardware test plan is provided.
If the human rejects the architecture, ask what must change and revise before
calling it ready.
