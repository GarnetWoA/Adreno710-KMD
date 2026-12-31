#!/bin/bash
# hw_a710.c against garnet-gmuboot v10 on one register model, then every register read corrupted once. Offline; needs build.sh first.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
O=$(mktemp -d /tmp/opencode/a710.XXXXXX)
trap 'rm -rf "$O"' EXIT
F=(clang -D_GNU_SOURCE -std=gnu11 -O1 -g -fshort-wchar -fms-extensions -DGG_HOST_TEST -w -I"$D" -I"$D/.." -I"$D/../out/a710" "-DFW=\"$D/../out/a710/garnetgpu.fw\"" "$D/hosttest.c")
# gmuboot reaches GPU registers and mapped memory through raw pointers: route them through the model.
cp "$D/../../garnet-gmuboot/"{gmufw,sqefw}.h "$O/"
sed -e 's/before=\*r;/before=GPU_RD(r);/g' -e 's/\*r=val;/GPU_WR(r,val);/' -e 's/after=\*r;/after=GPU_RD(r);/' "$D/../../garnet-gmuboot/gmuboot.c" >"$O/gmuboot.c"
[ "$(grep -o 'GPU_RD(r)\|GPU_WR(r' "$O/gmuboot.c" | wc -l)" = 4 ] || { echo "gmuboot.c shim did not apply"; exit 1; }
"${F[@]}" -I"$O" -DREFERENCE -o "$O/ref"
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -o "$O/new"
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DHW_MINIPORT -DGG_RESET "$D/../core.c" -o "$O/mini"
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DHW_MINIPORT -DGG_RESET -DGW_DISPLAY "$D/../core.c" -o "$O/full"
RECOVER=1 "$O/full" >"$O/full.txt" || { tail -n 5 "$O/full.txt"; exit 1; }
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DHW_MINIPORT -DGG_RESET -DGW_DISPLAY -DGW_FLIP_SWAP "$D/../core.c" -o "$O/swap"
RECOVER=1 "$O/swap" >"$O/swap.txt" || { tail -n 5 "$O/swap.txt"; exit 1; }
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DHW_MINIPORT -DGG_RESET -DGW_DISPLAY -DGW_FLIP_SWAP -DGW_DDR_VOTE "$D/../core.c" -o "$O/vote"
for e in VOTE=1 RECOVER=1 SECOND=ok SECOND=busy SECOND=stuck; do env $e "$O/vote" >"$O/vote.txt" 2>&1 || { tail -n 5 "$O/vote.txt"; echo "ddr-vote build failed ($e)"; exit 1; }; done
echo "ddr-vote: range, idle only, back to 2 at reset and stop, next image, GMU without an answer: PASS"
STOPS="ok test retire recover gxhalt cxhalt switch back gmu clock cx already open late raised live unborn"
for s in $STOPS; do STOP=$s "$O/vote" >"$O/vote.txt" 2>"$O/stop.err" || { tail -n 5 "$O/vote.txt" "$O/stop.err"; echo "hw_stop failed ($s)"; exit 1; }; done
echo "hw_stop: deaf GMU with an endless job; each step without effect; GX without clock, CX without clock: PASS"
STOP=ok "$O/vote" >/dev/null 2>"$O/stop.err"; s0=$(sed -n 's/^before stop //p' "$O/stop.err"); sm=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/stop.err")
for bit in 0 1 31; do for i in $(seq $((s0 + 1)) "$sm"); do r=0; STOP=ok "$O/vote" "$i" "$bit" >"$O/f" 2>&1 || r=$?; echo "$r $i $bit $(tail -n 1 "$O/f")"; done; done >"$O/stopflips"
echo "hw_stop, corrupted reads by exit code (0 PASS, 4 LOST, 6 BUSY):"; cut -d' ' -f1 "$O/stopflips" | sort | uniq -c
if grep -vE '^(0|4|6) ' "$O/stopflips" | head -20 | grep .; then echo "unexpected exit"; exit 1; fi
echo "display: park-only mappings and revocation PASS, also to the flip buffers"
"$O/ref" >"$O/ref.txt" 2>"$O/ref.err" || { tail -n 3 "$O/ref.txt" "$O/ref.err"; echo "reference failed"; exit 1; }
"$O/new" >"$O/new.txt" 2>"$O/new.err" || { tail -n 3 "$O/new.txt" "$O/new.err"; echo "new driver failed"; exit 1; }
cat "$O/new.err"
echo "writes: reference $(grep -c ^W "$O/ref.txt"), new $(grep -c ^W "$O/new.txt")"
# MAP lines differ on purpose: the new driver maps the GPU block once and no RSCC pages.
diff <(grep -v ^MAP "$O/ref.txt") <(grep -v ^MAP "$O/new.txt") && echo "register writes, HFI, CP packets and SMMU-visible memory identical"
for i in $(seq 1 14); do r=0; "$O/new" 0 0 "$i" >/dev/null 2>&1 || r=$?; echo "$r"; done >"$O/stops"
[ "$(tr "\n" " " <"$O/stops")" = "3 4 4 4 4 4 4 4 4 4 4 4 4 0 " ] || { echo "suspend during START: wrong exits $(xargs <"$O/stops")"; exit 1; }
echo "suspend before each stage: IDLE before the first write, LOST after"
"$O/mini" >"$O/mini.txt" 2>"$O/mini.err" || { cat "$O/mini.err"; grep FAILED "$O/mini.txt"; echo "miniport layer failed"; exit 1; }
tt() { sed -E 's/^(W 3dc[34]02[04]) .*/\1 TABLES/'; } # the miniport keeps its tables elsewhere
cmp <(grep ^W "$O/new.txt" | tt) <(grep ^W "$O/mini.txt" | tt | sed -E 's/^(W 3d0(2010|2a60|2000|20c0) )c/\10/; s/^W 3dc4000 00000127$/W 3dc4000 00000027/' | head -n "$(grep -c ^W "$O/new.txt")") || { echo "miniport bring-up differs"; exit 1; }
echo "miniport layer: same bring-up writes but the four window addresses, HUPCF and the place of the tables; roots, gate, containment PASS"
RECOVER=1 "$O/mini" >"$O/mreset.txt" 2>"$O/mreset.err" || { tail -n 3 "$O/mreset.txt" "$O/mreset.err"; echo "miniport recovery failed"; exit 1; }
echo "miniport recovery: hung, faulting and contained jobs, parked root, next job runs; a dead bus is LOST: PASS"
for v in mini full; do for s in ok busy stuck; do SECOND=$s "$O/$v" >"$O/second.txt" 2>"$O/second.err" || { tail -n 3 "$O/second.txt" "$O/second.err"; echo "second image ($v $s) failed"; exit 1; }; done; done
echo "second image: parked state recognised, damaged or older state refused, no register written, cold after a reset: PASS"
SECOND=ok "$O/mini" >/dev/null 2>"$O/second.err"
for bit in 0 9 31; do for i in $(seq "$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/new.err")" "$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/second.err")"); do r=0; SECOND=ok "$O/mini" "$i" "$bit" >"$O/f" 2>&1 || r=$?; echo "$r $i $bit $(tail -n 1 "$O/f")"; done; done >"$O/sflips"
echo "second image, corrupted reads by exit code (0 PASS, 4 refused, 6 BUSY):"; cut -d' ' -f1 "$O/sflips" | sort | uniq -c
if grep -vE '^(0|4|6) ' "$O/sflips" | head -20 | grep .; then echo "unexpected exit"; exit 1; fi
mn=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/new.err"); mm=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/mreset.err")
for bit in 0 9 31; do for i in $(seq "$mn" "$mm"); do r=0; RECOVER=1 "$O/mini" "$i" "$bit" >"$O/f" 2>&1 || r=$?; echo "$r $i $bit $(tail -n 1 "$O/f")"; done; done >"$O/mrflips"
echo "miniport recovery, corrupted reads after START by exit code (0 PASS, 4 LOST, 6 BUSY):"; cut -d' ' -f1 "$O/mrflips" | sort | uniq -c
if grep -vE '^(0|4|6) ' "$O/mrflips" | head -20 | grep .; then echo "unexpected exit"; exit 1; fi
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DGG_E3 -DGG_VA_START=0ull -o "$O/e3"
"$O/e3" >"$O/e3.txt" 2>"$O/e3.err" || { cat "$O/e3.err"; echo "E3 build failed"; exit 1; }
cmp <(grep ^W "$O/e3.txt" | tt) <(grep ^W "$O/mini.txt" | tt | sed 's/^W 3dc4000 00000127$/W 3dc4000 00000027/' | head -n "$(grep -c ^W "$O/e3.txt")") || { echo "E3 bring-up differs from the miniport"; exit 1; }
echo "E3 build: bring-up writes identical to the miniport but HUPCF, heap at 0, old window address unmapped"
"${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DGG_RESET -o "$O/reset"
"$O/reset" >"$O/reset.txt" 2>"$O/reset.err" || { tail -n 3 "$O/reset.txt" "$O/reset.err"; echo "reset build failed"; exit 1; }
cmp <(grep ^W "$O/new.txt") <(grep ^W "$O/reset.txt" | head -n "$(grep -c ^W "$O/new.txt")") || { echo "reset build: bring-up differs"; exit 1; }
for b in sqe fault; do BAD=$b "$O/reset" >"$O/f" 2>&1 || { tail -n 3 "$O/f"; echo "reset build: $b not caught"; exit 1; }; done; echo "reset build: SQE still running and a fault before the reset stop it"
rn=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/reset.err"); rs=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/new.err")
for bit in 0 9 31; do for i in $(seq "$rs" "$rn"); do r=0; "$O/reset" "$i" "$bit" >"$O/f" 2>&1 || r=$?; echo "$r $i $bit $(tail -n 1 "$O/f")"; done; done >"$O/rflips"
echo "reset build: same bring-up, all steps PASS; corrupted reads after START by exit code (0 PASS, 4 LOST):"; cut -d' ' -f1 "$O/rflips" | sort | uniq -c
if grep -vE '^(0|4) ' "$O/rflips"; then echo "unexpected exit"; exit 1; fi
# The clients on a model of the fixtures; every VA they use goes through core.c page tables.
X=$D/../../../collect/gpu/bringup/2026-12-23-gpu-m2
for f in stg mesa; do cp "$X/$f.bin" "$O/x\\$f.bin"; done
client() { # program, heap start, arguments
   local cc=(clang -std=gnu11 -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=all -I"$D/win" -I"$D/..")
   "${cc[@]}" -c "-DGG_VA_START=$2" "$D/../core.c" -o "$O/core.o" # the client keeps the default, its link address
   "${cc[@]}" "-DCLIENT=\"$D/../$1.c\"" "-DMOCK_VA=$2" "$D/mock.c" "$O/core.o" -o "$O/client"
   shift 2
   ASAN_OPTIONS=detect_leaks=0 "$O/client" "$O/x" "$@" >"$O/client.txt" 2>&1
}
for c in "gpu_m2 0x01200000ull 3" "gpu_m2 0ull 3" "gpu_m3 0x01200000ull reuse 3" "gpu_m3 0ull low 3"; do
   client $c && grep -q '^CLIENT PASS' "$O/client.txt" || { tail -n 5 "$O/client.txt"; echo "client $c failed"; exit 1; }
   echo "client $c: PASS"
