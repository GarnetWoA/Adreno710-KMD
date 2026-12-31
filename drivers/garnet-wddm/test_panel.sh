#!/bin/bash
set -euo pipefail
ulimit -c 0
D=$(cd "$(dirname "$0")" && pwd)
O=$(mktemp -d "${TMPDIR:-/tmp/opencode}"/gwpanel.XXXXXX)
trap 'rm -rf "$O"' EXIT
source "$D/par.sh"
cp "$D/test_panel.c" "$O/"
cc() { clang -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -I"$D" "$O/test_panel.c" -o "$O/t"; }
cc
"$O/t"
mutant() { par mutant1 "$@"; }
mutant1() {
   cp "$D/test_panel.c" "$O/"
   sed "$2" "$D/panel.c" >"$O/panel.c"
   if cmp -s "$D/panel.c" "$O/panel.c"; then echo "mutant '$1' did not apply"; exit 1; fi
   cc
   local r=0
   { timeout 10 "$O/t" >"$O/out" 2>&1 || r=$?; } 2>/dev/null
   if [[ $r != 134 ]] || ! grep -q 'test_panel.c:.*Assertion' "$O/out"; then
      echo "mutant '$1' not caught cleanly ($r)"; exit 1
   fi
   echo "mutant '$1' caught: $(grep -oE 'test_panel.c:[0-9]+' "$O/out" | head -1)"
}
mutant 'HS instead of LP' 's/#define LEFT_CMD 0x14000000u/#define LEFT_CMD 0x10000000u/'
mutant 'skip ESC0' 's/panel_check(10)/panel_check(9)/'
mutant 'no gate before a write' 's/return clocks() \&\& io_write/return io_write/'
mutant 'no full check before setup' 's/if (!profile()) return panel_fail(BL_ERROR);/;/'
mutant 'no gate before the trigger' 's/ || !same(0x04c, 8) || !put/ || !put/;s/if (!want(0x008, CONTENTION | CMD_BUSY, 0) || !want(0x110/if (!want(0x110/'
mutant 'wrong FIFO mode' 's/0x30006/0x30002/g'
mutant 'trigger left on TE' 's/set_reg(0x084, 4)/set_reg(0x084, 0x80000004)/;s/!same(0x084, 4)/!same(0x084, 0x80000004)/'
mutant 'no blanking delay' 's/io_pause(BLANK_US);/;/'
mutant 'no fresh frame' 's/r = wait_frame();/r = BL_DONE;/'
mutant 'no late check' 's/frame < LATE_US/frame < ~0ull/'
mutant 'frame at the clear is a fault' 's/if (irq \&\& (!put(0x110, VIDEO_DONE) || !want(0x110, ~0u, 0))) return/if (irq) return/'
mutant 'late latches a fault' 's/return BL_LATE;/return panel_fail(BL_LATE);/'
mutant 'double trigger' 's/!io_write(0x090, 1)/!io_write(0x090, 1) || !io_write(0x090, 1)/'
mutant 'ignore busy' 's/ \&\& !(s \& CMD_BUSY)) {/) {/;s/!clocks() || !want(0x008, CMD_BUSY, 0) || !fifo_idle()/!clocks() || !fifo_idle()/;s/!want(0x008, CONTENTION | CMD_BUSY, 0) || !want(0x110, ~VIDEO_DONE, 0) || !same(0x004, 0x1f7) || !fifo_idle())/!fifo_idle())/'
mutant 'ignore FIFO residue' 's/(fifo \& (LP_EMPTY | FIFO_ERRORS)) == LP_EMPTY \&\& //;s/ || !fifo_idle() ||$/ ||/;s/ || !fifo_idle())$/)/'
mutant 'ignore FIFO errors' 's/LP_EMPTY | FIFO_ERRORS, LP_EMPTY/LP_EMPTY, LP_EMPTY/;s/(fifo \& (LP_EMPTY | FIFO_ERRORS))/(fifo \& LP_EMPTY)/'
mutant 'exact live FIFO status' 's/LP_EMPTY | FIFO_ERRORS, LP_EMPTY/~0u, 0x11111210/'
mutant 'picture lanes must be empty' 's|define LP_EMPTY 0x1000u|define LP_EMPTY 0x11111000u|'
mutant 'ignore DSI error bit' 's/irq \& ~(VIDEO_DONE | DMA_DONE)/irq \& 0/'
mutant 'ignore contention' 's/|| (s \& CONTENTION))/)/'
mutant 'longer deadline' 's/DMA_US = 200000/DMA_US = 300000/;s/deadline_ms != DMA_US \/ 1000/deadline_ms != 200/'
mutant 'cleanup after a timeout' 's/if (r != BL_DONE) return panel_fail(r); \/\* triggered/if (r != BL_DONE) { put(0x1ec, 1); return panel_fail(r); } \/* triggered/'
mutant 'no unwind before the trigger' 's/want(0x008, CMD_BUSY, 0)) restore();/want(0x008, CMD_BUSY, 0)) io_pause(1);/'
mutant 'unwind with a busy engine' 's/clocks() \&\& want(0x008, CMD_BUSY, 0)) restore();/clocks()) restore();/'
mutant 'DMA length not restored' 's/ \&\& set_reg(0x04c, LEFT_LEN)//'
mutant 'trigger control not restored' 's/ \&\& set_reg(0x084, LEFT_TRIG)//'
mutant 'no FIFO reset' 's/ || !put(0x1ec, 1)) return 0;/) return 0;/'
mutant 'no check of the next frame' 's/if (wait_frame() != BL_DONE) goto fail;/;/'
mutant 'forget boot latch' 's/panel.dead = 1;/panel.dead = 0;/'
mutant 'allow black' 's/v < 52 || //'
mutant 'allow above 2047' 's/ || v > 2047//'
join
echo "PANEL MUTANTS PASS"
