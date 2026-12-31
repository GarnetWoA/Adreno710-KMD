#!/usr/bin/env python3
# What the driver put into a Windows GPU timeout dump (0x117, LiveKernelReports\\WATCHDOG): collect() in kmd.c, hw_dump() in hw_a710.c. From 0.0.84.0. Offline.
#   dbginfo.py <WATCHDOG*.dmp> [blob]      blob: writes the look at the job after 1 s in the format of HangLast, for pm4.py
import struct, sys
NAMES = '? START STOP POWER QUERY PROCESS PROCESS_END DEVICE CONTEXT ALLOC ROOT PT PT_REFUSED FLUSH FILL COPY APERTURE OTHER_PAGING SUBMIT REJECT PREEMPT CANCEL RESET LOST UNEXPECTED WAIT_EXPIRED CALL PTE_ODD POST DISPLAY FLIP SHOW_FAILED SYNC_FAILED FAULT TEMP'.split()
BLOCK = {0: 'CP', 3: 'UCHE', 4: 'CCU', 6: 'flag cache'}
HEAD = '<4sIIIQQ13I4I6I3I'; IBS, LOG = 32, 64
SAMPLE = 4 * (2118 + 17 + 4096) # struct hang_sample
d = open(sys.argv[1], 'rb').read(); at = d.find(b'GWDB')
if d[:4] != b'PAGE' or at < 0: sys.exit('no data of our driver in this file (needs 0.0.84.0 or newer)')
d = d[at:]; size = struct.unpack_from('<I', d, 8)[0]
d += bytes(max(0, 65536 - len(d))) # Windows drops the zeros at the end
v = struct.unpack_from(HEAD, d)
(_, version, _, reason, now, started, running, lost, resetting, acked, abandon, preempts, head, tail, done, accepted, wptr, marker, token,
 fence, slot, count, looked, faults, fsr, va, fsynr, block, uche, end, _, _) = v
if version != 1: sys.exit(f'unknown version {version}')
print(f'code {reason:#x}; last job done {done:x}, last accepted {accepted:x}, waiting {max(0, (tail - head) & 0xffffffff)}, preemptions asked {preempts}')
print(f'state: running {running} lost {lost} resetting {resetting} acked {acked} abandon {abandon}; marker {marker:x} wanted {token:x} ring wptr {wptr:x}')
o = struct.calcsize(HEAD)
if running:
    print(f'JOB {fence:x} process slot {slot}, {f"{(now - started) / 1e4:.0f} ms on the GPU" if started else "time unknown"}, {"GPU finished it (marker there), completion not seen" if marker == token else "GPU did not finish it"}')
    for i in range(min(count, IBS)):
        iova, dwords, _ = struct.unpack_from('<QII', d, o + 16 * i); print(f'   buffer {i}: {iova:x} {dwords} dwords')
    if count > IBS: print(f'   and {count - IBS} more')
else: print('NO JOB on the GPU: Windows waited for something else (see the log below)')
print(f'page faults since the start {faults}' + (f', last: address {va:x} FSR {fsr:x} {"write" if fsynr & 16 else "read"} by {BLOCK.get(block & 255, hex(block & 255))} (UCHE {uche:x})' if faults else ''))
o += 16 * IBS; n = min(end, LOG)
print(f'== log, last {n} of {end}')
for i in range(n):
    w, a, b, c = struct.unpack_from('<IIQQ', d, o + 24 * i); print(f'{end - n + i:4} {NAMES[w] if w < len(NAMES) else w:12} {a:8x} {b:16x} {c:16x}')
o = size; trace, sample = struct.unpack_from('<II', d, o); o += 8
if trace:
    t = struct.unpack_from(f'<{trace // 4}I', d, o)
    print(f'== hardware: resets of this driver load {t[57]}, last one op {t[55]} step {t[56]}; first failure line {t[1]} got {t[2]:x} want {t[3]:x}')
if not sample or not running or not looked: print('no look at this job (it takes 1 s on the GPU)'); sys.exit()
s = d[o + trace:o + trace + sample]
if sample != SAMPLE: sys.exit(f'look of {sample} bytes: other layout')
w = struct.unpack(f'<{sample // 4}I', s)
print(f'== look after {w[2118]} ms: ring read {w[2119]:x} write {w[2120]:x}')
for b in (0, 1):
    a = 64 + b * 1027; print(f'IB{b + 1} at {w[a]:x}, {w[a + 1]} dwords, {w[2121 + b]} left, {w[2123 + b]} words copied from {w[a + 2]:x}')
if len(sys.argv) > 2:
    b = struct.pack('<5I', 28, fence, slot, token, count) + b''.join(struct.pack('<QI', *struct.unpack_from('<QI', d, struct.calcsize(HEAD) + 16 * i)) for i in range(IBS))
    open(sys.argv[2], 'wb').write(b + bytes((256 - IBS) * 12) + bytes(sample) + s) # late = this look: pm4.py reads the last one
    print(f'written {sys.argv[2]}: python3 -I collect/gpu/wddm/2026-12-24-wddm-a710/pm4.py {sys.argv[2]}')
