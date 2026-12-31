#!/usr/bin/env python3
# Reads one evidence directory and prints what it says. Offline, writes nothing.   triage.py <dir> [-l journal.txt] [-m umd.log] [-u <UMD dir of that build>]
# Journal fields: drivers/garnet-wddm/kmd.c note(). UMD lines: driver.cpp trace ("VA <marker> <op> h= va= bytes= ticket=").
import argparse, base64, bisect, glob, os, re, struct, subprocess, sys
ap = argparse.ArgumentParser(); ap.add_argument('dir'); ap.add_argument('-l'); ap.add_argument('-m'); ap.add_argument('-u')
A = ap.parse_args(); H = lambda s: int(s, 16); found = []
def text(p): return open(p, 'rb').read().decode('utf-8-sig', 'replace').replace('\r', '')
def files(*pats): return sorted({f for p in pats for f in glob.glob(os.path.join(A.dir, p)) if os.path.isfile(f)}, key=os.path.getmtime)
def say(kind, s): print(f'{kind:9}{s}')

# ---- journal
paths = [A.l] if A.l else [f for f in files('*.txt', '*/*.txt') if not f.endswith('_prev.txt') and re.search(r'^entries \d+ of 4096', text(f), re.M)] # log_prev.txt: the boot before, choose it with -l
J = []; lost = None; hung = None; clusters = []
if paths:
    t = text(paths[-1]); J = [(int(m[1]), m[2], H(m[3]), H(m[4]), H(m[5])) for m in re.finditer(r'^ *(\d+) ([A-Z_]+) +([0-9a-f]+) +([0-9a-f]+) +([0-9a-f]+)$', t, re.M)]
    print(f'== journal {paths[-1]}' + (f'  (newest of {len(paths)}; -l picks another)' if len(paths) > 1 else ''))
    for m in re.finditer(r'^(entries .*|copies: .*|ANALYZE: .*|no stop condition.*)$', t, re.M): say('OBSERVED', m[1])
    last = max((j[0] for j in J if j[1] in ('SUBMIT', 'FLUSH', 'PT')), default=0)
    # one group of faults per submitted job
    run = []; sub = None
    for j in J + [(0, 'END', 0, 0, 0)]:
        if j[1] == 'FAULT': run.append(j); continue
        if j[1] in ('SUBMIT', 'END') and run: clusters.append((sub, run)); run = []
        if j[1] == 'SUBMIT': sub = j
    for j in J:
        if j[1] == 'WAIT_EXPIRED': say('OBSERVED', f'#{j[0]} waited too long for slot {j[2]} job {j[3]:x}: it never ended')
        if j[1] == 'LOST': lost = j; say('OBSERVED', f'#{j[0]} GPU LOST: last job done {j[3]:x}, last accepted {j[4]:x}')
        if j[1] == 'RESET': say('OBSERVED', f'#{j[0]} reset {"ok" if j[2] else "FAILED"}, last job done {j[3]:x}')
        if j[1] == 'UNEXPECTED' and j[2] in (11, 12, 13, 14):
            if hung is None or hung[0] != j[3] >> 32: hung = (j[3] >> 32, [])
            hung[1].append(j[4])
        if j[1] == 'UNEXPECTED' and j[2] == 7: found.append(f'#{j[0]} UNEXPECTED 7: a list was reset with its job open{" (after the GPU was lost: a consequence)" if lost else ""}; ' + {1: 'Windows says done, marker MISSING', 2: 'Windows says NOT done'}.get(j[4] >> 12, f'count {j[4]:x} (before 0.0.56.0: reason not logged)'))
    if hung: say('OBSERVED', f'hung job {hung[0]:x}, command buffers ' + ' '.join(f'{v:x}' for v in hung[1]))

# ---- user-mode address log
um = A.m or next(iter(files('umd*.log')[::-1]), None); U = []; acts = []
if um:
    n = 0
    for n, l in enumerate(open(um, encoding='utf-8', errors='replace'), 1):
        m = re.match(r'(\d+):\d+: VA ([0-9a-f]+) ([\w-]+) h=([0-9a-f]+) va=([0-9a-f]+) bytes=([0-9a-f]+) ticket=([0-9a-f]+)', l)
        if m: U.append((n, m[1], H(m[2]), m[3], H(m[4]), H(m[5]), H(m[6]), H(m[7])))
        elif re.match(r'\d+:\d+: (drop own=(?!0 )|detach|SetDisplayMode|DestroyDevice|RotateResource)', l): acts.append((n, l.split(':')[0], l.split(': ', 1)[1].strip()))
    print(f'== user-mode log {um}: {n} lines, {len(U)} address events')
    bad = [e for e in U if e[3] == 'free-failed']
    if bad: say('OBSERVED', f'{len(bad)} free-failed (we freed an address Windows had already taken): lines ' + ' '.join(str(e[0]) for e in bad[:8]))

