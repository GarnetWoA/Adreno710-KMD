"""Which phone tests a WDDM package needs, and the review before its first install.

plan   PACKAGE          binaries changed since the last full ALL PASS, and the go.sh command that covers them
review PACKAGE          what an independent reviewer must read: flags and miniport diff since the last full or reviewed version
gate   PACKAGE MODE     used by go.sh before it touches the phone; MODE = full|quick|kernel|display
                        full: WHY="reason" required. Risky miniport change (RISKY, or a flag of RISKY_FLAGS switched on):
                        PACKAGE.tests/review.md must start with "VERDICT: PASS" (REVIEW=skip: only when the user says so)
Builds are reproducible, so equal hashes need no test. Unknown files get the kernel tests.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import catalog as c

SYS = "garnetwddm.sys"
FULL = "full ALL PASS"
MINIPORT = ["drivers/garnet-" + d for d in ("wddm", "gpu", "gmuboot")]
# Tested by every QUICK (modes, cadence, health): no extra part when only these changed.
SCREEN = re.compile(r"drivers/garnet-wddm/(vidpn\.c|(display|refresh|flip|copy|colour|scaled|panel|brightness)[\w.]*)$")
# Where a mistake hangs the phone: GPU registers, power and reset, job queue, GPU memory. Only these need a review (user, 2026-12-28).
RISKY = re.compile(r"drivers/(garnet-gpu/(hw_a710\.c|hw\.h|core\.[ch]|gen\.py)|garnet-gmuboot/.*|garnet-wddm/(exec|mmu)\.[ch])$")
# Flags that switch on such code without a source change. Any other new flag needs no review (user, 2026-12-28).
RISKY_FLAGS = {"ifpc-a", "ddr4"}
# Never inside the miniport.
OUTSIDE = re.compile(r"/(phone|hosttest|inert)/|/(test|hw_fake|refresh_fake|hw_none|fault_client|wddm_client|shell|gpu_m\d)[\w.]*$"
                     r"|\.(sh|ps1|md|orig|json|inf)$")
PARTS = {  # Turnip is under Direct3D 11 and 12 too
    "libvulkan_freedreno.dll": {"turnip", "d3d11", "d3d12"}, "garnet_d3d11umd.dll": {"d3d11"},
    "garnet_d3d12umd.dll": {"d3d12"}, "garnet_d3d12vk.dll": {"d3d12"}, "amdgpu_wddm_vkd3d.dll": {"d3d12"},
    "libgallium_wgl.dll": {"inf"}, "garnet_vulkan.json": {"inf"},
}
ORDER = ["kernel", "d3d11", "d3d12", "turnip", "inf", "temp"]
RESET = re.compile(r"reset|hang|tdr|preempt", re.I)


def number(row):
    return int(row["version"].split(".")[2])


def load():
    rows = [json.loads(p.read_text()) for p in c.STORE.glob("full-*.json")]
    return sorted((r for r in rows if not r.get("legacy")), key=number)


def find(rows, package):
    path = Path(package).resolve()
    found = [r for r in rows if (c.ROOT / r["package"]).resolve() == path]
    if len(found) != 1:
        raise SystemExit(f"{package}: {len(found)} manifests")
    return found[0]


def verdict(row):
    path = c.ROOT / (row["package"] + ".tests") / "review.md"
    return path.read_text().splitlines()[0].strip() if path.is_file() and path.read_text().strip() else ""


def base(rows, row, reviewed=False):
    old = [r for r in rows if number(r) < number(row)
           and (r["tests"] == FULL or reviewed and verdict(r) == "VERDICT: PASS")]
    if not old:
        raise SystemExit(f"{row['version']}: no earlier {FULL}")
    return old[-1]


def binaries(old, new):
    a, b = old["artifacts"], new["artifacts"]
    return sorted(k for k in a.keys() | b.keys() if a.get(k) != b.get(k) and k != "SHA256SUMS")


def inf_text(row):
    text = (c.ROOT / row["package"] / "garnetwddm.inf").read_text()
    return re.sub(r"(?im)^DriverVer.*$", "", text)


def sources(old, new):
    names = c.private("diff", "--name-only", c.source(old), c.source(new), "--", *MINIPORT).splitlines()
    return [n for n in names if not OUTSIDE.search(n)]


def flags(row):
    return [a for a in row["args"] if a]


def choose(changed, files, old_flags, new_flags, inf_changed, diff=""):
    """Parts for go.sh -q, and notes. Pure, for the tests."""
    parts, notes = set(), []
    for name in changed:
        if name == SYS:
            different = set(old_flags) ^ set(new_flags)
            if "temperature" in different and "temperature" in new_flags:
                parts.add("temp")
            elif "temperature" in different:
                notes.append("built without temperature: the temp step of FULL will fail")
            if different or not files or not all(SCREEN.search(f) for f in files):
                parts.add("kernel")
            if "kernel" in parts and RESET.search(diff):
                notes.append("reset or hang code changed: QUICK does not hang the GPU; go.sh -k does (needs its own boot)")
            if any(re.search(r"/(panel|brightness)", f) for f in files):
                notes.append("panel code changed: move the brightness slider by hand, only FULL sweeps it")
        elif name == "garnetwddm.inf":
            parts |= {"inf"} if inf_changed else set()
        elif name.endswith(".ps1"):
            pass  # every install runs them
        else:
            parts |= PARTS.get(name, {"kernel"})
    if "libvulkan_freedreno.dll" in changed:
        notes.append("Turnip changed: short Vulkan CTS too (BUILDS.md)")
    return [p for p in ORDER if p in parts], notes


def miniport_diff(old, new, context=0):
    files = sources(old, new)
    text = c.private("diff", f"-U{context}", c.source(old), c.source(new), "--", *files) if files else ""
    return files, text


def lines(diff):
    return "\n".join(s for s in diff.splitlines() if re.match(r"[+-](?![+-]{2} )", s))


def plan(package):
    rows = load()
    row = find(rows, package)
    old = base(rows, row)
    changed = binaries(old, row)
    files, diff = miniport_diff(old, row)
    parts, notes = choose(changed, files, flags(old), flags(row), inf_text(old) != inf_text(row), lines(diff))
    print(f"{row['version']} against {old['version']} ({FULL}):")
    print("  binaries:", " ".join(changed) or "none")
    if SYS in changed:
        print("  miniport source:", " ".join(f.replace("drivers/garnet-", "") for f in files) or "same")
        if flags(old) != flags(row):
            print("  build flags:", " ".join(flags(old)), "->", " ".join(flags(row)))
    for note in notes:
        print("  note:", note)
    if why := needs_review(rows, row):
        print(f"  review first ({', '.join(why)}): python3 patches/phone_tests.py review {row['package']}  (.opencode/commands/review-driver.md)")
    print("run: " + (f"PART={','.join(parts)} " if parts else "") + f"bash drivers/garnet-wddm/phone/go.sh -q {row['package']}")
    print("FULL only before calling it Stable, or for a risk these cannot show: WHY=\"reason\"")


def risks(files, old_flags, new_flags):
    """Why a changed miniport needs a review; empty: it does not."""
    on = sorted((set(new_flags) - set(old_flags)) & RISKY_FLAGS)
    found = [f.replace("drivers/garnet-", "") for f in files if RISKY.search(f)] + ["flag " + f for f in on]
    return found or ([] if files or set(old_flags) != set(new_flags) else ["binary changed without source or flags"])


def needs_review(rows, row):
    old = base(rows, row, True)
    if SYS not in binaries(old, row) or verdict(row) == "VERDICT: PASS" or row["tests"] == FULL: # already proven: a rollback must not wait
        return []
    return risks(sources(old, row), flags(old), flags(row))


def review(package):
    rows = load()
    row = find(rows, package)
    old = base(rows, row, True)
    files, diff = miniport_diff(old, row, 12)
    print(f"# {row['version']} against {old['version']}\nwrite the verdict to {row['package']}.tests/review.md")
    print("flags:", " ".join(flags(old)), "->", " ".join(flags(row)), "(meaning: drivers/garnet-wddm/build.sh)")
    if flags(old) != flags(row):
        print("A flag changed: code that was compiled out may now run. Read every block it enables, not only the diff.")
    print(diff or ("miniport source: same" if not files else ""))


def gate(package, mode):
    if mode == "full" and not os.environ.get("WHY", "").strip():
        raise SystemExit('STOP: FULL needs a reason, WHY="before Stable" for example. '
                         f"Otherwise: python3 patches/phone_tests.py plan {package}")
    rows = load()
    row = find(rows, package)
    why = needs_review(rows, row)
    if why and os.environ.get("REVIEW") != "skip":
        raise SystemExit(f"STOP: risky miniport change ({', '.join(why)}) and {row['package']}.tests/review.md has no \"VERDICT: PASS\" "
                         "(.opencode/commands/review-driver.md)")


if __name__ == "__main__":
    commands = {"plan": plan, "review": review, "gate": gate}
    if len(sys.argv) < 3 or sys.argv[1] not in commands:
        raise SystemExit(__doc__)
    commands[sys.argv[1]](*sys.argv[2:])
