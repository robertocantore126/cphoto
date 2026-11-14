# PhotoCraft C

Read `docs/RULES.md` before changing anything: layers, file and function size limits, the
tracer every subsystem must report to, measuring rules, and the git rules. `build.bat` runs
`tools/check.c` first; a new violation fails the build, and `tools/check-baseline.txt` (known
debt) may only shrink.

- Build: `build.bat` (about 2 s). Rule check only: `build.bat check`.
- PhotoCraft (Rust, `../photocraft`) is the reference for formulas; port them, do not invent.
- Commit only with build and checks green, as the configured noreply identity.