def blame(sub, lo, hi):
    """Who took [lo,hi] away before the job `sub`? Same first command buffer = same job; addresses repeat, so take the last with the range known."""
    va, size = sub[4] >> 32, sub[4] & 0xffffffff; best = None
    for k, e in enumerate(U):
        if e[3] != 'ib' or e[4] or (e[5], e[6]) != (va, size): continue
        ctx = [x for x in U[:k] if x[1:3] == e[1:3] and x[3] != 'ib' and x[5] <= lo < x[5] + x[6]]
        if ctx: best = (k, e, ctx)
    if not best: return say('UNKNOWN', 'no matching job with that range in the user-mode log')
    k, e, ctx = best; maps = [x for x in ctx if x[3] in ('map', 'import')]; m = maps[-1] if maps else None
    if not m: return say('UNKNOWN', f'job found (line {e[0]}, pid {e[1]}) but not who mapped the range')
    gone = [x for x in ctx if x[0] > m[0] and x[3] in ('free', 'evict')]
    after = next((x for x in U[k:] if x[1:3] == e[1:3] and x[4] == m[4] and x[3].startswith('free')), None)
    say('OBSERVED', f'user mode: {m[3]} h={m[4]:x} {m[5]:x}+{m[6]:x} line {m[0]}; job line {e[0]} pid {e[1]}; ' + (f'our {gone[-1][3]} BEFORE the job, line {gone[-1][0]}' if gone else 'no evict or free of ours before the job') + (f'; later {after[3]} line {after[0]}' if after else ''))
    for a in [a for a in acts if m[0] < a[0] < e[0] and a[1] == e[1]][-3:]: say('', f'just before the job, line {a[0]}: {a[2]}')
    found.append('OUR EARLY FREE: the job used a range we had already given back' if gone else 'TAKEN BY WINDOWS while we still held it: look at what was destroyed just before the job, by handle' + (' (our own later free failed: same pattern as 0.0.59.0, fixed in 0.0.61.0)' if after and after[3] == 'free-failed' else ''))

# ---- faults, each group with the history of its range
if clusters: print('== faults')
for sub, run in clusters:
    lo, hi = min(f[2] for f in run), max(f[2] for f in run)
    say('OBSERVED', f'#{run[0][0]}..#{run[-1][0]} {len(run)}{"+ (log stops at 64)" if len(run) >= 64 else ""} {"write" if run[0][3] >> 36 & 1 else "read"} faults {lo:x}..{hi:x}')
    if run[0][0] >= 3840 or not sub: # kmd.c LOG_ROUTINE: no SUBMIT, PT or FLUSH is logged from there on
        say('UNKNOWN', f'job and range history NOT in the journal: routine lines stopped at #{last}. Repeat right after a driver start, or read the user-mode log'); continue
    say('INFERRED', f'job {sub[3] & 0xffffffff:x} slot {sub[3] >> 32} (last submitted, #{sub[0]}, first buffer {sub[4] >> 32:x})')
    fl = [j for j in J if j[1] == 'FLUSH' and j[0] < run[0][0] and j[2] == sub[3] >> 32 and j[3] <= lo < j[4]]
    if fl: say('OBSERVED', f'range last changed at #{fl[-1][0]}: {fl[-1][3]:x}..{fl[-1][4]:x} ({fl[-1][4] - fl[-1][3]:x} bytes), {sub[0] - fl[-1][0]} lines before the job')
    if U: blame(sub, lo, hi)
    if hung and hung[0] != sub[3] & 0xffffffff:
        for v in hung[1]:
            if fl and fl[-1][3] <= v < fl[-1][4]: found.append(f'ADDRESS REUSED: hung job {hung[0]:x} has commands at {v:x}, inside the range job {sub[3] & 0xffffffff:x} still read; fix the faults first')
if not clusters and J: say('OBSERVED', 'no GPU fault logged')

# ---- hang trace: HangFirst is the first of a driver load, HangLast the last one ever saved, so both can be older than the failure
blobs = {}
for f in files('Hang*.bin', '*/Hang*.bin'): blobs[os.path.basename(f)[:-4]] = open(f, 'rb').read()
for f in files('trace.txt', 'resettrace.txt', 'hang*.b64', '*/hang*.b64'):
    for m in re.finditer(r'^(?:B64 )?(Hang\w+) ([A-Za-z0-9+/=]{100,})$', text(f), re.M): blobs.setdefault(m[1], base64.b64decode(m[2]))
