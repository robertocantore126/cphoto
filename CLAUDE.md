# cphoto

Read `docs/RULES.md` before changing anything: layers, file and function size limits, the
tracer every subsystem must report to, measuring rules, and the git rules. `build.bat` runs
`tools/check.c` first; a new violation fails the build, and `tools/check-baseline.txt` (known
debt) may only shrink. Open work is in `docs/PLAN.md`, the only plan.

- Sources: one folder per module under `src/` (table in RULES 4.1). A new `.c` file is built automatically; its name decides its folder and layer.
- Build: `build.bat` (about 40 s with its command contract). Rule check only: `build.bat check`.
- After changing pointers, sizes or lifetimes: `build.bat asan` (memory errors) and `build.bat analyze`. See RULES 4.3.
- A command must not make its pixels before it returns: RULES 4.4 says what to use, `tests/test_fast_path.c` checks it.
- PhotoCraft (Rust, `../photocraft`) is the reference for formulas; port them, do not invent.
- PSD is not a priority: do no PSD work unless Rob asks for it.
- Docs: README, `docs/RULES.md`, `docs/PLAN.md` and `docs/LLM.md` only. Do not add reports or dated plans.
- Commit only with build and checks green, as the configured noreply identity.
