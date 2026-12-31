/* garnet-gpu IOCTL ABI v1. Shared by the driver, Turnip tu_knl_win32 and the host tests (C and C++).
 * Rules: collect/2026-12-22-gpu-kmdf/DESIGN.md section 3. Little endian, natural alignment, no pointers. */
#ifndef GARNET_GPU_ABI_H
#define GARNET_GPU_ABI_H
#include <stdint.h>

#define GG_ABI_VERSION 1u
#define GG_DEVICE_PATH "\\\\.\\GarnetGpu"

/* CTL_CODE(0x8000, 0x800+n, METHOD_BUFFERED, FILE_READ_DATA|FILE_WRITE_DATA) */
#define GG_IOCTL(n) ((0x8000u << 16) | (3u << 14) | ((0x800u + (n)) << 2))
#define GG_IOC_QUERY  GG_IOCTL(0)
#define GG_IOC_START  GG_IOCTL(1)
#define GG_IOC_ALLOC  GG_IOCTL(2)
#define GG_IOC_MAP    GG_IOCTL(3)
#define GG_IOC_FREE   GG_IOCTL(4)
#define GG_IOC_SUBMIT GG_IOCTL(5)
#define GG_IOC_WAIT   GG_IOCTL(6)
#define GG_IOC_STATUS GG_IOCTL(7)
#ifdef GG_RESET /* reset trial build only */
#define GG_IOC_RESET  GG_IOCTL(8)
/* GG_RESET_HUNG is the only one allowed with a job in flight; the job is dropped and its fence passes. */
enum gg_reset_op { GG_RESET_OOB = 1, GG_RESET_HALT, GG_RESET_IDLE, GG_RESET_HUNG };
#endif

#define GG_PAGE_SIZE     4096u
#ifndef GG_VA_START /* the E3 test build starts at 0; clients must use gg_query_out.va_start */
#define GG_VA_START      0x01200000ull
#endif
#define GG_VA_SIZE       0x10000000ull /* 128 L3 tables linked at CB4 setup */
#define GG_MAX_IBS       256u
#define GG_MAX_IB_DWORDS 0xfffffu

enum gg_state { GG_STATE_IDLE, GG_STATE_STARTING, GG_STATE_READY, GG_STATE_LOST };
enum gg_map_op { GG_MAP = 1, GG_UNMAP = 2 };
enum gg_query_flags { GG_CAP_COHERENT_NC = 1, GG_CAP_TIMESTAMP = 2, GG_CAP_FAKE_GPU = 4 /* M1: nothing executes */, GG_CAP_CACHED = 8 /* WDDM: GW_CACHED */ };

/* First member of every input and output; size = whole struct (SUBMIT: including its ibs). */
struct gg_hdr { uint32_t size, version; };

struct gg_empty_in { struct gg_hdr h; }; /* QUERY, START, STATUS in; FREE out */

struct gg_query_out {
   struct gg_hdr h;
   uint32_t page_size, max_ibs, max_ib_dwords, max_inflight, flags;
   uint32_t gmem_size, hbb, ubwc_mode, bank_swizzle, macrotile, ubwc_valid, reserved;
   uint64_t chip_id, gmem_iova, uche_trap_base, va_start, va_size, heap_bytes, ts_freq;
};

struct gg_start_out { struct gg_hdr h; uint32_t state, stage, reason, reserved; };

struct gg_alloc_in { struct gg_hdr h; uint64_t bytes; uint32_t flags, reserved; };
struct gg_alloc_out { struct gg_hdr h; uint64_t bo, iova, bytes; };

struct gg_map_in { struct gg_hdr h; uint64_t bo; uint32_t op, reserved; };
struct gg_map_out { struct gg_hdr h; uint64_t user_va, bytes; };

struct gg_free_in { struct gg_hdr h; uint64_t bo; };

struct gg_ib { uint64_t iova; uint32_t dwords, reserved; };
struct gg_submit_in { struct gg_hdr h; uint32_t count, reserved; /* struct gg_ib ibs[count] follows */ };
struct gg_submit_out { struct gg_hdr h; uint64_t fence; };

struct gg_wait_in { struct gg_hdr h; uint64_t fence, timeout_ns; };
struct gg_wait_out { struct gg_hdr h; uint64_t completed; };

#ifdef GG_RESET
struct gg_reset_in { struct gg_hdr h; uint32_t op, reserved; };
struct gg_reset_out { struct gg_hdr h; uint32_t ok, line, got, want; }; /* first failed check */
#endif

struct gg_status_out {
   struct gg_hdr h;
   uint32_t state, stage, reason, in_flight;
   uint64_t submitted, completed, deferred_bytes, heap_free;
};

#ifdef __cplusplus
#define GG_ASSERT_SIZE(s, n) static_assert(sizeof(struct s) == (n), #s)
#else
#define GG_ASSERT_SIZE(s, n) _Static_assert(sizeof(struct s) == (n), #s)
#endif
GG_ASSERT_SIZE(gg_empty_in, 8);
GG_ASSERT_SIZE(gg_query_out, 112);
GG_ASSERT_SIZE(gg_start_out, 24);
GG_ASSERT_SIZE(gg_alloc_in, 24);
GG_ASSERT_SIZE(gg_alloc_out, 32);
GG_ASSERT_SIZE(gg_map_in, 24);
GG_ASSERT_SIZE(gg_map_out, 24);
GG_ASSERT_SIZE(gg_free_in, 16);
GG_ASSERT_SIZE(gg_ib, 16);
GG_ASSERT_SIZE(gg_submit_in, 16);
GG_ASSERT_SIZE(gg_submit_out, 16);
GG_ASSERT_SIZE(gg_wait_in, 24);
GG_ASSERT_SIZE(gg_wait_out, 16);
GG_ASSERT_SIZE(gg_status_out, 56);
#endif