if blobs: print('== hang trace')
for n, b in blobs.items():
    if len(b) != 52940: say('UNKNOWN', f'{n}: old format, {len(b)} bytes, use pm4.py'); continue
    w = struct.unpack('<13235I', b); fence, slot, count = w[1], w[2], w[4]; ibs = [w[5 + 3 * i] | w[6 + 3 * i] << 32 for i in range(min(count, 256))]
    fits = lost and lost[3] < fence <= lost[4]
    say('OBSERVED', f'{n} job {fence:x} slot {slot} buffers ' + ' '.join(f'{v:x}' for v in ibs) + ('' if fits else '  <- NOT the job of this journal (or journal without LOST): do not mix'))
if blobs: say('NEXT', 'full decode: python3 -I collect/gpu/wddm/2026-12-24-wddm-a710/pm4.py <blob>')

# ---- full user dump: faulting thread, with names where the DLL of the same build has symbols
def dump(path):
    f = open(path, 'rb').read(); u = lambda s, o: struct.unpack_from('<' + s, f, o); n, d = u('II', 8)
    st = {t: r for t, s, r in (u('III', d + 12 * i) for i in range(n))}; mods = []
    for i in range(u('I', st[4])[0]):
        b, s = u('QI', st[4] + 4 + 108 * i); r = u('I', st[4] + 24 + 108 * i)[0]; mods.append((b, s, f[r + 4:r + 4 + u('I', r)[0]].decode('utf-16le').split('\\')[-1]))
    if 6 not in st: return say('UNKNOWN', 'dump without an exception')
    cnt, base = u('QQ', st[9]); mem = []
    for i in range(cnt): a, s = u('QQ', st[9] + 16 + 16 * i); mem.append((a, s, base)); base += s
    mem.sort(); keys = [m[0] for m in mem]
    def rd(a):
        i = bisect.bisect_right(keys, a) - 1
        return u('Q', mem[i][2] + a - mem[i][0])[0] if i >= 0 and a + 8 <= mem[i][0] + mem[i][1] else None
    def name(a, ret=1):
        for b, s, m in mods:
            if b <= a < b + s:
                p = os.path.join(A.u or '', m); r = ''
                if A.u and os.path.isfile(p):
                    h = open(p, 'rb').read(4096); pe = struct.unpack_from('<I', h, 60)[0]
                    if struct.unpack_from('<I', h, pe + 80)[0] != s: r = ' (other build in -u)'
                    elif not struct.unpack_from('<I', h, pe + 12)[0]: r = '' # stripped: the nearest export would be a wrong name
                    else: r = ' ' + subprocess.run(['llvm-symbolizer', '--relative-address', '--no-inlines', '--obj=' + p, hex(a - b - 4 * ret)], capture_output=True, text=True).stdout.split('\n')[0]
                return f'{m}+{a - b:#x}{r}'
        return hex(a)
    code = u('I', st[6] + 8)[0]; bad = u('Q', st[6] + 48)[0]; g = u('33Q', u('I', st[6] + 164)[0] + 8); M = 0xffffffffffff
    say('OBSERVED', f'thread {u("I", st[6])[0]:x} exception {code:#x} address {bad:#x} at {name(g[32], 0)}')
    fp, seen = g[29], [name(g[30] & M)]
    while len(seen) < 16 and (nx := rd(fp)) is not None and (lr := rd(fp + 8)):
        seen.append(name(lr & M))
        if nx <= fp: break
        fp = nx
    out = []; [out.append(s) for s in seen if not out or s != out[-1]]
    for s in out: print('          < ' + s)
    # Turnip and our UMD keep no frame chain everywhere: their return addresses are also read off the stack
    raw = [name(v & M) for a in range(g[31], g[31] + 0x400, 8) if (v := rd(a)) and any(b <= v & M < b + s and re.search('garnet|vulkan_free', m) for b, s, m in mods)]
    if raw: say('INFERRED', 'ours on the stack (may include old values):'); [print('          ? ' + s) for s in raw[:14]]
    if 'vulkan' in seen[0] and 'mtx_lock' in seen[0] and bad < 4096: found.append('lock inside a destroyed or overwritten Vulkan object: compare with the 21:17 crash, fixed in 0.0.57.0')
for f in files('*.dmp', '*/*.dmp'):
    print(f'== dump {f}')
    if open(f, 'rb').read(4) != b'PAGE': dump(f); continue
    sys.stdout.flush(); subprocess.run([sys.executable, '-I', os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dbginfo.py'), f], stderr=subprocess.STDOUT)

for f in files('state.txt', 'events.txt', 'dumps.txt'):
    l = [x for x in text(f).split('\n') if x.strip()]; print(f'== {os.path.basename(f)} ({len(l)} lines)'); print('\n'.join(x[:220] for x in l[-14:]))
print('== verdict'); print('\n'.join('- ' + s for s in dict.fromkeys(found)) if found else '- no known signature: say UNKNOWN; static analysis or one new log line, not another round')