done
if GMEM=1 client gpu_m3 0ull low 1; then echo "GMEM alias not seen"; exit 1; fi
grep -q 'CP_MEM_WRITE: .* expected' "$O/client.txt" || { tail -n 5 "$O/client.txt"; echo "GMEM alias: wrong failure"; exit 1; }
echo "client gpu_m3 low: GMEM alias caught"
stops() { local s; for s in $STOPS; do STOP=$s "$O/mut" >"$O/mut.txt" 2>&1 || return 1; done; }
mutant() { # name, sed expression
   mkdir -p "$O/m/hosttest"; sed "$2" "$D/../hw_a710.c" >"$O/m/hw_a710.c"; cp "$D/hosttest.c" "$O/m/hosttest/"
   cmp -s "$D/../hw_a710.c" "$O/m/hw_a710.c" && { echo "mutant '$1' did not apply"; exit 1; }
   "${F[@]:0:${#F[@]}-1}" "$O/m/hosttest/hosttest.c" -DHW_MINIPORT -DGG_RESET "${@:3}" "$D/../core.c" -o "$O/mut"
   "$O/mut" >"$O/mut.txt" 2>&1 && RECOVER=1 "$O/mut" >"$O/mut.txt" 2>&1 && SECOND=ok "$O/mut" >"$O/mut.txt" 2>&1 && SECOND=busy "$O/mut" >"$O/mut.txt" 2>&1 && SECOND=stuck "$O/mut" >"$O/mut.txt" 2>&1 && VOTE=1 "$O/mut" >"$O/mut.txt" 2>&1 && stops && { echo "mutant '$1' survived"; exit 1; }
   echo "mutant '$1' caught"
}
mutant 'no TLB flush after a root change' '/^static int root/,/^}/s/NEED(tlb_flush(CB4), 1);//'
mutant 'client tables left in the parked roots' 's/^         ((volatile uint64_t \*)(ctx_mem + slot \* 64))\[i\] = 0;/         ;/'
mutant 'late entry reaches a parked root' 's/^   if (retired)$/   if (0)/'
mutant 'stopped with a hung job' 's/^      r = hw_recover(c);.*/      ;/'
mutant 'mark without a finished job' 's/^   if (r != HW_OK) {/   if (0) {/'
mutant 'tables of the parked state not checked' 's/NEED(k->sum, keep_sum());//'
mutant 'memory of an earlier boot trusted' 's/^   NEED(rd(CB4, 0x20), .*//'
mutant 'parked without the park root' 's/if (!root(0) || !gate())/if (!gate())/'
mutant 'mark used twice' '/^enum hw_result hw_resume/,/^}/s/k->magic = 0;/;/'
mutant 'takes over without a reset' 's/ok = hw_reset(c, GG_RESET_IDLE);/ok = 1;/'
mutant 'taken over but still lost' '/^enum hw_result hw_resume/,/^}/s/lost = 0;/;/'
mutant 'failed takeover not lost' '/^enum hw_result hw_resume/,/^}/s/GIVE_UP();/lost = 0;/'
mutant 'hang of the wrong root' 's/walk_to(rd(CB4, 0x20)/walk_to(rd(CB4, 0x20) \& ~0xfffu/'
mutant 'late overwrites early' 's/hang_look(\&hang.late/hang_look(\&hang.early/' -DGW_DISPLAY
mutant 'capture frame copy' 's/!copying && j->ibs/j->ibs/' -DGW_DISPLAY
mutant 'truncate bad ROQ size' 's/s->thresholds >> 20/s->thresholds >> 20 \& 1023/' -DGW_DISPLAY
mutant 'first hang replaced' 's/if (!hang_saved)/if (1)/' -DGW_DISPLAY
vm() { mutant "vote: $1" "$2" -DGW_DISPLAY -DGW_DDR_VOTE; }
vm 'any index' 's/index < 2 || index > 5/0/'
vm 'sent during a job' '/^enum hw_result hw_ddr_vote/,/^}/s/if (!idle())/if (0)/'
vm 'reset keeps it' 's/if (hw_ddr.set != 2 \&\& (!gmu_well() || !ddr_go(2)))/if (0)/'
vm 'stop keeps it' 's/r = hw_ddr_vote(2);/;/'
vm 'changes the frequency' 's/index == HW_345 || hw_ddr.set >= 5 ? 2 : 0xff;/2;/'
vm '295 MHz not sent' 's/index == HW_295 ? 1 : //'
vm '295 MHz kept on the way back' 's/index == HW_345 || hw_ddr.set >= 5 ? 2/index == HW_345 || hw_ddr.set == 5 ? 2/'
vm '295 MHz mixed with a bus level' '/^static int ddr_go/,/^}/s/if ((index > 5) != .*/if (0)/'
vm 'any clock' 's/ \&\& index != HW_295 \&\& index != HW_345)/ \&\& index < HW_295)/'
vm 'clock before the bus' 's/ \&\& hw_ddr.set != 4 \&\& !ddr_send(4))/ \&\& hw_ddr.set == 5 \&\& !ddr_send(4))/'
vm 'stays at 500 MHz' 's/hw_ddr.set >= 5 ? 2 : 0xff;/hw_ddr.set > 5 ? 2 : 0xff;/'
vm 'any answer is an acknowledgement' 's/^   NEED(ack\[r\] >> 16 .*/   ;/'
vm 'clock: interrupted pair used' 's/if (width <= 38)/if (1)/'
vm 'clock: idle time counted' '/^static void meter_end/,/^}/s/^   meter.on = 0;/   ;/'
vm 'clock: counts at the normal level' 's/if (!hw_meter || hw_ddr.set <= 2 || /if (!hw_meter || /'
vm 'clock: samples of the level before' 's/^   RtlZeroMemory(&hw_clock.*/   ;/'
vm 'clock: tiny jobs' 's/< 1920 || /< 1 || /'
vm 'next image without a queue' 's/^   hfi_mem = (volatile uint32_t \*)(keep_mem.*/   ;/'
vm 'waiting message ignored' 's/mq\[10\] != mq\[11\] || //'
vm 'pending interrupt ignored' 's/ || rd(CM3, 0x648) \& 1) {/) {/'
vm 'sends after a failure' '/hw_ddr.line = trace.line;/,/}/s/hfi_mem = NULL;/;/'
vm 'reset at an unknown level' '/^enum hw_result hw_recover/,/^}/{/ddr_go(2)/{n;s/return lose();/trace.line = 0;/;}}'
vm 'refused above 2 is no loss' 's/return !hw_ddr_high();/return 1;/'
vm 'stop: GMU left running' 's/^      wr(CM3, 0x000, 1); .*/      ;/'
vm 'stop: hold not checked' 's/if (rd(CM3, 0x000) == 1)$/if (1)/;s/ \&\& rd(CM3, 0x000) == 1;/;/'
vm 'stop: GX touched beside a running GMU' 's/if (was \& HW_STOP_HELD \&\& gx_on())/if (gx_on())/'
vm 'stop: pages given back in reach of the GPU' 's/if (!off \&\& !contained)/if (0)/'
vm 'stop: stops Windows without need' 's/if (!off \&\& !contained)/if (!off)/'
vm 'contained without proof' 's/^   if (up \&\& !contained) .*/   if (0)/'
vm 'owner waits for the disk' 's/^   live = ok;/   ;/'
vm 'raised level waits for the job' 's/hw_ddr_high() ? 30 : 500/500/'
vm 'refused below 2 is a loss' 's/return !hw_ddr_high();/return hw_ddr.set == 2;/'
vm 'no answer below 2 is a loss' 's/return ok || harmless;/return ok;/'
vm 'no answer above 2 is no loss' 's/const int harmless = .*/const int harmless = 1;/'
vm 'raise without an answer taken for harmless' 's/const int harmless = .*/const int harmless = !hw_ddr_high();/'
vm 'clock measured without being asked' 's/if (!hw_meter || /if (/'
vm 'half a hang saved' 's/if (!(seq \& 1))/if (1)/'
vm 'next hang forgotten' 's/^      if (hang_seq == seq)/      hang_unsaved = 0; if (1)/;s/^      hang_saved = 1;/      hang_saved = 1; hang_unsaved = 0;/'
vm 'reset without an end' 's/^#define LATE() (recover.*/#define LATE() 0/'
vm 'reset end kept' 's/^   recover_until = 0;/   ;/'
vm 'stop: CM3 without a clock' 's/^   if (was \& HW_STOP_CX) {/   if (1) {/'
vm 'stop: GX registers without a clock' 's/if (was \& HW_STOP_HELD \&\& gx_on())/if (was \& HW_STOP_HELD)/;s/if (was \& HW_STOP_CLOCKED \&\& gx_on())/if (was \& HW_STOP_CLOCKED)/'
vm 'test job not proven to run' 's/return \*scratch(TEST_AT) == 1 \&\& hw_gate() == HW_BUSY;/return 1;/'
vm 'test job ends' '/^int hw_hang/,/^}/s/0x70bc8006, 0x13,/0x70108006, 0x13,/'
vm 'test job on top of another' '/^int hw_hang/,/^}/s/hw_park() != HW_OK || //'
vm 'stop: no GX halt' '/^int hw_stop/,/^}/s/wr(GPU, 0x058, 1);/;/'
vm 'stop: no CX halt' 's/wr(GPU, 0xf114, 2);/;/'
vm 'stop: power left on' 's/^      wr(GPUCC, 0x05c, .*/      ;/'
vm 'stop: no clamp' 's/^      wr(GPUCC, 0x504, .*/      ;/'
vm 'stop: off believed at once' 's/i < 100; i++) { \/\* it must stay off/i < 1; i++) { \/\* /'
vm 'stop: tried twice' 's/^   if (stop_begun) .*/   if (0)/'
vm 'stop: GPU not lost' '/^int hw_stop/,/^}/s/lost = 1;/;/'
vm 'stop: not after a failed retire' 's/^#define GIVE_UP() (.*/#define GIVE_UP() hw_contain()/'
vm 'failed vote is no loss' 's/return ddr_go(index) \&\& !lost ? HW_OK : lose();/ddr_go(index); return HW_OK;/'
mutant 'busy ignored' 's/^      return HW_BUSY;/      ;/'
mutant 'loss not latched' '/^static enum hw_result lose/,/^}/s/lost = 1;//'
mutant 'slot 0 writable' 's/if (!up || !slot || slot/if (!up || slot/'
mutant 'window only in the park root' 's/i < HW_SLOTS; i++/i < 1; i++/'
mutant 'fault taken for a slow job' 's/^      return check(__LINE__, fsr, 0x200);/      return 1;/'
mutant 'last fault of a job not tolerated' 's/return user_fault() && gate()/return gate()/'
mutant 'later accesses dropped after a fault' 's/0x127u/0x27u/'
mutant 'window fault tolerated' 's/ || !allowed//'
mutant 'client fault not cleared' 's/^   wr(CB4, 0x58, fsr | 1u << 31);/   ;/'
mutant 'MULTI left behind' 's/fsr | 1u << 31/fsr/'
mutant 'client root kept after a reset' 's/ || !root(0))/)/'
mutant 'recovered GPU stays lost' '/^enum hw_result hw_recover/,/^}/s/lost = 0;//'
mutant 'fault of the dropped job stops the reset' 's/if (!cb4_fault(1) || !no_faults()/if (!no_faults()/'
mutant 'wild address of the dropped job stops the reset' 's/if (!cb4_fault(1)/if (!cb4_fault(0)/'
mutant 'SQE writable by clients' 's/| PTE_SQE;/| GG_PTE_ATTR;/'
mutant 'ring open to clients' 's/| PTE_RING;/| GG_PTE_ATTR;/'
mutant 'ring readable by clients' 's/0x483ull/0x4c3ull/'
mutant 'scratch open to clients' 's/| PTE_SCRATCH;/| GG_PTE_ATTR;/'
mutant 'scratch not writable by the CP' 's/0x403ull/0x483ull/'
for p in 0 1 2; do # the bisect builds of the live test
   "${F[@]}" -fsanitize=undefined -fno-sanitize-recover=all -DGG_PRIV=$p -o "$O/p$p" && "$O/p$p" >"$O/p.txt" 2>"$O/p.err" || { tail -n 3 "$O/p.txt" "$O/p.err"; echo "GG_PRIV=$p failed"; exit 1; }
   cmp "$O/new.txt" "$O/p.txt" || { echo "GG_PRIV=$p differs in more than permissions"; exit 1; }
