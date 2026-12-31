#!/usr/bin/env python3
"""Table of a loads.sh directory: median over the rounds, and the range of shown frames."""
import csv, re, sys
from pathlib import Path
from statistics import median

def times(rows, name):
    v = sorted(float(r['TimeInMs']) + float(r['MsUntilDisplayed']) for r in rows if r['Application'] == name and r['MsUntilDisplayed'] != 'NA')
    return [b - a for a, b in zip(v, v[1:])]

def one(d):
    rows = list(csv.DictReader((d / 'frames.csv').open(encoding='utf-8-sig')))
    rt = [r for r in rows if r['Application'] == 'rt_test.exe']
    lo, hi = float(rt[0]['TimeInMs']), float(rt[-1]['TimeInMs'])
    gaps = times([r for r in rows if lo <= float(r['TimeInMs']) <= hi], 'dwm.exe')
    a, b = ([int(x) for x in l.split()] for l in (d / 'counters.txt').read_text().splitlines())
    n = [y - x for x, y in zip(a, b)]
    app = times(rt, 'rt_test.exe')
    # looks woken over 1.5 ms late (why 8 to 10) of all looks (why 5 to 10); 0 without GW_WHY
    return dict(shown=len(app) + 1, rate=1000 * len(app) / sum(app), p95=sorted(gaps)[int(.95 * len(gaps))], worst=max(gaps), over17=sum(g > 17.5 for g in gaps),
                held=sum(n[:3]), unseen=sum(n[3:7]), late=sum(n[10:13]), looks=sum(n[7:13]), temp=b[-1] / 10)

out = Path(sys.argv[1]); arms = {}
for d in sorted(out.glob('*/frames.csv')):
    arms.setdefault(re.sub(r'-\d+$', '', d.parent.name), []).append(one(d.parent))
print((out / 'build.txt').read_text().strip())
print('load   runs shown/298 (range)  per_s  dwm_p95 worst  gaps>17.5  held  unseen  late/looks  C')
for k in sorted(arms, key=lambda k: ['idle', 'cpu', 'mem', 'disk', 'gpu', 'mix'].index(k.rstrip('4')) + k.endswith('4') / 2):
    v = arms[k]; m = lambda f: median(x[f] for x in v)
    print(f"{k:6} {len(v)}    {m('shown'):.0f} ({min(x['shown'] for x in v)}-{max(x['shown'] for x in v)})  {m('rate'):6.1f}  {m('p95'):6.2f} {max(x['worst'] for x in v):6.1f}  {m('over17'):5.0f}  {m('held'):5.0f}  {m('unseen'):5.0f}  {m('late'):.0f}/{m('looks'):.0f}  {m('temp'):.1f}")
