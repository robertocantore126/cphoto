# cphoto

Read `docs/RULES.md` before changing anything: layers, file and function size limits, the
tracer every subsystem must report to, measuring rules, and the git rules. `build.bat` runs
`tools/check.c` first; a new violation fails the build, and `tools/check-baseline.txt` (known
debt) may only shrink. Open work is in `docs/PLAN.md`, the only plan.

- Build: `build.bat` (about 2 s). Rule check only: `build.bat check`.
- PhotoCraft (Rust, `../photocraft`) is the reference for formulas; port them, do not invent.
- PSD is not a priority: do no PSD work unless Rob asks for it.
- Docs: README, `docs/RULES.md`, `docs/PLAN.md` and `docs/LLM.md` only. Do not add reports or dated plans.
- Commit only with build and checks green, as the configured noreply identity.
