#!/usr/bin/env python3
"""Desktop cadence while rt_test draws, from a PresentMon 2.6.1 CSV. Reports only, no threshold.

python3 -I cadence.py frames.csv | --self-test
"""
import csv
import sys
from collections import defaultdict
from statistics import median

MIN_FRAMES = 30  # fewer rows make the medians meaningless


def number(text):
    return None if text == 'NA' else float(text)


def middle(rows, column):
    values = [v for v in (number(r[column]) for r in rows) if v is not None]
    if len(values) < MIN_FRAMES:
        raise ValueError(f'only {len(values)} values in {column}, need {MIN_FRAMES}')
    return median(values)


def uneven(rows):
    """95th percentile of the display intervals; the median hides lost refreshes (0.0.94.0)."""
    v = sorted(x for r in rows if (x := number(r['MsBetweenDisplayChange'])) is not None)
    p95 = v[int(.95 * len(v))]
    return f"p95 {p95:.2f} ms, {sum(x > 1.5 * median(v) for x in v)} late{' UNEVEN' if p95 > 1.5 * median(v) else ''}"


def summary(rows):
    chains = defaultdict(list)
    for r in rows:
        chains[r['Application'].lower(), r['ProcessID'], r['SwapChainAddress']].append(r)
    tests = [c for c in chains if c[0] == 'rt_test.exe']
    if len(tests) != 1:
        raise ValueError(f'need one rt_test.exe process and swapchain, found {len(tests)}')
    rt = chains[tests[0]]
    if len(rt) < MIN_FRAMES:
        raise ValueError(f'only {len(rt)} rt_test frames, need {MIN_FRAMES}')
    times = [float(r['TimeInMs']) for r in rt]
    start, end = min(times), max(times)
    inside = {c: [r for r in v if start <= float(r['TimeInMs']) <= end] for c, v in chains.items()}
    # main dwm chain: the one with most frames while the test draws
    dwm = max((v for c, v in inside.items() if c[0] == 'dwm.exe'), key=len, default=[])
    if len(dwm) < MIN_FRAMES:
        raise ValueError(f'only {len(dwm)} dwm frames during rt_test, need {MIN_FRAMES}')
    shown = sum(number(r['MsUntilDisplayed']) is not None for r in rt)
    return (f"dwm present {middle(dwm, 'MsBetweenPresents'):.2f} ms, "
            f"display {middle(dwm, 'MsBetweenDisplayChange'):.2f} ms (medians, n={len(dwm)}), {uneven(dwm)}; "
            f"rt_test shown {shown}/{len(rt)}; "
            f"{len(rows) - len(rt) - len(dwm)} other frames excluded")


def self_test():
    def row(app, pid, chain, t, step, shown='14'):
        return dict(Application=app, ProcessID=pid, SwapChainAddress=chain, TimeInMs=str(t),
                    MsBetweenPresents=str(step), MsBetweenDisplayChange=str(step), MsUntilDisplayed=shown)
    rt = [row('rt_test.exe', '1', 'a', 1000 + 8 * i, 8, 'NA' if i % 2 else '14') for i in range(100)]
    dwm = [row('dwm.exe', '2', 'b', 1000 + 16 * i, 16) for i in range(50)]
    # outside the test span, a second dwm chain, another program
    noise = [row('dwm.exe', '2', 'b', 10, 99), row('dwm.exe', '2', '0x0', 1100, 99), row('x.exe', '3', 'c', 1100, 99)]
    assert summary(rt + dwm + noise) == ('dwm present 16.00 ms, display 16.00 ms (medians, n=50), p95 16.00 ms, 0 late; '
                                         'rt_test shown 50/100; 3 other frames excluded')
    for bad in (dwm, rt, rt[:5] + dwm, rt + dwm + [row('rt_test.exe', '9', 'd', 1100, 8)]):
        try:
            summary(bad)
        except ValueError:
            continue
        raise AssertionError('bad input accepted')
    print('self-test PASS')


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if sys.argv[1] == '--self-test':
        self_test()
    else:
        try:
            with open(sys.argv[1], encoding='utf-8-sig', newline='') as f:
                print(summary(list(csv.DictReader(f))))
        except (OSError, ValueError, KeyError) as e:
            sys.exit(f'cadence: {type(e).__name__}: {e}')
