#!/bin/bash
# M0: host tests, mutants that the mock must catch, and KMDF-toolchain compile of core.c. Offline.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
O=$(mktemp -d /tmp/opencode/ggtest.XXXXXX)
trap 'rm -rf "$O"' EXIT

build() { clang -std=c11 -Wall -Wextra -Werror -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -I"$D" "$1" "$D/test.c" -o "$2"; }

build "$D/core.c" "$O/test"
"$O/test"

# Each mutant is one sed edit of core.c; the edit must apply and the tests must fail.
mutant() {
   sed "$2" "$D/core.c" >"$O/m.c"
   if cmp -s "$D/core.c" "$O/m.c"; then echo "mutant '$1' did not apply"; exit 1; fi
   build "$O/m.c" "$O/m"
   if ASAN_OPTIONS=detect_leaks=0 "$O/m" >"$O/m.log" 2>&1; then echo "mutant '$1' SURVIVED"; exit 1; fi
   echo "mutant '$1' caught: $(grep -m1 -E 'FAIL|ERROR|runtime error' "$O/m.log" | sed 's/.*test.c/test.c/' | cut -c1-90)"
}
mutant "reuse without TLB sync"   's/if (c->ops->tlb_sync(c->ctx))/if (0)/'
mutant "drain while in flight"    's/== GG_STATE_READY \&\& !in_flight(c))/== GG_STATE_READY)/'
mutant "PTEs not cleared"         's/c->ops->set_pte(c->ctx, bo->page + i, 0);/(void)i;/'
mutant "no barrier before sync"   '/if (any) {/,/tlb_sync/ s/c->ops->barrier(c->ctx);//'
mutant "no guard page"            's/at = (\*link)->page + (\*link)->pages + 1;/at = (*link)->page + (*link)->pages;/'
mutant "BO end not checked"       's/return ib->dwords \* 4ull <= size - (ib->iova - start);/return 1;/'
mutant "no wrap filler"           's/ring\[w\] = gg_pkt7(CP_NOP, GG_RING_DWORDS - w - 1);/(void)ring;/'
mutant "zero token"               's/if (!(uint32_t)f)/if (0)/'
mutant "skipped fence accepted"   's/if (!(uint32_t)fence || /if (!fence || /'
mutant "watchdog before marker"   's/if (c->ops->marker(c->ctx) == (uint32_t)c->submitted) {/if (now_ms - c->submit_ms <= GG_WATCHDOG_MS \&\& c->ops->marker(c->ctx) == (uint32_t)c->submitted) {/'
mutant "fault hidden by marker"   's/if (c->ops->healthy(c->ctx))$/if (1)/'
mutant "stale clock is a hang"    's/now_ms > c->submit_ms \&\& //'
mutant "alloc after cleanup"      's/if (file->cleaned)/if (0)/'
mutant "START WPTR ignored"       's/c->wptr = wptr; \/\*.*/(void)wptr;/'
mutant "lookup ignores owner"     '/^int32_t gg_lookup/,/^}/ s/if (c->owner != file)/if (0 \&\& c->owner != file)/'
mutant "IB dword limit"           's/ib->dwords > GG_MAX_IB_DWORDS || //'
mutant "IB reserved"              's/if (ib->reserved || /if (/'
mutant "first reason lost"        's/if (c->state == GG_STATE_LOST)$/if (0)/'
mutant "no lookup when LOST"      '/^int32_t gg_lookup/,/^}/ s/if (c->owner != file)/if (c->state == GG_STATE_LOST || c->owner != file)/'
mutant "owner freed too early"    's/   c->closing = 1;/   c->closing = 1; c->owner = 0;/'

T=$D/../../tools/kmdf_toolchain/wdk/c/Include/10.0.26100.0
clang-cl --target=aarch64-pc-windows-msvc /kernel /nologo /c /O2 /W4 /WX /std:c11 -Wno-unused-command-line-argument \
   /D_ARM64_ /D_WIN64 /D_M_ARM64=1 /D_KERNEL_MODE_ /I"$T/km/crt" /I"$T/km" /Fo"$O/core.obj" "$D/core.c"
llvm-readobj --file-headers "$O/core.obj" | grep -q IMAGE_FILE_MACHINE_ARM64
echo "undefined symbols: $(llvm-nm -u "$O/core.obj" | xargs echo)"
echo "M0 PASS"
