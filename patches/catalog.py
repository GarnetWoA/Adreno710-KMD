"""Private WDDM build records. See BUILDS.md."""
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "drivers/garnet-wddm/out"
STORE = ROOT / "patches/manifests"
LOG = "patches/recipe-20261126/README.md"
HISTORY = "collect/gpu/wddm/2026-12-24-wddm-a710"
UNKNOWN = "UNKNOWN"


def sha(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def save(path, data):
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with path.open("x") as f:
        json.dump(data, f, indent=2, sort_keys=True)
        f.write("\n")


def version(pkg):
    match = re.search(r"^DriverVer\s*=\s*([\d/]+),\s*(\d+(?:\.\d+){3})\s*$",
                      (pkg / "garnetwddm.inf").read_text(), re.I | re.M)
    if not match:
        raise ValueError(f"{pkg}: invalid DriverVer")
    return match.groups()


def artifacts(pkg, legacy=False):
    if any(p.is_symlink() or not p.is_file() for p in pkg.iterdir()):
        raise ValueError(f"{pkg}: non-regular entry")
    hashes = {p.name: sha(p) for p in pkg.iterdir()}
    if "garnetwddm.sys" not in hashes:
        raise ValueError(f"{pkg}: missing miniport")
    if legacy and "SHA256SUMS" not in hashes:
        return hashes
    expected = [f"{v}  {k}" for k, v in hashes.items() if k != "SHA256SUMS"]
    if sorted((pkg / "SHA256SUMS").read_text().splitlines()) != sorted(expected):
        raise ValueError(f"{pkg}: SHA256SUMS mismatch")
    return hashes


def run(*args):
    return subprocess.check_output(args, cwd=ROOT, text=True).strip()


def private(*args):
    return run("git", *args)


def source(row):
    """Commit with the miniport of a package. Older ones: refs/packages, imported from the original private history."""
    try:
        return private("rev-parse", "-q", "--verify", f"refs/packages/{row['version']}")
    except subprocess.CalledProcessError:
        return row["source"]


def capture(kit, *args):
    sources = ["drivers/garnet-" + name for name in ("gpu", "wddm", "gmuboot")]
    diff = subprocess.check_output(["git", "diff",
                                    "--binary", "HEAD", "--", *sources], cwd=ROOT).decode()
    tracked = set(private("ls-files", "--", *sources).splitlines())
    extra = [str(p.relative_to(ROOT)) for src in sources for p in (ROOT / src).rglob("*")
             if p.suffix in {".c", ".h", ".inf", ".asm", ".sh", ".py"} and "out" not in p.parts
             and str(p.relative_to(ROOT)) not in tracked]
    if extra:
        raise ValueError(f"commit new source first: {extra}")
    save(OUT / "build.json", {
        "source": private("rev-parse", "HEAD"), "public": run("git", "-C", "../GarnetWoA", "rev-parse", "HEAD"),
        "changes": diff or "clean", "args": list(args),
        "date": datetime.datetime.now(datetime.timezone.utc).isoformat(),
        "toolchain": [run("clang-cl", "--version").splitlines()[0], run("lld-link", "--version"), kit],
        "dependencies": {"kit_lock": sha(ROOT / "tools/kmdf_toolchain/SOURCES.txt"),
                         "firmware": sha(OUT / "a710/garnetgpu.fw")},
        "outputs": {str(p.relative_to(OUT)): sha(p) for p in OUT.glob("*/garnetwddm.*")
                    if p.suffix in {".sys", ".inf"}}})


def record(pkg, variant, legacy=False):
    inf_date, ver = version(pkg)
    return dict(component="garnet-wddm", variant=variant, version=ver, inf_date=inf_date,
                package=os.path.relpath(pkg, ROOT), artifacts=artifacts(pkg, legacy),
                date=UNKNOWN, source=UNKNOWN, public=UNKNOWN, changes=UNKNOWN, dependencies=UNKNOWN,
                args=UNKNOWN, toolchain=UNKNOWN, image="G109", status="Testing",
                tests=UNKNOWN, evidence=UNKNOWN, issues=UNKNOWN, install="drivers/garnet-wddm/phone/go.sh",
                recovery="collect/gpu/wddm/2026-12-23-wddm-inf/ROLLBACK.md")


def programs(directory):
    return {name: sha(directory / name) for name in ("umd_test.exe", "umd_rt_test.exe", "rt_test.exe")}


def test_dir(row):
    deps = row["dependencies"]
    directory = ROOT / deps["umd"]
    if programs(directory) != deps["programs"]:
        raise ValueError("UMD test programs changed")
    return directory


def runner(path):
    hashes = artifacts(Path(path))
    matches = [row for file in STORE.glob("*.json")
               if (row := json.loads(file.read_text()))["artifacts"] == hashes]
    if len(matches) != 1:
        raise ValueError("no unique matching build manifest")
    row = matches[0]
    print(ROOT / "collect/2026-12-25-umd4" if row.get("legacy") else test_dir(row))


def package(variant, path, umd=""):
    pkg = Path(os.path.abspath(path))  # collect/ is a link: keep the path inside this checkout
    row = record(pkg, variant)
    meta = json.loads((OUT / "build.json").read_text())
    for ext in ("sys", "inf"):
        name = "garnetwddm." + ext
        if row["artifacts"][name] != meta["outputs"][variant + "/" + name]:
            raise ValueError("package differs from recorded build")
    row.update(meta)
    row["dependencies"]["umd"] = os.path.relpath(umd, ROOT) if umd else None
    source = Path(umd) / "SOURCE" if umd else None  # written by new.sh
    row["dependencies"]["umd_source"] = source.read_text().strip() if source and source.exists() else UNKNOWN
    if umd:
        row["dependencies"]["programs"] = programs(Path(umd))
    coverage([json.loads(p.read_text()) for p in STORE.glob("*.json")] + [row], set())
    save(STORE / f"{variant}-{row['version']}.json", row)


def historical():
    for pkg in sorted((ROOT / HISTORY).glob("v*")):
        if not pkg.is_dir() or not re.fullmatch(r"v\d+", pkg.name):
            continue
        n = int(pkg.name[1:])
        if n > 45:
            continue
        row = record(pkg, "full" if n >= 22 else "a710", True)
        row.update(status="Archive", legacy=True, log=LOG, install="Historical only")
        if "SHA256SUMS" in row["artifacts"]:
            old = f"collect/2026-12-24-wddm-a710/{pkg.name}/SHA256SUMS"
            rev = private("log", "-1", "--format=%H", "593d430", "--", old)
            if rev and private("show", rev + ":" + old) == (pkg / "SHA256SUMS").read_text().strip():
                row["package_commit"] = rev
        if n in (21, 41, 45):
            row.update(status={21:"Rollback", 41:"Stable", 45:"Testing"}[n],
                       tests="full ALL PASS" if n != 45 else "visual PASS; HZSET FAIL; full pending",
                       evidence=f"{HISTORY}/v{n}.tests/live" + ("-d" if n == 45 else ""),
                       date="2026-12-24" if n == 21 else "2026-12-25",
                       issues={21:"NonLocalBudgetGroup divide risk", 41:"60 Hz; release and reset risks",
                               45:"Late frames; read faults after rate change; release and reset risks"}[n],
                       install="drivers/garnet-wddm/phone/go.sh; fresh G109; see GPU_WDDM.md")
        file = STORE / f"v{n}.json"
        if not file.exists():
            save(file, row)


def check(row, pkg):
    if row["status"] not in {"Stable", "Testing", "Rollback", "Archive"}:
        raise ValueError("unknown status")
    if row["status"] == "Stable":
        evidence = ROOT / row["evidence"]
        log = (ROOT / LOG).read_text().splitlines()
        prefix = row["artifacts"]["garnetwddm.sys"][:8]
        if (row["tests"] != "full ALL PASS" or evidence != Path(str(pkg) + ".tests/live")
                or not (evidence / "log.txt").is_file()
                or not any(row["version"] in line and prefix in line and "full run ALL PASS" in line for line in log)):
            raise ValueError("matching full ALL PASS log and evidence required")
    if row["artifacts"] != artifacts(pkg, row.get("legacy")) or row["version"] != version(pkg)[1]:
        raise ValueError(f"{pkg}: manifest mismatch")


def coverage(rows, packages):
    seen = set()
    versions = {r["version"] for r in rows if r.get("legacy")}
    for row in rows:
        pkg = (ROOT / row["package"]).resolve()
        if pkg in seen or (not row.get("legacy") and row["version"] in versions):
            raise ValueError(f"duplicate package or DriverVer: {pkg}")
        seen.add(pkg)
        versions.add(row["version"])
    if packages - seen or not seen:
        raise ValueError(f"missing catalog entries: {packages - seen}")


def verify():
    counts = {}
    rows = []
    for path in sorted(STORE.glob("*.json")):
        row = json.loads(path.read_text())
        pkg = ROOT / row["package"]
        check(row, pkg)
        if not row.get("legacy") and row["dependencies"]["umd"]:
            test_dir(row)
        rows.append(row)
        status = row["status"]
        counts[status] = counts.get(status, 0) + 1
        if status != "Archive":
            print(status, row["version"], row["variant"], path.name)
    # Three pre-version experiment roots mix installer files and logs.
    roots = {ROOT / HISTORY.replace("-a710", "-" + v) for v in ("none", "inert", "a710")}
    packages = {p.parent for p in (ROOT / "collect").rglob("garnetwddm.sys")
                if (p.parent / "wddm_install.ps1").exists() or (p.parent / "SHA256SUMS").exists()}
    # An exact copy of a catalogued package is not a package of its own; a changed copy still fails.
    packages -= roots | {ROOT / r["package"] for r in rows}
    coverage(rows, {p for p in packages if artifacts(p) not in [r["artifacts"] for r in rows]})
    print(len(rows), "verified", counts)


if __name__ == "__main__":
    os.umask(0o077)
    commands = {"capture": capture, "package": package, "historical": historical, "verify": verify, "runner": runner}
    commands[sys.argv[1]](*sys.argv[2:])
