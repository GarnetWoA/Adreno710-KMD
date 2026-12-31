"""One command per result: per-boot log + build manifest. Text always comes on stdin (quoted heredoc).

new  VERSION                       log entry from the manifest; stdin = change, sign of PASS
done VERSION --boot WHEN [--tests T] [--evidence DIR] [--issues I] [--stable]
                                   stdin = result; replaces "Boot: pending", else adds to the entry
state [--knowledge DIR]            versions, pending entries, last results, stale "stable" claims, unpublished work
--stable keeps the review in BUILDS.md: catalog.check decides, and the old Stable becomes Rollback.
"""
import argparse
import contextlib
import datetime
import fcntl
import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import catalog as c

PENDING = "Boot: pending."
VERSION = r"\d+\.\d+\.\d+\.\d+"
CLAIM = re.compile(rf"({VERSION}) (?:is )?stable\b|\bstable ({VERSION})|estable actual: ({VERSION})", re.I)


def log():
    return c.ROOT / c.LOG


def rows():
    return {p: json.loads(p.read_text()) for p in sorted(c.STORE.glob("*.json"))}


def find(version):
    found = [(p, r) for p, r in rows().items() if r["version"] == version]
    if len(found) != 1:
        raise SystemExit(f"{version}: {len(found)} manifests")
    return found[0]


def write(path, text):
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text(text)
    tmp.chmod(path.stat().st_mode & 0o777)
    tmp.replace(path)


def dump(row):
    return json.dumps(row, indent=2, sort_keys=True) + "\n"


def entry(lines, version):
    found = [i for i, s in enumerate(lines) if re.match(rf"- \d{{4}}-\d\d-\d\d WDDM {re.escape(version)} ", s)]
    return found[-1] if found else None


def text():
    value = " ".join(sys.stdin.read().split())
    if not value:
        raise SystemExit("empty text on stdin")
    return value


@contextlib.contextmanager
def locked():
    with log().open() as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        yield


def new(args):
    _, row = find(args.version)
    deps = row["dependencies"]
    umd = f", UMD `{deps['umd']}`" if isinstance(deps, dict) and deps.get("umd") else ""
    flags = f", `{' '.join(row['args'])}`" if isinstance(row["args"], list) and row["args"] else ""
    body = text()
    with locked():
        old = log().read_text()
        if entry(old.splitlines(), args.version) is not None:
            raise SystemExit(f"{args.version} already has an entry")
        line = (f"- {datetime.date.today()} WDDM {args.version} {row['variant']}{flags} "
                f"(`{row['artifacts']['garnetwddm.sys'][:8]}…`, `{Path(row['package']).name}`){umd}: {body} {PENDING}")
        write(log(), old.rstrip("\n") + "\n" + line + "\n")
    print(line)


def done(args):
    body = text()
    if args.evidence and not (c.ROOT / args.evidence).is_dir():
        raise SystemExit(f"no evidence directory {args.evidence}")
    with locked():
        path, row = find(args.version)
        old = log().read_text()
        lines = old.splitlines()
        i = entry(lines, args.version)
        if i is None:
            raise SystemExit(f"{args.version} has no entry: use new first")
        proof = f", `{args.evidence}`" if args.evidence else ""
        result = f"Boot {args.boot}{proof}: {body}"
        lines[i] = lines[i].replace(PENDING, result) if PENDING in lines[i] else f"{lines[i]} {result}"
        if args.stable:
            lines[i] += " STABLE."
        changed = {path: row}
        row.update({k: v for k in ("tests", "evidence", "issues") if (v := getattr(args, k))})
        if args.stable:
            for p, r in rows().items():
                if r["status"] == "Stable" and p != path:
                    changed[p] = dict(r, status="Rollback")
            row["status"] = "Stable"
        before = {p: p.read_text() for p in changed} | {log(): old}
        try:
            write(log(), "\n".join(lines) + "\n")
            for p, r in changed.items():
                write(p, dump(r))
            c.check(row, c.ROOT / row["package"])
        except BaseException:
            for p, t in before.items():
                write(p, t)
            raise
    print(lines[i])
    print(row["status"], row["version"], "tests:", row["tests"])
    if args.stable:
        print("Now: STATUS.md versions + next action; owner informe only if a contract or hazard changed.")


def state(args):
    all_rows = sorted(rows().values(), key=lambda r: [int(n) for n in r["version"].split(".")])
    stable = [r["version"] for r in all_rows if r["status"] == "Stable"]
    rollback = [r["version"] for r in all_rows if r["status"] == "Rollback"]
    print("Stable", *stable, "| Rollback", *rollback[-1:], "| Newest", all_rows[-1]["version"], all_rows[-1]["status"])
    lines = [s for s in log().read_text().splitlines() if s.startswith("- 20")]
    for s in lines:
        if PENDING in s:
            print("PENDING", s[2:100])
    for s in lines[-3:]:
        s = s[2:]
        print("LOG", s if len(s) < 260 else s[:110] + " … " + s[-140:])
    docs = [c.ROOT / "../GarnetWoA/docs" / n for n in ("STATUS.md", "ROADMAP.md")]
    if args.knowledge:
        docs += [args.knowledge / "context.json", *sorted((args.knowledge / "plans").glob("*.md"))]
    for doc in docs:
        for n, s in enumerate(doc.read_text().splitlines(), 1):
            if doc.name == "STATUS.md" and "Next:" in s:
                print("NEXT", re.search(r"Next:.*?(?:\. |$)", s)[0])
            claims = {v for m in CLAIM.findall(s) for v in m if v}
            if "- [x]" not in s and claims - set(stable):
                print(f"STALE? {doc.name}:{n} calls {' '.join(sorted(claims - set(stable)))} stable")
    def git(*a):
        return subprocess.run(["git", "-C", str(c.ROOT / "../GarnetWoA"), *a], capture_output=True, text=True).stdout.splitlines()
    print("PUBLIC", len(git("status", "--short", "-uno")), "files uncommitted,",
          len(git("log", "--format=%h", "@{u}..")), "commits not pushed")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("new")
    p.add_argument("version")
    p = sub.add_parser("done")
    p.add_argument("version")
    p.add_argument("--boot", required=True)
    for name in ("tests", "evidence", "issues"):
        p.add_argument("--" + name)
    p.add_argument("--stable", action="store_true")
    p = sub.add_parser("state")
    p.add_argument("--knowledge", type=Path)
    args = parser.parse_args()
    {"new": new, "done": done, "state": state}[args.cmd](args)


if __name__ == "__main__":
    main()