done
echo "GG_PRIV 0, 1, 2: same registers, packets and memory; only the permissions differ"
n=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/new.err")
export O
flip() { r=0; "$O/new" "$1" "$2" >"$O/f.$1.$2" 2>"$O/e.$1.$2" || r=$?; echo "$r $1 $2 $(grep -o 'line.*' "$O/e.$1.$2" | head -1)"; rm -f "$O/f.$1.$2" "$O/e.$1.$2"; }
export -f flip
for bit in 0 9 31; do seq 1 "$n" | xargs -P 16 -I{} bash -c "flip {} $bit"; done >"$O/flips"
echo "corrupted reads by exit code (0 READY, 3 IDLE, 4 LOST):"; cut -d' ' -f1 "$O/flips" | sort | uniq -c
if grep -vE '^(0|3|4) ' "$O/flips"; then echo "unexpected exit"; exit 1; fi
m=$(sed -n 's/^reads \([0-9]*\) .*/\1/p' "$O/mini.err")
for bit in 0 9 31; do for i in $(seq "$n" "$m"); do r=0; "$O/mini" "$i" "$bit" >"$O/f" 2>&1 || r=$?; echo "$r $i $bit $(grep FAILED "$O/f")"; done; done >"$O/mflips"
echo "miniport, corrupted reads after START by exit code (0 PASS, 4 LOST, 6 BUSY):"; cut -d' ' -f1 "$O/mflips" | sort | uniq -c
if grep -vE '^(0|4|6) ' "$O/mflips"; then echo "unexpected exit"; exit 1; fi
echo "tolerated:"; grep '^0 ' "$O/flips" | sort -k3n -k2n | awk '{printf "%s/%s ", $2, $3} END {print ""}'
