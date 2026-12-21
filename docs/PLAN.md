# cphoto plan

The only plan in this repository. It comes from a code review of 0e744ba (2026-12-21).

## How to work on it

- Read `docs/RULES.md` first. `build.bat` must pass after every item.
- Work in the order written. One commit per item, with the item number in the message.
- Write code only. Do not write tests or benchmarks: they are done separately, after your work.
- Do not add new `CPHOTO_*` switches unless an item asks for one.
- **PSD is out of scope.** Do not work on `psd*.c`, except where an item says a shared function
  changes and the PSD code must still compile.
- Line numbers refer to 0e744ba. Find the function by name if they have moved.
- If the code does not match what an item says, stop on that item and report it. Do not guess.
- When an item is finished, delete it from this file in the same commit.
- End with a short report: what changed, where, and anything you left out.

Each item is marked **Confirmed** (reproduced by running the code), **Read** (clear from the code, not
run) or **Suspected** (check before fixing).

---

Parts A to F are done (2026-12-21).

These gates differ because the nine window features are now on everywhere (D1). They pass with those
features set to 0. The gates have not been changed yet:

- `test_tree_cache`, `test_engine_plan`: they check a cache that `CPHOTO_GRAPH` replaces.
- `test_perf_counters`: its limits were measured with the features off.
- `test_psd_lazy`: it reads a hidden layer of a .pcc without loading it first.
- `test_invariants`, `test_chunks`: `CPHOTO_GRAPH` keeps each group at 8 bits per channel, so a pixel on
  screen can differ from the exact result by 1 of 255, and by up to 3 with deeply nested groups.

---

## Later: not for this round

These need a decision or a fresh measurement first.

- **First frame on very large documents.** It took 2.2–2.9 s on 2026-12-14. Much of that code has changed
  since, so measure again before planning work.
- **Splitting `engine.c`.** It has 2,574 lines and the limit is 800. Do it when no other work touches it.
- **Removing old switches.** About 50 `CPHOTO_*` switches keep older code paths alive. Rob decides which
  new paths are accepted; then the old ones go.
- **Colour profiles, camera rotation and 16-bit PNG/TIFF** when opening and exporting images.
- **Photo Look parity with LightCraft.** The panel exists. Matching the maths is a project of its own.
- **PSD.** Not a priority; see `RULES.md` section 1. Known problems: a damaged file can freeze the app, and
  saving over the open PSD fails.

Older plans, audits and reports are in git history: `git show 0e744ba:docs/<name>`.
