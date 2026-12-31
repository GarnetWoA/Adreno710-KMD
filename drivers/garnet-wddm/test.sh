#!/bin/bash
# Host tests of the portable parts, then the same tests against broken copies. Offline.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
O=$(mktemp -d "${TMPDIR:-/tmp/opencode}"/gwtest.XXXXXX)
trap 'rm -rf "$O"' EXIT
unset BASE # a PASS is cached: always with the mutants
source "$D/par.sh"
key0=$(cd "$D/../.." && . "$D/testkey.sh" && echo "$key")
# Fast failures first: the packaged log reader on a full log, then every variant of kmd.c without mutants.
pwsh -NoProfile -File "$D/test_log.ps1"
pwsh -NoProfile -File "$D/phone/test-clock.ps1"
BASE=1 bash "$D/test_kmd.sh" >"$O/base.txt" 2>&1 || { tail -5 "$O/base.txt"; echo "kmd.c baseline failed"; exit 1; }
CC=(clang -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all)
run() { "${CC[@]}" -I"$D" "$@" "$D/../garnet-gpu/core.c" -o "$O/t" && "$O/t"; }
mutant() { par mutant1 "$@"; }
mutant1() { # name, file, test, sed expression
   sed "$4" "$D/$2" >"$O/$2"
   cmp -s "$D/$2" "$O/$2" && { echo "mutant '$1' did not apply"; exit 1; }
   sed -i "s,\"../garnet-gpu/,\"$D/../garnet-gpu/," "$O/$2"
   "${CC[@]}" -Wno-error -w -I"$D" "$O/$2" "$D/$3" "${@:5}" "$D/../garnet-gpu/core.c" -o "$O/m" || { echo "mutant '$1' does not build"; exit 1; }
   if (ulimit -v unlimited; timeout 20 "$O/m" >"$O/out" 2>&1); then echo "mutant '$1' survived"; exit 1; fi
   echo "mutant '$1' caught: $(grep -m1 -oE 'test_[a-z]+\.c:[0-9]+: .*' "$O/out" | cut -c1-110)"
}
python3 -I "$D/test_colour.py" "$D/colour_words.h"
sed 's/0x00001310/0x00001400/' "$D/colour_words.h" >"$O/bad.h"
if python3 -I "$D/test_colour.py" "$O/bad.h" >"$O/out" 2>&1; then echo 'wrong shader stride survived'; exit 1; fi
grep -q AssertionError "$O/out"
echo "mutant 'wrong shader stride' caught"
# Lower desktop sizes (GW_SCALED): the shader words against the code of the CPU copy.
nommu=(-Wl,--defsym=mmu_copy=0,--defsym=mmu_fill=0) # display.c only calls them for blits
lib=(clang -std=c11 -O1 -w -shared -fPIC -DGW_SCALED "-I$D" "${nommu[@]}")
"${lib[@]}" "$D/display.c" -o "$O/display.so"
python3 -I "$D/test_colour.py" "$D/colour_words.h" "$O/display.so"
w() { par w1 "$@"; }
w1() { # name, sed expression on scaled_words.h
   sed "$2" "$D/scaled_words.h" >"$O/bad.h"
   cmp -s "$D/scaled_words.h" "$O/bad.h" && { echo "mutant '$1' did not apply"; exit 1; }
   if python3 -I "$D/test_colour.py" "$D/colour_words.h" "$P/display.so" "$O/bad.h" >"$O/out" 2>&1; then echo "mutant '$1' survived"; exit 1; fi
   grep -q AssertionError "$O/out" || { echo "mutant '$1' not caught cleanly"; exit 1; }
   echo "mutant '$1' caught"
}
w 'shader rounding' 's/0x00800080, 0x204cc015/0x00000000, 0x204cc015/'
w 'shader reads the next row' 's/{12, 28, 40, 14, 30, 48, 50}/{12, 28, 48, 14, 30, 40, 50}/'
w 'delay slots missing' 's/0x00000000, 0x00000500/0x00000000, 0x00000000/'
w 'load not awaited' 's/0x56f0001e/0x46f0001e/'
w 'early end misplaced' 's/SCALED_STOP 226/SCALED_STOP 224/'
CC+=(-DGW_DISPLAY)
run "$D/exec.c" "$D/test_exec.c"
run "$D/copy.c" "$D/test_copy.c" "$D/exec.c"
c() { mutant "$1" copy.c test_copy.c "$2" "$D/exec.c"; }
c 'colour upload skipped' 's/if (colour) hw_colour/if (0) hw_colour/'
c 'wrong pitch units' 's/dp >> 6/dp >> 5/'
c 'missing interleaved rows' 's/k < passes/k + 1 < passes/'
c 'release before idle' 's/ == HW_BUSY \&\& more/ == HW_BUSY \&\& 0/'
c 'late thread resets the GPU' 's/while ((r = hw_gate()) == HW_BUSY \&\& more)/while (more \&\& (r = hw_gate()) == HW_BUSY)/'
c 'no fallback on bad pitch' 's/fb->pitch & 15/0/'
c 'copy reports a fence' 's/return done;/x->last_completed++; return done;/'
c 'start during reset' 's/!x->resetting/1/'
c 'stale UCHE' 's/0x33/0x31/'
c 'faulted copy counted' 's/ && faults == hw_fault.count//'
c 'release after failed recovery' 's/return idle ? 0 : -1;/return 0;/'
e() { mutant "$1" exec.c test_exec.c "$2"; }
e 'completed replay executed' 's/e.ticket.replay &&/0 \&\&/'
e 'queued job treated as done' 's/e.ticket.value <= \*e.ticket.completed/1/'
e 'completion truncated' 's/ = t->value;/ = (uint32_t)t->value;/'
e 'freed context retained' 's/t->completed = 0;/;/'
e 'start while a reset begins' 's/while (!x->lost \&\& !x->resetting/while (!x->lost/'
e 'abandon ignored' 's/r == HW_BUSY \&\& !abandon/r == HW_BUSY/'
e 'abandon hits another job' 's/ \&\& x->head == head)/)/'
e 'abandon outlives its job' 's/^   x->running = x->abandon = 0;/   x->running = 0;/'
e 'abandon outlives the reset' 's/^      x->running = x->abandon = 0;/      x->running = 0;/'
e 'copy not cancellable' 's/int pending = x->copy;/int pending = 0;/'
e 'repeat early look' 's/!j->looked && //'
e 'look at short jobs' 's/>= 10000000/>= 1/'
e 'preempt hides hang' 's/int take = /int take = !x->preempts \&\& /'
e 'report before park' 's/ && hw_park() == HW_OK;$/;/'
e 'marker alone completes' 's/r == HW_BUSY \&\& !abandon/r == HW_BUSY \&\& !abandon \&\& hw_marker() != x->token/'
e 'late marker is a loss' 's/ && ++x->idle_polls < EX_MARKER_POLLS/ \&\& 0/'
e 'token 0 published' 's/if (!++x->token)/if (++x->token, 0)/'
e 'rejected entry notified' 's/e->kind != EX_REJECTED && //'
e 'preemption keeps the queue' 's/x->head = x->preempt\[i\].tail;/;/'
e 'preemption drops later work' 's/\.tail = x->tail;/.tail = x->tail + 1;/'
e 'preemption passes removed work' 's/x->last_completed))$/x->last_accepted))/'
e 'success without acknowledgement' 's/int acked = ex_acked(x);/int acked = 1;/'
e 'no reset of a hung GPU' 's/ok = hw_recover(x->hw) == HW_OK;/;/'
e 'reset GPU stays lost' 's/^      x->lost = 0;/      ;/'
e 'fence accepted after a loss forgotten' 's/^   x->last_accepted = fence;/   if (!x->lost) x->last_accepted = fence;/'
e 'success with a missing marker' 's/ && (!x->running || hw_marker() == x->token)//'
e 'no containment' 's/hw_contain();/;/'
e 'work during reset' 's/if (x->resetting || x->lost) {/if (x->lost) {/'
e 'restart after a loss' '/^void ex_restart/,/^}/s/if (!x->lost)/x->lost = 0;/'
e 'FIFO overflow ignored' 's/x->tail - x->head == EX_FIFO/0/'
e 'notify failure ignored' 's/^      lose(x);\r\{0,1\}$/      ;/'
e 'IB address low' 's/(uint32_t)ibs\[i\].iova;/(uint32_t)ibs[i].iova + 4;/'
e 'IB address high' 's/ibs\[i\].iova >> 32/0/'
e 'IB size in bytes' 's/= ibs\[i\].dwords;/= ibs[i].dwords * 4;/'
e 'IBs of entry 0' 's/start(x, &e, x->ibs\[[^]]*\])/start(x, \&e, x->ibs[0])/'
e 'preemption overflow' 's/if (x->preempts == EX_PREEMPTS)/if (0)/'
e 'pages released during a reset' 's/ && !x->lost && (!slot/ \&\& !x->lost \&\& !x->resetting \&\& (!slot/'
e 'lost job keeps its pages' 's/^         hw_contain(); .*/         ;/'
e 'busy after a loss' 's/x->running && !x->lost && (/x->running \&\& (/'
e 'old acknowledgement' 's/^   x->acked = 0;/   ;/'
e 'poll limit shared by jobs' 's/^   x->idle_polls = 0;/   ;/'
run "$D/exec.c" "$D/test_exec.c" -DGW_DDR_VOTE
ev() { mutant "$1" exec.c test_exec.c "$2" -DGW_DDR_VOTE; }
ev 'reset without acknowledgement touches the GPU' 's/^   if (!acked) .*/   if (0)/'
ev 'vote during a job' '/^enum ex_next ex_step/,/^}/s/^   if (x->running) {/   if (x->vote) { hw_ddr_vote(x->vote); x->vote = 0; }\n   if (x->running) {/'
ev 'vote under the lock' '/^   uint32_t index = .*next_vote/,/x->os->lock();/{s/x->os->unlock();/;/;s/x->os->lock();/;/;}'
ev 'vote repeated' '/^static uint32_t next_vote/,/^}/s/^   x->vote = 0;/   ;/'
ev 'vote during a reset' 's/x->acked = 1;/{ x->acked = 1; if (x->vote) hw_ddr_vote(x->vote); }/'
ev 'auto: never slower' 's/return slow ? HW_345 : HW_295;/return slow ? HW_345 : 0;/'
ev 'auto: never faster' 's/return slow ? HW_345 : HW_295;/return slow ? 0 : HW_295;/'
ev 'auto: down at once' 's/slow ? g->hz \/ 5 : g->hz)/slow ? g->hz \/ 5 : 0)/'
ev 'auto: up at once' 's/slow ? g->hz \/ 5 : g->hz)/slow ? 0 : g->hz)/'
ev 'auto: steady load swings' 's/load < 20/load < 45/'
ev 'auto: a pause adds up' 's/ ? g->held + window : 0;/ ? g->held + window : g->held;/'
ev 'auto: a change is not a fresh start' '/^static uint32_t next_vote/,/^}/s/^   g->held = 0;/   ;/'
ev 'auto: idle time delays the rise' '/^static uint32_t next_vote/,/^}/s/^   g->at = now;/   ;/'
ev 'auto: busy time never forgotten' '/^static uint32_t next_vote/,/^}/s/^   g->busy = 0;/   ;/'
ev 'auto: jobs not counted' '/^static int start/,/^}/s/ex_began(x);/;/'
ev 'auto: end of jobs not counted' '/^enum ex_next ex_step/,/^}/s/ex_ended(x);/;/'
ev 'auto: goes on after another vote' 's/.on = index == EX_AUTO/.on = g->on || index == EX_AUTO/'
ev 'auto: goes on after a recovery' 's/^   if (g->on \&\& hw_ddr.set != HW_295 \&\& .*/   if (0)/'
ev 'auto: tried again after a recovery' 's/^      g->on = g->wanted = 0;/      g->on = 0;/'
ev 'auto: on again after a reset' 's/^   x->gov.wanted = 0;/   ;/'
ev 'auto: goes on without the GMU' 's/^      if (hw_ddr.result != HW_DDR_ACK) .*/      if (0)/'
ev 'auto: does not start by itself' 's/if (!index \&\& g->wanted/if (0 \&\& g->wanted/'
ev 'auto: ends a trial' 's/ \&\& g->wanted \&\& !g->on \&\& hw_ddr.set == 2)/ \&\& g->wanted \&\& !g->on)/'
ev 'auto: forgotten after a trial' 's/{.wanted = g->wanted, /{/'
ev 'auto: waiting start dropped' 's/if (x->vote > 2 \&\& x->vote <= 5)/if (x->vote != 2)/'
ev 'auto: every vote' 's/.on = index == EX_AUTO/.on = 1/'
ev 'job after a failed vote' 's|if (voted != HW_OK)|if (0)|'
ev 'no stop after a failed vote' 's/^      if (voted != HW_OK) {.*/      if (0) {/'
ev 'raise from before a reset' 's/seen == x->votes_over ? index : 2/index/'
ev 'every raise refused' 's/seen == x->votes_over ? index : 2/2/'
ev 'reset not counted' 's/^   x->votes_over++;/   ;/'
ev 'normal state cut' 's/x->stop = hw_ddr_high();/x->stop = hw_ddr.set != 2;/'
ev 'cut asked for after the reset' 's/x->stop = hw_ddr_high();/x->stop = 1;/'
ev 'recovered GPU cut' 's/if (!hw_ddr_high()) .*/if (0)/'
ev 'cut dropped at an unproven level' 's/if (!hw_ddr_high()) .*/if (1)/'
ev 'waiting raise survives a reset' '/^void ex_vote_over/,/^}/s/x->vote = 2;/;/'
ev 'emergency during a reset' 's/else if (x->stop) {/if (x->stop) {/'
ev 'emergency repeated' 's/^      x->stop = 0;/      ;/'
ev 'job goes on after the stop' '/^      hw_stop(0);/,/lose(x);/s/lose(x);/;/'
ev 'no stop after a failed reset' '/^int ex_reset_finish/,/^}/s/hw_stop(0);/;/'
run "$D/copy.c" "$D/test_copy.c" "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_DDR_VOTE
mutant 'copies are no load' copy.c test_copy.c 's/ex_began(x);/;/' "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_DDR_VOTE
mutant 'end of a copy not counted' copy.c test_copy.c 's/ex_ended(x);/;/' "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_DDR_VOTE
mutant 'no stop after a dead copy' copy.c test_copy.c 's/hw_stop(0);/;/' "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_DDR_VOTE
run "$D/copy.c" "$D/test_copy.c" "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_SCALED
cs() { mutant "$1" copy.c test_copy.c "$2" "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_SCALED; }
cs 'whole panel mapped for a small source' 's/src = (uint64_t)pitch \* scale->height;/;/'
cs 'literal not patched' 's/i < sizeof(values)/i + 1 < sizeof(values)/'
cs 'tables read without a transform' 's/if (!s->colour)/if (0)/'
cs 'early end stays' 's/^   memcpy(scaled_live, scaled_code, .*/   if (!scaled_live[1]) memcpy(scaled_live, scaled_code, sizeof(scaled_code));/'
cs 'native dispatch for the long shader' 's/if (scale) dispatch=scaled_dispatch;/;/'
cs 'scale of another pitch' 's/ || pitch != scale->pitch//'
swap=("$D/copy.c" "$D/test_copy.c" "$D/exec.c" "$D/display.c" "${nommu[@]}" -DGW_SCALED -DGW_FLIP_SWAP)
run "${swap[@]}"
mutant 'copy to any address' copy.c test_copy.c 's/ || HW_FB_BAD(pa)//' "${swap[@]:2}"
run "${swap[@]}" -DGW_RAM_SCAN
mutant 'flip buffers refused' copy.c test_copy.c 's/HW_FB_BAD(pa)/pa != 0xb8000000/' "${swap[@]:2}"
run "$D/mmu.c" "$D/test_mmu.c"
t() { mutant "$1" mmu.c test_mmu.c "$2"; }
t 'live entry changed without waiting' 's/^            m->wait(p ? p->slot : 0);/            ;/'
t 'unknown owner waits for nobody' 's/m->wait(p ? p->slot : 0)/if (p) m->wait(p->slot)/'
t 'undeclared flags accepted' 's/(e->flags & ~PTE_COHERENT) != 1 || //'
t 'snooping lost' 's/ : e->flags & PTE_COHERENT ? LEAF_RW | COHERENT//'
t 'address above 36 bits' 's/ || e->page >> PAGE_BITS//'
t 'range not checked' 's/count > entries - start/start + count > entries/'
t 'live root not mirrored' 's/hw_root_entry(s, start + i, root->tables\[start + i\]);/;/'
t 'old root still mirrored' 's/m->processes\[s\].root == table_pa/m->processes[s].slot/'
t 'slot not cleared at death' '/^void mmu_destroy/,/^}/s/hw_root_entry(p->slot, i, 0);/;/'
t 'fill restarts each pass' 's/uint64_t to = va + (uint64_t)\*done \* 4/uint64_t to = va/'
t 'only leaves wait' 's/if (!initial)/if (!initial \&\& level == MMU_LEAF)/'
t 'root change without waiting' '/^int mmu_set_root/,/^}/s/m->wait(p->slot);/;/'
t 'cache clean too small' 's/(table + start), count \* 8/(table + start), count/'
t 'owner not recorded' '/^int mmu_set_root/,/^}/s/root->owner = p;/;/'
t 'replaced roots never reused' 's/      empty = replaced;/      ;/'
t 'every other root dropped' 's/m->roots\[i\].pa == p->root && //'
t 'change before the wait' 's/^   uint32_t entries = level/   if (level <= MMU_ROOT \&\& table \&\& start < 512 \&\& !initial) table[start] = table[start] \& ~1ull;\n   uint32_t entries = level/'
run "$D/display.c" "$D/test_display.c" "$D/mmu.c"
d() { mutant "$1" display.c test_display.c "$2" "$D/mmu.c"; }
d 'complete before the copy' 's/^   int ok = 1;/   int ok = 1; d->shown = i.address; d->done = flip; d->os->vsync();/'
d 'reports the newest request' 's/\*address = d->shown;/*address = d->want.address;/'
d 'same address completes early' 's/ && !(d->wanted != d->done.*);/;/'
d 'VSync lost although it has an ID' 's/ \&\& !d->want.present \&\& / \&\& /'
d 'flip during the copy lost' 's/d->done = flip;/d->done = d->wanted;/'
d 'oldest flip wins' '/^void dp_flip/,/^}/s/d->want = \*i;/if (d->wanted == d->done) d->want = *i;/'
d 'failed flip never completes' 's/^   if (flip != d->done \&\& /   if (ok \&\& flip != d->done \&\& /'
d 'failed copy not tried again' '/^      d->failed++;/,/^   }/s/d->dirty = 1;/;/'
d 'drawing not shown' '/^void dp_damage/,/^}/s/d->dirty = 1;/;/'
d 'drawing during the copy lost' 's/^      d->age = 0;/      d->age = 0; d->dirty = 0;/'
d 'no copy without a report' 's/ || ++d->age >= DP_HZ//'
d 'copy at every tick' 's/(d->dirty || ++d->age >= DP_HZ)/1/'
d 'unmapped image kept' '/^void dp_forget/,/^}/s/d->have = 0;/;/'
d 'any unmap forgets the image' '/^void dp_forget/,/^}/s/^   if (.*)$/   if (address + bytes + size)/'
d 'unmap during a tick unseen' '/^void dp_forget/,/^}/s/d->epoch++;/;/'
d 'epoch not compared' 's/ && i->epoch == d->epoch//'
d 'destroyed image kept' '/^void dp_drop/,/^}/s/d->have = 0;/;/'
d 'any destroy forgets the image' '/^void dp_drop/,/^}/s/if (!stamp || d->want.stamp == stamp)/if (1)/'
d 'unbound flip lost to any destroy' '/^void dp_drop/,/^}/s/if (!stamp || /if (!stamp || !d->want.stamp || /'
d 'image survives a disconnect' '/^void dp_drop/,/^}/s/if (!stamp || /if (/'
d 'queued copy after power off' 's/d->running \&\& d->active \&\& d->visible/d->running \&\& d->visible/'
d 'image lost at power off' '/^void dp_active/,/^}/s/d->active = on;/d->active = on; if (!on) d->have = 0;/'
d 'image survives the stop' '/^void dp_run/,/^}/s/d->have = 0;/;/'
d 'older mapping bound to a newer flip' 's/ && d->want.address == address) {/) {/'
d 'copy while held' 's/ \&\& !d->held \&\& (d->dirty/ \&\& (d->dirty/'
d 'queued copy while held' 's/ \&\& !d->held \&\& i->epoch/ \&\& i->epoch/'
d 'flip completes while held' 's/flip != d->done \&\& !d->held/flip != d->done/'
d 'not drawn again after the hold' '/^void dp_hold/,/^}/s/d->dirty = 1;/;/'
d 'copies without a path' 's/on = d->visible && d->active/on = d->visible/'
d 'black before the first commit' 's/int black = d->taken && /int black = /'
d 'copy after stop' 's/^   if (!run)/   if (0)/'
d 'told after stop' 's/int tell = d->running && /int tell = /'
d 'hidden flip shown' 's/on = d->visible && d->active/on = d->active/'
d 'not black when hidden' 's/^      d->os->black();/      ;/'
d 'stamp not compared' 's/if (table\[at + i\].stamp != stamp)/if (!table[at + i].pfn)/'
d 'stamp 0 accepted' 's/if (!stamp || /if (/'
d 'primary pitch not canonical' 's/ && s->pitch == dp_pitch(s->width)//'
d 'primary of another size' 's/ && s->width == screen->width//'
d 'primary too big to map' 's/ && (uint64_t)s->pitch \* s->height <= DP_MAX_PRIMARY//'
d 'primary past its end' 's/(uint64_t)s->pitch \* s->height <= s->bytes && //'
d 'framebuffer pitch' 's/ && pitch >= width \* 4//'
d 'map past the aperture' '/^int dp_map/,/^}/s/ || count > pages - at//'
d 'pages past the aperture' '/^int dp_pages/,/^}/s/ || count > pages - at//'
d 'row wider than the screen' 's/least(fb->width, i->width) \* 4/i->width * 4/'
d 'more rows than the screen' 's/rows = least(fb->height, i->height)/rows = i->height/'
d 'source end ignored' 's/ && (uint64_t)y \* i->pitch + row <= i->bytes//'
d 'stop screen wider' 's/least(w, fb->width - x)/w/'
d 'stop screen taller' 's/h = least(h, fb->height - y);/;/'
d 'blit starts each buffer again' 's/uint32_t row = \*done \/ r->w, pass = \*done % r->w;/uint32_t row = 0, pass = 0;/'
d 'blit source pitch' 's/(uint64_t)row \* r->src_pitch/(uint64_t)row * r->dst_pitch/'
run "$D/display.c" "$D/test_display.c" "$D/mmu.c" -DGW_SCALED
ds() { mutant "$1" display.c test_display.c "$2" "$D/mmu.c" -DGW_SCALED; }
ds 'mode larger than the panel' 's/ || sizes\[i - 1\]\[0\] >= \*w || .*)$/)/'
ds 'widths and heights mixed' 's/if (s->width == w \&\& s->height == h)/if (s->width == w || s->height == h)/'
ds 'read past the last row' 's/s->last\[k\] = from\[k\] - 2;/s->last[k] = from[k] - 1;/'
ds 'not centred' 's/s->start\[k\] = .*;/s->start[k] = 0;/'
ds 'before the first pixel' 's/at < 0 ? 0 : (uint32_t)at/(uint32_t)at/'
ds 'mix darkens' 's/0x800080) >> 8/0) >> 8/'
ds 'odd channels not mixed' 's/uint32_t odd = .*/uint32_t odd = a \& 0xff00ff00;/'
ds 'weights swapped' 's/wy), wx);/wx), wy);/'
run "$D/test_flip.c" -Wno-unused-function # refresh.h brings more than flip.h needs
fl() { par fl1 "$@"; }
fl1() { # name, sed expression, flip.h or flip_plan.h
   local h=${3:-flip.h} t=test_flip.c; [ $h = flip.h ] || t=test_flip_plan.c
   cp "$D/flip.h" "$O/"; sed "$2" "$D/$h" >"$O/$h"
   cmp -s "$D/$h" "$O/$h" && { echo "mutant '$1' did not apply"; exit 1; }
   cp "$D/$t" "$O/"
   "${CC[@]}" -w -I"$D" "$O/$t" -o "$O/m" || { echo "mutant '$1' does not build"; exit 1; }
   if (ulimit -c 0 -v unlimited; timeout 20 "$O/m" >"$O/out" 2>&1); then echo "mutant '$1' survived"; exit 1; fi
   echo "mutant '$1' caught: $(grep -m1 -oE 'test_flip(_plan)?\.c:[0-9]+.*' "$O/out" | cut -c1-110)"
}
run "$D/test_flip_plan.c" -Wno-unused-function
fl 'read without a clock check' 's/if (!io->gates()) return FL_GATES;/;/'
fl 'other pipe accepted' 's/0x0fc,0x00010000,1/0x0fc,0x00010000,0/'
fl 'other stride accepted' 's/0x00001310,1/0x00001310,0/'
fl 'pending flush accepted' 's/0x018,0,1/0x018,0,0/'
fl 'moving register accepted' 's/result=FL_MOVING/result=FL_OK/'
p() { fl "$1" "$2" flip_plan.h; }
p 'done by the frame counter' 's/if (!(i->read(RF_CTL+0x18)&FP_CTL_VIG0)) {/if (frames) {/'
p 'old address not noticed' 's/if (i->read(FL_VIG0+0xa4)!=f->next)/if (0)/'
p 'second flip over a pending one' 's/f->lost || f->pending || !f->io->gates() || f->io->read(RF_CTL+0x18)/f->lost/'
p 'waits for ever' 's/if (frames>FP_WAIT)/if (0)/'
p 'UEFI picture given away' 's/w->address>=FP_BASE+FP_HOME/w->address>=FP_BASE/'
p 'past the reservation' 's/ && end<=(uint64_t)FP_BASE+FP_SIZE//'
p 'night light lost' 's/!w->colour && //'
p 'home keeps the stride' 's/fp_put(f,FP_BASE,FP_STRIDE)/fp_put(f,FP_BASE,5120)/'
p 'direct again after a loss' 's/f->lost|=lost | !ok;/f->lost|=!ok;/'
run "$D/test_refresh.c"
rf() { par rf1 "$@"; }
rf1() { # name, sed expression on refresh.h
   sed "$2" "$D/refresh.h" >"$O/refresh.h"
   cmp -s "$D/refresh.h" "$O/refresh.h" && { echo "mutant '$1' did not apply"; exit 1; }
   cp "$D/test_refresh.c" "$D/refresh_fake.h" "$O/"
   "${CC[@]}" -w "$O/test_refresh.c" -o "$O/m" || { echo "mutant '$1' does not build"; exit 1; }
   if (ulimit -c 0 -v unlimited; timeout 20 "$O/m" >"$O/out" 2>&1); then echo "mutant '$1' survived"; exit 1; fi
   echo "mutant '$1' caught: $(grep -m1 -oE '(test_refresh\.c|refresh_fake\.h):[0-9]+.*' "$O/out" | cut -c1-110)"
}
rf 'stale video completion' 's/if (!rf_video(r))/if (0)/'
rf 'wrong gamma byte' 's/(m<<8)/((m\&1)<<8)/'
rf 'DSI total not written' 's/!i->write(RF_DSI+0x2c,total)/0/'
rf 'no CTL flush' 's/ || !i->write(RF_CTL+0x18,0x80000000)) return 0;/) return 0;/'
rf 'firmware fetch lost' 's/: r->fetch,0,0/: 0x2eb619,0,0/'
rf 'DMA_CTRL not restored' 's/ \&\& i->write(RF_DSI+0x3c,0x14000000);/;/'
rf 'error bit left set' 's/r->mask|0x1000001/r->mask|1/'
rf 'no return to 60' 's/ || !rf_apply(r,0)) r->dead=1;/) r->dead=1;/'
rf 'higher modes stay after a fault' 's/^   r->disabled=1;/   ;/'
rf 'rate not verified' 's/if (last \&\& (next-f!=1/if (0 \&\& (next-f!=1/'
rf 'last line refused' 's/if (r->line>vt) goto lost;/if (r->line>=vt) goto lost;/'
rf 'last line refused at 60 Hz' 's/r->line<=5504;/r->line<5504;/'
rf 'no watchdog' 's/int late=.*;/int late=0;/'
rf 'late thread taken for lost VSync' 's/if (edge==r->edge) { if (late) goto lost; return 0; }/if (late) goto lost; if (edge==r->edge) return 0;/'
rf 'gates ignored at init' 's/if (!i->gates()) return 0;\r\{0,1\}$/;/'
join
# The log of the previous boot (keep_log.h), one case per run.
G=$D/../garnet-gpu
keep() { "${CC[@]}" -Wno-unused-value -I"$1" "$G/test_keep.c" -o "$O/k" && for c in 0 1 2 3 4 5 6; do "$O/k" $c || return 1; done; }
mkdir "$O/keep"; cp "$G/test_keep.c" "$O/keep/"
keep "$G" || exit 1
for m in 's/if (how != REG_CREATED_NEW_KEY)/if (0)/' 's/^   done = 1;/   ;/' 's/ || size > KEEP_LOG_MAX//' 's/^   if (!v)/   if (0)/' 's/v->Data, v->DataLength/v->Data, 4/' 's/^   ZwClose(boot);/   ;/'; do
   sed "$m" "$G/keep_log.h" >"$O/keep/keep_log.h"; cmp -s "$G/keep_log.h" "$O/keep/keep_log.h" && { echo "mutant keep '$m' did not apply"; exit 1; }
   if (cd "$O/keep"; "${CC[@]}" -w -I"$O/keep" test_keep.c -o k; for c in 0 1 2 3 4 5 6; do ./k $c || exit 1; done) >"$O/out" 2>&1; then echo "mutant keep '$m' survived"; exit 1; fi
done
echo "previous log: 7 cases, 6 mutants caught"
# InstalledDisplayDrivers names the DLL of UserModeDriverName, without extension.
grep -q '^HKR,,InstalledDisplayDrivers,%REG_MULTI_SZ%,garnet_d3d11umd.\?$' "$D/garnetwddm_full.inf" || { echo 'INF: InstalledDisplayDrivers missing'; exit 1; }
bash "$D/test_panel.sh"
bash "$D/test_kmd.sh"
if [[ -d "$D/../../.git" && "$(cd "$D/../.." && . "$D/testkey.sh" && echo "$key")" = "$key0" ]]; then
   echo "$key0" >"$D/../../.git/tests-pass"
fi
echo "TEST PASS"
