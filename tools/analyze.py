"""Microsoft's static analyser (cl /analyze) over src: build.bat analyze [--write-baseline | --list].

It follows paths through the code without running it: reads and writes past an array, memory used
uninitialized, NULL followed. Findings are counted per file and warning in tools/analyze-baseline.txt,
which may only shrink: more than listed fails, fewer asks for the line to be lowered."""
import collections, glob, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE = os.path.join(ROOT, "tools", "analyze-baseline.txt")
OUT = os.path.join(ROOT, "obj", "analyze")
# memory: uninitialized, NULL, over-read, overrun, invalid arguments, unterminated strings, stack use, wrong sizes
CODES = "6001 6011 6029 6053 6054 6064 6066 6067 6200 6201 6202 6203 6204 6259 6262 6263 6282 6305 6308 6383 6384 6385 6386 6387 28182 28199".split()


def main():
    os.makedirs(OUT, exist_ok=True)
    files = glob.glob(os.path.join(ROOT, "src", "**", "*.c"), recursive=True)
    inc = ["/I" + os.path.join(ROOT, "src")] + ["/I" + os.path.join(ROOT, "src", d) for d in ("base", "raster", "doc", "paint", "ops", "compose", "io", "engine", "plat", "ui")]
    rsp = os.path.join(OUT, "files.rsp")
    with open(rsp, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join('"%s"' % p for p in files))
    cmd = ["cl", "/nologo", "/std:c17", "/MP", "/c", "/W0", "/analyze", "/analyze:stacksize", "40000", "/D_CRT_SECURE_NO_WARNINGS",
           "/DUNICODE", "/D_UNICODE", "/DNDEBUG"] + inc + ["/Fo" + OUT + "\\", "@" + rsp]
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    if r.returncode:
        print(r.stdout[-3000:], r.stderr[-1000:])
        return 1
    seen, where = set(), collections.defaultdict(list)
    for line in r.stdout.splitlines():
        m = re.match(r"(.*?)\((\d+)\)\s*: warning C(\d+): (.*)", line)
        if not m or m[3] not in CODES or "\\src\\" not in m[1].lower():
            continue
        rel = re.split(r"\\src\\", m[1], flags=re.I)[-1].replace("\\", "/")
        name = rel if rel.startswith("trace/") else os.path.basename(rel)
        if (name, m[2], m[3]) in seen:
            continue
        seen.add((name, m[2], m[3]))
        where["%s C%s" % (name, m[3])].append("src/%s:%s: %s" % (rel, m[2], m[4][:150]))
    now = {k: len(v) for k, v in where.items()}
    if "--write-baseline" in sys.argv:
        with open(BASE, "w", encoding="utf-8", newline="\n") as f:
            f.write("# What cl /analyze reports today, looked through one by one on 2026-12-23. This list may only shrink.\n")
            f.writelines("%s %d\n" % (k, n) for k, n in sorted(now.items()))
        print("analyze: baseline written, %d findings" % sum(now.values()))
        return 0
    if "--list" in sys.argv:
        print("\n".join(w for k in sorted(where) for w in ["%s:" % k] + where[k]))
        return 0
    base = {}
    for line in open(BASE, encoding="utf-8"):
        if line.strip() and line[0] != "#":
            k, n = line.rsplit(" ", 1)
            base[k] = int(n)
    bad = 0
    for k in sorted(set(now) | set(base)):
        n, b = now.get(k, 0), base.get(k, 0)
        if n > b:
            bad += 1
            print("NEW %s: %d, %d known" % (k, n, b))
            print("\n".join("  " + w for w in where[k]))
        elif n < b:
            bad += 1
            print("FIXED %s: %d left of %d -> lower it in tools/analyze-baseline.txt" % (k, n, b))
    print("analyze: %d known findings, %d changed" % (sum(base.values()), bad))
    return 1 if bad else 0


sys.exit(main())
