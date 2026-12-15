You are continuing work on cphoto (C17 Win32 photo editor) in
`C:\Users\39389\Documents\XuanZhi9\cphoto`, branch `perf/trace-plan`, starting from the commit that added this file.

Read `docs/PLAN-TRACE-PERF-2026-12-15.md`: first "Review 2026-12-15 (Claude)", then
"Round 2 — fixes before anything structural can be switched on". Do items R1 to R6 in that order.
R7 is no work.

What happened last round: every item was ticked, but measurements against main showed three
defaults made the app slower (Z1, Z4, Z5), T5.2 broke undo, and the structural items S1–S4 race,
lose data on save, never deliver during edits, or break the memory ceiling. A reviewer made those
opt-in and fixed T1.1 and T4 (commit 191a8be). Read 191a8be before you start, and do not undo it.

Rules:
- Code only. Do not write tests, benchmarks or measurements; we verify afterwards.
- Keep every switch opt-in. Do not change any default; we flip defaults after we measure.
- Do not touch the review probes in `probes/review/` or the gates in `tests/`.
- One item (R1, R2, …) per commit, or one commit per numbered sub-point if that is clearer.
  Commit messages say which R item and sub-point they fix.
- `build.bat` must pass after every commit: the LLM selftest and `tools/check.c`
  (max 800 lines a file, 120 a function; split files rather than raise the baseline).
- Tick an item in the Round 2 checklist (`[ ]` → `[x]`, with the commit hash) only when the defect
  it names is gone, not when code was added near it. If you could not fix a sub-point, leave the
  item unticked and write what is missing after it.
- Do not merge, rebase, or push. Do not delete branches.

When you finish, report for each R item: what you changed, the files and functions, the commit,
and anything you were unsure of.
