/* Garnet GMU minimal cold boot (DIAG, user-approved 2026-12-14). PRIVATE: embeds Qualcomm GMU firmware (gmufw.h).
 * v5: PEEK maps 13-16 = GPU RSCC 0x3d50000-0x3d53fff read-only.
 * v10: GPU heap 0x01200000-0x013fffff; IOC_MEMBLK 0x82c.
 * v6: IOC_OOB 0x826 = OOB GPU set(0x40000000, wait 0x80000000 100 ms, W1C 0x644) / clear(0x80000000).
 * v7: PEEK maps 17-20 = GPU core 0x3d00000-0x3d03fff RO, gated on GX GDSC on + GFX_PWR_CLK_STATUS&3==0.
 * v9: IOC_GPUCTX 0x828, IOC_SQE 0x829, IOC_GPURW 0x82a, IOC_MEM 0x82b.
 * v8: map 21 = GPU core GBIF page 0x3d0f000; map 17 RW; IOC_GPUWR 0x827 = allowlisted GPU core write (A710 gbif table:
 *     RBBM_GBIF_CLIENT_QOS_CNTL 0x44, GBIF_QSB_SIDE0..3 0xf00c..0xf018), same gate as GPU PEEK.
 * Goal: CM3 release + FW_INIT_RESULT handshake only. No PDC/RSCC, no HFI messages, no GX, no APPS TCS, no IRQs.
 * Design: collect/2026-12-11-gpu-analysis/gmu-boot-design.md sections 1-4, gmu-coldboot-v2.md; GPU.md section 10/12.
 * Steps (BOOT ioctl): 1 map; 2 gates/precheck (CX on, CX_GMU on, CM3 held, cold, result 0); 3 clocks (GCC 0x162000
 * b16, GMU CFG 602, hub CFG 603); 4 W4 (SMMU vote, 65 pages, SID5->CB3, backing = fw CACHE @0x4000, HFI queue table
 * @0x60006000, log @0x60002000); 5 TCM load (ITCM 0x3d6d000, DTCM 0x3d74f98/0x3d74fdc) + version check;
 * 6 prestart regs; 7 SYSRESET=0, poll FW_INIT_RESULT&0x1ff==0x100 <=100 ms; 8 snapshot.
 * Failure before step 7: full rollback (W4 undo, clocks restore, votes released, CM3 still held).
 * From step 7 on: never free/unmap (GMU may DMA); state RELEASED; HALT ioctl only re-asserts SYSRESET=1.
 * GMU/TCM pages mapped WITHOUT PAGE_NOCACHE (stage J pattern; stage-2 Device attribute dominates).
 * GR0/GR1 without NOCACHE (Gunyah-emulated); CB3/GPU_CC/GCC/vote with NOCACHE (direct, proven). Never CBAR=0. */
#include <ntddk.h>
#include "gmufw.h"
#include "sqefw.h"

#define IOC_STATUS CTL_CODE(FILE_DEVICE_UNKNOWN, 0x820, METHOD_BUFFERED, FILE_READ_DATA)
#define IOC_BOOT   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x821, METHOD_BUFFERED, FILE_READ_DATA)
#define IOC_HALT   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x822, METHOD_BUFFERED, FILE_READ_DATA)
#define IOC_DUMP   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x823, METHOD_BUFFERED, FILE_READ_DATA)
#define IOC_HFI    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x824, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_PEEK   CTL_CODE(FILE_DEVICE_UNKNOWN, 0x825, METHOD_BUFFERED, FILE_READ_DATA)
#define IOC_OOB    CTL_CODE(FILE_DEVICE_UNKNOWN, 0x826, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_GPUWR  CTL_CODE(FILE_DEVICE_UNKNOWN, 0x827, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_GPUCTX CTL_CODE(FILE_DEVICE_UNKNOWN, 0x828, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_SQE CTL_CODE(FILE_DEVICE_UNKNOWN, 0x829, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_GPURW CTL_CODE(FILE_DEVICE_UNKNOWN, 0x82a, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_MEM CTL_CODE(FILE_DEVICE_UNKNOWN, 0x82b, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define IOC_MEMBLK CTL_CODE(FILE_DEVICE_UNKNOWN, 0x82c, METHOD_BUFFERED, FILE_READ_DATA | FILE_WRITE_DATA)
#define DUMP_IOVA 0x60000000u
#define DUMP_LEN  0xa000u /* persistent req, log, HFI qtbl+queues */
#define PG 0x1000u

/* physical pages */
#define P_GCCVOTE 0x162000ULL
#define P_GCC     0x181000ULL
#define P_GPUCC   0x3d99000ULL
#define P_SMMUV   0x3d97000ULL
#define P_GR0     0x3da0000ULL
#define P_GR1     0x3da1000ULL
#define P_CB3     0x3dc3000ULL
#define P_CB4     0x3dc4000ULL
#define P_ITCM    0x3d6d000ULL
#define P_DTCM    0x3d74000ULL
#define P_CACHECFG 0x3d7d000ULL
#define P_CM3     0x3d7e000ULL
#define P_AO      0x3d8e000ULL
#define P_CXMISC  0x3d9e000ULL
#define P_RSC     0x3d50000ULL
#define P_GPU     0x3d00000ULL
enum { M_GCCVOTE, M_GCC, M_GPUCC, M_SMMUV, M_GR0, M_GR1, M_CB3, M_ITCM, M_DTCM, M_CACHECFG, M_CM3, M_AO, M_CXMISC, M_RSC0, M_RSC1, M_RSC2, M_RSC3, M_GPU0, M_GPU1, M_GPU2, M_GPU3, M_GPUF, M_CB4, M_N };
static const struct { ULONGLONG pa; ULONG prot; } maps[M_N] = {
    {P_GCCVOTE, PAGE_READWRITE | PAGE_NOCACHE}, {P_GCC, PAGE_READONLY}, {P_GPUCC, PAGE_READWRITE | PAGE_NOCACHE},
    {P_SMMUV, PAGE_READWRITE | PAGE_NOCACHE}, {P_GR0, PAGE_READWRITE}, {P_GR1, PAGE_READWRITE},
    {P_CB3, PAGE_READWRITE | PAGE_NOCACHE}, {P_ITCM, PAGE_READWRITE}, {P_DTCM, PAGE_READWRITE},
    {P_CACHECFG, PAGE_READWRITE}, {P_CM3, PAGE_READWRITE}, {P_AO, PAGE_READWRITE}, {P_CXMISC, PAGE_READWRITE},
    {P_RSC, PAGE_READONLY | PAGE_NOCACHE}, {P_RSC + PG, PAGE_READONLY | PAGE_NOCACHE},
    {P_RSC + 2 * PG, PAGE_READONLY | PAGE_NOCACHE}, {P_RSC + 3 * PG, PAGE_READONLY | PAGE_NOCACHE},
    {P_GPU, PAGE_READWRITE | PAGE_NOCACHE}, {P_GPU + PG, PAGE_READONLY | PAGE_NOCACHE},
    {P_GPU + 2 * PG, PAGE_READWRITE | PAGE_NOCACHE}, {P_GPU + 3 * PG, PAGE_READONLY | PAGE_NOCACHE},
    {P_GPU + 15 * PG, PAGE_READWRITE | PAGE_NOCACHE},
    {P_CB4, PAGE_READWRITE | PAGE_NOCACHE},
};
/* v8 GPU core write allowlist (adreno-gpulist.h gen7_3_0_gbif_regs) */
static const struct { ULONG mi, off; } gpuwr_ok[] = {
    {M_GPU0, 0x044}, {M_GPUF, 0x00c}, {M_GPUF, 0x010}, {M_GPUF, 0x014}, {M_GPUF, 0x018},
};
static volatile UCHAR *m[M_N];

/* SMMU (smmuw4.c) */
#define SMR0 0x800u
#define S2CR0 0xc00u
#define CBAR3 0x00cu
#define CBA2R3 0x80cu
#define S2CR_RESET 0x00020000u
#define S2CR_TRANS_CB3 0x00000003u
#define SMR_SID5 0x84000005u
#define CBAR_S1 0x00010000u
#define PTE 0x443ull
#define NTAB 6u
#define NBACK 59u
#define NPAGES (NTAB + NBACK)
typedef struct { ULONG iova, pages, l3; } RANGE;
static const RANGE ranges[] = {
    {0x00004000u, 14, 3}, {0x00100000u, 9, 3}, {0x00200000u, 19, 4}, {0x00300000u, 7, 4}, {0x60000000u, 10, 5},
};
#define HFI_Q 0x60006000u
#define LOG_L 0x60002000u

enum { ST_IDLE, ST_RELEASED, ST_HALTED };
enum { R_OK, R_MAP, R_GATE, R_PRE, R_CLK, R_SMMU_VOTE, R_SMMU_OWNER, R_ALLOC, R_PA, R_SMMU_REG, R_TLB, R_TCM, R_VER,
       R_TIMEOUT, R_NMI, R_BADSTATE };
#define NVAL 32
/* val: 0 smmu vote 1 gcc vote 2 gmu cfg 3 hub cfg 4 sysreset pre 5 initres pre 6 tcm_ret pre 7..11 DTCM fe0..ff0
 * 12/13 ITCM w0/w1 readback 14 initres post 15 polls(100us) 16 fw_busy 17 AO host status 18 GMU2HOST info
 * 19 CB3 FSR 20/21 FAR lo/hi 22 FSYNR0 23 GENERAL_9 24 GFX_PWR_CLK_STATUS 25 RPMH_POWER_STATE
 * 26/27 table PA lo/hi 28 HFI_CTRL_STATUS 29 SYSRESET post 30 SMR0 31 S2CR0 */
typedef struct { ULONG state, step, reason, val[NVAL]; } REPLY;
typedef struct { ULONG status, waited_ms, info_before, info_after, gfx_pwr_clk, gx_gdscr, cx_gdscr, cb_fsr, init_result; } OOB_REPLY;

static FAST_MUTEX lock;
static ULONG state = ST_IDLE;
static BOOLEAN ctx_done, sqe_done;
static PUCHAR ctxmem, ctxheap, gpuall;
static ULONGLONG ctxpa;
static PUCHAR ctx_host(ULONG iova, ULONG len) {
    if (!len) return NULL;
    if (iova >= 0x01000000u && iova < 0x01009000u && len <= 0x01009000u-iova) return ctxmem+3*PG+iova-0x01000000u;
    if (iova >= 0x01010000u && iova < 0x01011000u && len <= 0x01011000u-iova) return ctxmem+12*PG+iova-0x01010000u;
    if (iova >= 0x01020000u && iova < 0x01028000u && len <= 0x01028000u-iova) return ctxmem+13*PG+iova-0x01020000u;
    if (iova >= 0x01200000u && iova < 0x01400000u && len <= 0x01400000u-iova) return ctxheap+iova-0x01200000u;
    return NULL;
}
static PUCHAR mem;
static ULONGLONG mempa;
static ULONG sv_tcr, sv_mair, sv_ttl, sv_tth, sv_cid, cbar_was0;
static UNICODE_STRING linkname = RTL_CONSTANT_STRING(L"\\DosDevices\\GarnetGmuBoot");

static ULONG rd(ULONG i, ULONG o) { return READ_REGISTER_ULONG((volatile ULONG *)(m[i] + o)); }
static VOID wr(ULONG i, ULONG o, ULONG v) { WRITE_REGISTER_ULONG((volatile ULONG *)(m[i] + o), v); }
static BOOLEAN wrc(ULONG i, ULONG o, ULONG v) { wr(i, o, v); return rd(i, o) == v; }
static BOOLEAN gx_ok(VOID) { return state == ST_RELEASED && (rd(M_GPUCC, 0x05c) & 0x80000000u) && (rd(M_CM3, 0x340) & 3u) == 0; }
static NTSTATUS complete(PIRP irp, NTSTATUS s, ULONG_PTR n) {
    irp->IoStatus.Status = s; irp->IoStatus.Information = n; IoCompleteRequest(irp, IO_NO_INCREMENT); return s;
}
static NTSTATUS open_close(PDEVICE_OBJECT d, PIRP irp) {
    UNREFERENCED_PARAMETER(d);
    if (IoGetCurrentIrpStackLocation(irp)->MajorFunction == IRP_MJ_CREATE &&
        !SeSinglePrivilegeCheck(RtlConvertLongToLuid(SE_DEBUG_PRIVILEGE), irp->RequestorMode))
        return complete(irp, STATUS_PRIVILEGE_NOT_HELD, 0);
    return complete(irp, STATUS_SUCCESS, 0);
}
static BOOLEAN map_all(VOID) {
    ULONG i;
    for (i = 0; i < M_N; i++) {
        PHYSICAL_ADDRESS a; a.QuadPart = maps[i].pa;
        if (!m[i]) m[i] = (volatile UCHAR *)MmMapIoSpaceEx(a, PG, maps[i].prot);
        if (!m[i]) return FALSE;
    }
    return TRUE;
}
static VOID unmap_all(VOID) {
    ULONG i;
    for (i = 0; i < M_N; i++) if (m[i]) { MmUnmapIoSpace((PVOID)m[i], PG); m[i] = NULL; }
}
static ULONG rcg_update(ULONG cmd) {
    ULONG i;
    wr(M_GPUCC, cmd, rd(M_GPUCC, cmd) | 1u);
    for (i = 0; i < 1000 && (rd(M_GPUCC, cmd) & 1u); i++) KeStallExecutionProcessor(1);
    return i;
}
static ULONG tlb_sync(ULONG mi) {
    ULONG i;
    wr(mi, 0x618, 0); wr(mi, 0x7f0, 0);
    for (i = 0; i < 1000 && (rd(mi, 0x7f4) & 1u); i++) KeStallExecutionProcessor(2);
    return i;
}
static PUCHAR iova_host(ULONG iova) { /* backing host VA for a mapped IOVA page, or NULL */
    ULONG i, next = NTAB;
    for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        if (iova >= ranges[i].iova && iova < ranges[i].iova + ranges[i].pages * PG)
            return mem + (ULONGLONG)(next + (iova - ranges[i].iova) / PG) * PG + (iova & 0xfffu);
        next += ranges[i].pages;
    }
    return NULL;
}
static BOOLEAN build_tables(VOID) {
    ULONGLONG *l1 = (ULONGLONG *)mem, *l2a = (ULONGLONG *)(mem + PG), *l2b = (ULONGLONG *)(mem + 2 * PG);
    ULONG i, k, next = NTAB;
    l1[0] = (mempa + 1 * PG) | 3; l1[1] = (mempa + 2 * PG) | 3;
    l2a[0] = (mempa + 3 * PG) | 3; l2a[1] = (mempa + 4 * PG) | 3; l2b[0x100] = (mempa + 5 * PG) | 3;
    for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++) {
        ULONGLONG *l3 = (ULONGLONG *)(mem + ranges[i].l3 * PG);
        ULONG idx = (ranges[i].iova >> 12) & 0x1ffu;
        if (idx + ranges[i].pages > 512u) return FALSE;
        for (k = 0; k < ranges[i].pages; k++, next++) {
            if (next >= NPAGES || l3[idx + k]) return FALSE;
            l3[idx + k] = (mempa + (ULONGLONG)next * PG) | PTE;
        }
    }
    return next == NPAGES;
}
static VOID fill_backing(VOID) {
    ULONG *q = (ULONG *)iova_host(HFI_Q), i;
    RtlCopyMemory(iova_host(0x4000), fw_cache, sizeof(fw_cache)); /* 0x4000..0x11cab, contiguous backing */
    /* HFI queue table (K ABI, gmu-boot-design.md 1): header [0,210,6,12,3,3], 17 x 48 B headers, 3 active */
    q[0] = 0; q[1] = 210; q[2] = 6; q[3] = 12; q[4] = 3; q[5] = 3;
    for (i = 0; i < 3; i++) {
        static const ULONG type[3] = {0x0a00u, 0x0a01u, 0x2802u};
        ULONG *h = q + 6 + i * 12;
        h[0] = 1; h[1] = HFI_Q + 0x350u + i * 0x1000u; h[2] = type[i]; h[3] = 0x400u;
    }
}
static VOID snapshot(REPLY *r) {
    r->val[0] = rd(M_SMMUV, 0); r->val[1] = rd(M_GCCVOTE, 0);
    r->val[2] = rd(M_GPUCC, 0x31c); r->val[3] = rd(M_GPUCC, 0x3f0);
    r->val[14] = rd(M_CM3, 0x070); r->val[16] = rd(M_CM3, 0x068); r->val[17] = rd(M_AO, 0xc14); r->val[18] = rd(M_CM3, 0x648);
    if (r->val[0] & 1u) { /* our SMMU vote held: CB3 readable */
        r->val[19] = rd(M_CB3, 0x58); r->val[20] = rd(M_CB3, 0x60); r->val[21] = rd(M_CB3, 0x64); r->val[22] = rd(M_CB3, 0x68);
    }
    r->val[23] = rd(M_CM3, 0x738); r->val[24] = rd(M_CM3, 0x340); r->val[25] = rd(M_CM3, 0x3b0);
    r->val[26] = (ULONG)mempa; r->val[27] = (ULONG)(mempa >> 32);
    r->val[28] = rd(M_CM3, 0x600); r->val[29] = rd(M_CM3, 0x000);
    r->val[30] = rd(M_GR0, SMR0); r->val[31] = rd(M_GR0, S2CR0);
}
/* rollback levels: 1 clocks set, 2 smmu vote held, 3 smmu regs written, 4 SMR enabled */
static VOID rollback(ULONG lvl) {
    if (lvl >= 4) { wr(M_GR0, S2CR0, 0x00020003u); wr(M_GR0, SMR0, 0); }
    if (lvl >= 3) {
        wr(M_CB3, 0, 0); wr(M_GR0, S2CR0, S2CR_RESET);
        wr(M_CB3, 0x30, sv_tcr); wr(M_CB3, 0x38, sv_mair); wr(M_CB3, 0x20, sv_ttl); wr(M_CB3, 0x24, sv_tth); wr(M_CB3, 0x34, sv_cid);
        tlb_sync(M_CB3);
    }
    if (lvl >= 2) wr(M_SMMUV, 0, rd(M_SMMUV, 0) & ~1u);
    if (lvl >= 1) {
        wr(M_GPUCC, 0x31c, 0); rcg_update(0x318);
        wr(M_GPUCC, 0x3f0, 0); rcg_update(0x3ec);
        wr(M_GCCVOTE, 0, rd(M_GCCVOTE, 0) & ~(1u << 16));
    }
    if (mem) { MmFreeContiguousMemorySpecifyCache(mem, NPAGES * PG, MmNonCached); mem = NULL; mempa = 0; }
    unmap_all();
}
static VOID boot(REPLY *r) {
    PHYSICAL_ADDRESS lo, hi, bd;
    ULONG lvl = 0, i, v;
    r->step = 1;
    if (!map_all()) { r->reason = R_MAP; unmap_all(); return; }
    /* 2 gates + precheck */
    r->step = 2;
    if ((rd(M_GCC, 0x004) & 0x80000001u) != 1u || (rd(M_GPUCC, 0x108) & 0x80000001u) != 0x80000000u ||
        (rd(M_GPUCC, 0x13c) & 0x80000001u) != 1u || (rd(M_GPUCC, 0x11c) & 0x80000000u)) { r->reason = R_GATE; unmap_all(); return; }
    r->val[4] = rd(M_CM3, 0x000); r->val[5] = rd(M_CM3, 0x070); r->val[6] = rd(M_CXMISC, 0x0e4);
    v = rd(M_SMMUV, 0);
    if (r->val[4] != 1u || r->val[5] != 0 || r->val[6] != 0 || v != 0x80000000u ||
        rd(M_GPUCC, 0x318) != 0 || rd(M_GPUCC, 0x31c) != 0 || rd(M_GPUCC, 0x3ec) != 0 || rd(M_GPUCC, 0x3f0) != 0 ||
        (rd(M_GCCVOTE, 0) & (1u << 16))) { r->reason = R_PRE; unmap_all(); return; }
    /* 3 clocks: GMU 200 MHz, hub 150 MHz */
    r->step = 3; lvl = 1;
    wr(M_GCCVOTE, 0, rd(M_GCCVOTE, 0) | (1u << 16));
    KeStallExecutionProcessor(10);
    wr(M_GPUCC, 0x31c, 0x602u);
    if (rcg_update(0x318) >= 1000) { r->reason = R_CLK; goto fail; }
    wr(M_GPUCC, 0x3f0, 0x603u);
    if (rcg_update(0x3ec) >= 1000) { r->reason = R_CLK; goto fail; }
    if ((rd(M_GPUCC, 0x13c) & 0x80000001u) != 1u) { r->reason = R_CLK; goto fail; }
    /* 4 W4 */
    r->step = 4;
    wr(M_SMMUV, 0, v | 1u); lvl = 2;
    for (i = 0; i < 200 && (rd(M_SMMUV, 0) & 0x80000000u); i++) KeStallExecutionProcessor(10);
    if (rd(M_SMMUV, 0) & 0x80000000u) { r->reason = R_SMMU_VOTE; goto fail; }
    if (rd(M_GR0, SMR0) != 0 || rd(M_GR0, S2CR0) != S2CR_RESET || (rd(M_CB3, 0) & 1u) || (rd(M_GR1, CBA2R3) & 1u)) { r->reason = R_SMMU_OWNER; goto fail; }
    v = rd(M_GR1, CBAR3);
    if (v != 0 && v != CBAR_S1) { r->reason = R_SMMU_OWNER; goto fail; }
    cbar_was0 = (v == 0);
    sv_tcr = rd(M_CB3, 0x30); sv_mair = rd(M_CB3, 0x38); sv_ttl = rd(M_CB3, 0x20); sv_tth = rd(M_CB3, 0x24); sv_cid = rd(M_CB3, 0x34);
    lo.QuadPart = 0; hi.QuadPart = 0xFFFFFFFFFFll; bd.QuadPart = 0;
    mem = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(NPAGES * PG, lo, hi, bd, MmNonCached);
    if (!mem) { r->reason = R_ALLOC; goto fail; }
    mempa = (ULONGLONG)MmGetPhysicalAddress(mem).QuadPart;
    if ((mempa & 0xfffu) || mempa + NPAGES * PG > 0x10000000000ull) { r->reason = R_PA; goto fail; }
    for (i = 1; i < NPAGES; i++)
        if ((ULONGLONG)MmGetPhysicalAddress(mem + i * PG).QuadPart != mempa + (ULONGLONG)i * PG) { r->reason = R_PA; goto fail; }
    RtlZeroMemory(mem, NPAGES * PG);
    if (!build_tables()) { r->reason = R_PA; goto fail; }
    fill_backing();
    KeMemoryBarrier();
    if (cbar_was0 && !wrc(M_GR1, CBAR3, CBAR_S1)) { r->reason = R_SMMU_REG; goto fail; }
    lvl = 3;
    if (!wrc(M_CB3, 0x30, 0x80800000u) || !wrc(M_CB3, 0x38, 0x44u) || !wrc(M_CB3, 0x20, (ULONG)mempa) ||
        !wrc(M_CB3, 0x24, (ULONG)(mempa >> 32) & 0xffu) || !wrc(M_CB3, 0x34, 0)) { r->reason = R_SMMU_REG; goto fail; }
    if (tlb_sync(M_CB3) >= 1000) { r->reason = R_TLB; goto fail; }
    wr(M_CB3, 0, 7u);
    if (!(rd(M_CB3, 0) & 1u) || !wrc(M_GR0, S2CR0, S2CR_TRANS_CB3)) { r->reason = R_SMMU_REG; goto fail; }
    lvl = 4;
    if (!wrc(M_GR0, SMR0, SMR_SID5)) { r->reason = R_SMMU_REG; goto fail; }
    /* 5 TCM load, CM3 held */
    r->step = 5;
    for (i = 0; i < sizeof(fw_itcm) / 4; i++) wr(M_ITCM, i * 4, fw_itcm[i]);
    for (i = 0; i < sizeof(fw_dtcm0) / 4; i++) wr(M_DTCM, 0xf98 + i * 4, fw_dtcm0[i]);
    for (i = 0; i < sizeof(fw_dtcm1) / 4; i++) wr(M_DTCM, 0xfdc + i * 4, fw_dtcm1[i]);
    KeMemoryBarrier();
    r->val[12] = rd(M_ITCM, 0); r->val[13] = rd(M_ITCM, 4);
    for (i = 0; i < 5; i++) r->val[7 + i] = rd(M_DTCM, 0xfe0 + i * 4);
    if (r->val[12] != fw_itcm[0] || r->val[13] != fw_itcm[1] || rd(M_ITCM, sizeof(fw_itcm) - 4) != fw_itcm[sizeof(fw_itcm) / 4 - 1]) { r->reason = R_TCM; goto fail; }
    if (r->val[7] != 0x40000007u || r->val[8] != 0xffffffffu || r->val[9] != 0x40000007u || r->val[10] != 0 || r->val[11] != 0x20010000u) { r->reason = R_VER; goto fail; }
    /* 6 prestart (gmu-boot-design.md 3; GBIF_HALT, VRB, IRQ binding skipped; all GMU IRQs masked, polling only) */
    r->step = 6;
    wr(M_CM3, 0x3c4, 1); wr(M_CM3, 0x3c0, 1); wr(M_CXMISC, 0x0e4, 1);
    wr(M_CM3, 0x070, 0); wr(M_CM3, 0x004, 2); wr(M_CM3, 0x614, HFI_Q); wr(M_CM3, 0x610, 1);
    wr(M_AO, 0xc44, 0x80c808a0u); wr(M_CM3, 0x0b4, 0x4052u);
    wr(M_CM3, 0x738, 0); wr(M_CM3, 0x73c, 0x07010000u); wr(M_CM3, 0x734, (LOG_L & 0xfffff000u) | 3u);
    wr(M_CACHECFG, 0x03c, 1); wr(M_CACHECFG, 0x000, 1); wr(M_CACHECFG, 0x004, 1);
    wr(M_CM3, 0x644, 0xffffffffu); wr(M_AO, 0xc10, 0xffffffffu);
    wr(M_CM3, 0x64c, 0xffffffffu); wr(M_AO, 0xc18, 0xffffffffu);
    KeMemoryBarrier();
    if (rd(M_CM3, 0x070) != 0 || rd(M_CM3, 0x000) != 1u) { r->reason = R_PRE; goto fail; }
    /* 7 release: point of no return for memory */
    r->step = 7;
    state = ST_RELEASED;
    KeMemoryBarrier();
    wr(M_CM3, 0x000, 0);
    KeMemoryBarrier();
    for (i = 0; i < 1000; i++) {
        v = rd(M_CM3, 0x070);
        if ((v & 0x1ffu) == 0x100u) break;
        if (rd(M_CM3, 0x648) & 0xe00u) { r->reason = R_NMI; break; }
        KeStallExecutionProcessor(100);
    }
    r->val[15] = i;
    if (i >= 1000 && !r->reason) r->reason = R_TIMEOUT;
    r->step = 8;
    snapshot(r);
    return;
fail:
    snapshot(r);
    rollback(lvl);
}
/* HFI raw transport (K ABI adreno_gen7_hfi.c queue_write/read). In: 1..255 dwords (MSG_HDR size is 8 bits), MSG_HDR size must match.
 * Out: HFI_REPLY. CMD queue 0, MSG queue 1; header read idx +0x28 (dw 10), write idx +0x2c (dw 11). */
typedef struct { ULONG status, info, waited_ms, cmd_rd, cmd_wr, msg_rd, msg_wr, ndw, init_result, ao_status, cb_fsr, dw[64]; } HFI_REPLY;
static ULONG *qhdr(ULONG i) { return (ULONG *)iova_host(HFI_Q) + 6 + i * 12; }
static ULONG *qdata(ULONG i) { return (ULONG *)iova_host(HFI_Q + 0x350u + i * 0x1000u); }
static VOID hfi(const ULONG *msg, ULONG n, HFI_REPLY *r) {
    ULONG *h = qhdr(0), *q = qdata(0), w, i, al = (n + 3u) & ~3u, ri, wi, free_;
    LARGE_INTEGER ms; ms.QuadPart = -10000;
    ri = h[10]; wi = h[11];
    free_ = (wi >= ri) ? (0x400u - (wi - ri)) : (ri - wi);
    if (wi >= 0x400u || ri >= 0x400u || free_ <= al) { r->status = 1; goto out; }
    w = wi;
    for (i = 0; i < n; i++) { q[w] = msg[i]; w = (w + 1u) % 0x400u; }
    for (; i < al; i++) { q[w] = 0xfafafafau; w = (w + 1u) % 0x400u; }
    KeMemoryBarrier();
    h[11] = w;
    KeMemoryBarrier();
    wr(M_CM3, 0x650, 1);
    for (i = 0; i < 1000 && !(rd(M_CM3, 0x648) & 1u); i++) KeDelayExecutionThread(KernelMode, FALSE, &ms);
    r->waited_ms = i;
    r->info = rd(M_CM3, 0x648);
    if (r->info & 1u) wr(M_CM3, 0x644, 1);
    else r->status = 2;
    { /* drain MSG queue */
        ULONG *mh = qhdr(1), *mq = qdata(1);
        KeMemoryBarrier();
        while (mh[10] != mh[11] && mh[10] < 0x400u && r->ndw < 64) {
            ULONG rp = mh[10], sz = (mq[rp] >> 8) & 0xffu;
            if (sz == 0 || r->ndw + sz > 64) { r->status |= 4; break; }
            for (i = 0; i < sz; i++) { r->dw[r->ndw++] = mq[rp]; rp = (rp + 1u) % 0x400u; }
            mh[10] = ((rp + 3u) & ~3u) % 0x400u;
        }
        KeMemoryBarrier();
    }
out:
    r->cmd_rd = h[10]; r->cmd_wr = h[11]; r->msg_rd = qhdr(1)[10]; r->msg_wr = qhdr(1)[11];
    r->init_result = rd(M_CM3, 0x070); r->ao_status = rd(M_AO, 0xc14); r->cb_fsr = rd(M_CB3, 0x58);
}
static NTSTATUS ioctl(PDEVICE_OBJECT d, PIRP irp) {
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    REPLY *r = (REPLY *)irp->AssociatedIrp.SystemBuffer;
    ULONG code = s->Parameters.DeviceIoControl.IoControlCode;
    UNREFERENCED_PARAMETER(d);
    if (code == IOC_GPUCTX || code == IOC_SQE) {
        ULONG *o=(ULONG*)irp->AssociatedIrp.SystemBuffer,i,v,polls=0; NTSTATUS st=STATUS_SUCCESS;
        if(!o||s->Parameters.DeviceIoControl.InputBufferLength||s->Parameters.DeviceIoControl.OutputBufferLength!=64) return complete(irp,STATUS_INVALID_PARAMETER,0);
        RtlZeroMemory(o,64); ExAcquireFastMutex(&lock);
        if(code==IOC_GPUCTX){
            PHYSICAL_ADDRESS lo,hi,bd; ULONGLONG *l1,*l2,*l3,*l3heap,heappa; o[0]=1;
            if(state!=ST_RELEASED||!mem||!(rd(M_SMMUV,0)&1u)||ctx_done) goto ctx_out;
            if(rd(M_GR0,0x804)||rd(M_GR0,0xc04)!=0x20000u||(rd(M_CB4,0)&1u)||(rd(M_GR1,0x810)&1u)||(rd(M_GR1,0x010)!=0&&rd(M_GR1,0x010)!=0x10000u)){o[0]=2;goto ctx_out;}
            lo.QuadPart=0;hi.QuadPart=0xffffffffffll;bd.QuadPart=0;ctxmem=(PUCHAR)MmAllocateContiguousMemorySpecifyCache(22*PG,lo,hi,bd,MmNonCached);
            if(!ctxmem){o[0]=3;goto ctx_out;} ctxpa=(ULONGLONG)MmGetPhysicalAddress(ctxmem).QuadPart;
            if((ctxpa&0xfffu)||ctxpa+22*PG>0x10000000000ull){o[0]=4;goto ctx_fail;}
            for(i=1;i<22;i++)if((ULONGLONG)MmGetPhysicalAddress(ctxmem+i*PG).QuadPart!=ctxpa+(ULONGLONG)i*PG){o[0]=4;goto ctx_fail;}
            ctxheap=(PUCHAR)MmAllocateContiguousMemorySpecifyCache(512*PG,lo,hi,bd,MmNonCached);
            if(!ctxheap){o[0]=3;goto ctx_fail;}heappa=(ULONGLONG)MmGetPhysicalAddress(ctxheap).QuadPart;
            if((heappa&0xfffu)||heappa+512*PG>0x10000000000ull){o[0]=4;goto ctx_fail;}
            for(i=1;i<512;i++)if((ULONGLONG)MmGetPhysicalAddress(ctxheap+i*PG).QuadPart!=heappa+(ULONGLONG)i*PG){o[0]=4;goto ctx_fail;}
            RtlZeroMemory(ctxmem,22*PG);RtlZeroMemory(ctxheap,512*PG);l1=(ULONGLONG*)ctxmem;l2=(ULONGLONG*)(ctxmem+PG);l3=(ULONGLONG*)(ctxmem+2*PG);l3heap=(ULONGLONG*)(ctxmem+21*PG);l1[0]=(ctxpa+PG)|3;l2[8]=(ctxpa+2*PG)|3;l2[9]=(ctxpa+21*PG)|3;
            for(i=0;i<512;i++)l3heap[i]=(heappa+(ULONGLONG)i*PG)|PTE;
            for(i=0;i<9;i++)l3[i]=(ctxpa+(ULONGLONG)(3+i)*PG)|PTE;l3[0x10]=(ctxpa+12*PG)|PTE;for(i=0;i<8;i++)l3[0x20+i]=(ctxpa+(ULONGLONG)(13+i)*PG)|PTE;
            RtlCopyMemory(ctxmem+3*PG,fw_sqe,sizeof(fw_sqe));for(i=13*PG/4;i<21*PG/4;i++)((ULONG*)ctxmem)[i]=0xaaaaaaaau;KeMemoryBarrier();
            if(rd(M_GR1,0x010)==0&&!wrc(M_GR1,0x010,0x10000u)){o[0]=5;goto ctx_fail;}
            if(!wrc(M_CB4,0x30,0x80800000u)||!wrc(M_CB4,0x38,0x44)||!wrc(M_CB4,0x20,(ULONG)ctxpa)||!wrc(M_CB4,0x24,(ULONG)(ctxpa>>32)&255u)||!wrc(M_CB4,0x34,0)){o[0]=6;goto ctx_rollback;}
            if(tlb_sync(M_CB4)>=1000){o[0]=7;goto ctx_rollback;}wr(M_CB4,0,0x27);if(!(rd(M_CB4,0)&1u)||!wrc(M_GR0,0xc04,4)||!wrc(M_GR0,0x804,0x84000000u)){o[0]=8;goto ctx_rollback;}ctx_done=TRUE;o[0]=0;goto ctx_out;
ctx_rollback: wr(M_GR0,0x804,0);wr(M_GR0,0xc04,0x20000);wr(M_CB4,0,0);
ctx_fail: if(ctxheap){MmFreeContiguousMemorySpecifyCache(ctxheap,512*PG,MmNonCached);ctxheap=NULL;}MmFreeContiguousMemorySpecifyCache(ctxmem,22*PG,MmNonCached);ctxmem=NULL;ctxpa=0;
ctx_out: o[1]=(ULONG)ctxpa;o[2]=(ULONG)(ctxpa>>32);if(state!=ST_IDLE){o[3]=rd(M_GR0,0x804);o[4]=rd(M_GR0,0xc04);o[5]=rd(M_GR1,0x010);}if(state!=ST_IDLE&&(rd(M_SMMUV,0)&1u)){o[6]=rd(M_CB4,0);o[7]=rd(M_CB4,0x58);o[8]=rd(M_CB4,0x60);o[9]=rd(M_CB4,0x64);o[10]=rd(M_CB4,0x68);o[11]=rd(M_CB3,0x58);}o[12]=gx_ok()?rd(M_GPU0,0x840):~0u;o[13]=ctxmem?*(ULONG*)(ctxmem+3*PG):0;
        }else{
            o[0]=1;if(!ctx_done||!gx_ok()||!(rd(M_SMMUV,0)&1u)||sqe_done){st=STATUS_DEVICE_NOT_READY;goto sqe_out;}o[1]=rd(M_GPU0,0x840);o[2]=rd(M_GPU2,0x2084);
            if(!wrc(M_GPU2,0x20c0,0x01000000)||!wrc(M_GPU2,0x20c4,0)){o[0]=2;goto sqe_out;}KeMemoryBarrier();wr(M_GPU2,0x2020,1);
            for(i=0;i<200;i++){polls=i+1;if(rd(M_GPU0,0x840)!=o[1]||rd(M_CB4,0x58)||rd(M_GPU2,0x2084))break;KeStallExecutionProcessor(100);}sqe_done=TRUE;o[3]=polls;
if(0){sqe_out:;}if(gx_ok()&&(rd(M_SMMUV,0)&1u)){o[4]=rd(M_GPU0,0x840);o[5]=rd(M_GPU2,0x2084);o[6]=rd(M_GPU2,0x208c);o[7]=rd(M_GPU0,0x804);o[8]=rd(M_GPU2,0x2020);o[9]=rd(M_CB4,0x58);o[10]=rd(M_CB4,0x60);o[11]=rd(M_CB4,0x64);o[12]=rd(M_CB4,0x68);o[13]=rd(M_CB3,0x58);o[14]=rd(M_GPU2,0x20c0);}
        }ExReleaseFastMutex(&lock);return complete(irp,st,64);
    }
    if(code==IOC_MEMBLK){
        ULONG *b=(ULONG*)irp->AssociatedIrp.SystemBuffer,op,iova,len,i,sum=0,il=s->Parameters.DeviceIoControl.InputBufferLength,ol=s->Parameters.DeviceIoControl.OutputBufferLength;
        PUCHAR p;
        if(!b||il<12)return complete(irp,STATUS_INVALID_PARAMETER,0);
        op=b[0];iova=b[1];len=b[2];
        if(op>1||!len||len>60*1024||(len&3u)||(iova&3u)||(op?(il!=12+len||ol!=4):(il!=12||ol!=len)))return complete(irp,STATUS_INVALID_PARAMETER,0);
        ExAcquireFastMutex(&lock);
        if(!ctx_done){ExReleaseFastMutex(&lock);return complete(irp,STATUS_DEVICE_NOT_READY,0);}
        p=ctx_host(iova,len);
        if(!p){ExReleaseFastMutex(&lock);return complete(irp,STATUS_INVALID_PARAMETER,0);}
        if(op){RtlCopyMemory(p,(PUCHAR)b+12,len);KeMemoryBarrier();for(i=0;i<len/4;i++)sum+=((ULONG*)p)[i];b[0]=sum;}
        else {KeMemoryBarrier();RtlCopyMemory(b,p,len);}
        ExReleaseFastMutex(&lock);return complete(irp,STATUS_SUCCESS,op?4:len);
    }
    if(code==IOC_GPURW||code==IOC_MEM){
        ULONG *b=(ULONG*)irp->AssociatedIrp.SystemBuffer,n,j,op,off,val,mask,expect,before,after,done=0,ent[320]; ULONG il=s->Parameters.DeviceIoControl.InputBufferLength;
        if(!b||il<24||(il-4)%20||s->Parameters.DeviceIoControl.OutputBufferLength!=516)return complete(irp,STATUS_INVALID_PARAMETER,0);n=b[0];if(!n||n>64||il!=4+20*n)return complete(irp,STATUS_INVALID_PARAMETER,0);
        RtlCopyMemory(ent,b+1,n*5*sizeof(ULONG));ExAcquireFastMutex(&lock);if(code==IOC_MEM&&!ctx_done){ExReleaseFastMutex(&lock);return complete(irp,STATUS_DEVICE_NOT_READY,0);}
        if(code==IOC_GPURW&&!gpuall){PHYSICAL_ADDRESS a;a.QuadPart=0x3d00000;gpuall=(PUCHAR)MmMapIoSpaceEx(a,0x40000,PAGE_READWRITE|PAGE_NOCACHE);}
        if(code==IOC_GPURW&&!gpuall){ExReleaseFastMutex(&lock);return complete(irp,STATUS_INSUFFICIENT_RESOURCES,0);}
        for(j=0;j<n;j++){ULONG *e=ent+j*5;op=e[0];off=e[1];val=e[2];mask=e[3];expect=e[4];if(op>3||(off&3u)||(code==IOC_GPURW?off>=0x40000:!ctx_host(off,4))){ExReleaseFastMutex(&lock);return complete(irp,STATUS_INVALID_PARAMETER,0);}if(code==IOC_GPURW&&!gx_ok())break;
            volatile ULONG *r;if(code==IOC_GPURW)r=(volatile ULONG*)(gpuall+off);else r=(volatile ULONG*)ctx_host(off,4);before=*r;after=before;
            if(op==1||op==2){KeMemoryBarrier();*r=val;KeMemoryBarrier();after=*r;}else if(op==3){for(after=0;after<(val>10000u?1000u:(val+9u)/10u);after++){before=*r;if((before&mask)==expect)break;KeStallExecutionProcessor(10);}}
            b[1+2*j]=before;b[2+2*j]=after;done++;} b[0]=done;ExReleaseFastMutex(&lock);return complete(irp,STATUS_SUCCESS,516);
    }
    if (code == IOC_HFI) {
        ULONG il = s->Parameters.DeviceIoControl.InputBufferLength, msg[255];
        HFI_REPLY *hr = (HFI_REPLY *)irp->AssociatedIrp.SystemBuffer;
        NTSTATUS st = STATUS_SUCCESS;
        if (!hr || il < 4 || il > sizeof(msg) || (il & 3u) || s->Parameters.DeviceIoControl.OutputBufferLength != sizeof(HFI_REPLY))
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
        RtlCopyMemory(msg, hr, il);
        if (((msg[0] >> 8) & 0xffu) != il / 4u) return complete(irp, STATUS_INVALID_PARAMETER, 0);
        RtlZeroMemory(hr, sizeof(*hr));
        ExAcquireFastMutex(&lock);
        if (state == ST_RELEASED && mem) hfi(msg, il / 4u, hr); else st = STATUS_DEVICE_NOT_READY;
        ExReleaseFastMutex(&lock);
        return complete(irp, st, NT_SUCCESS(st) ? sizeof(*hr) : 0);
    }
    if (code == IOC_PEEK) { /* in: {map index, offset}; only already-mapped pages, aligned, < PG */
        ULONG *io = (ULONG *)irp->AssociatedIrp.SystemBuffer, mi, off, val = 0;
        NTSTATUS st = STATUS_SUCCESS;
        if (!io || s->Parameters.DeviceIoControl.InputBufferLength != 8 || s->Parameters.DeviceIoControl.OutputBufferLength != 4)
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
        mi = io[0]; off = io[1];
        if (mi >= M_N || off >= PG || (off & 3u)) return complete(irp, STATUS_INVALID_PARAMETER, 0);
        ExAcquireFastMutex(&lock);
        if (state != ST_IDLE && m[mi] && ((mi != M_CB3 && mi != M_CB4) || (rd(M_SMMUV, 0) & 1u))) {
            BOOLEAN ok = 1;
            if (mi >= M_GPU0 && mi <= M_GPUF && !gx_ok()) ok = 0;
            if (ok) { val = rd(mi, off); io[0] = val; }
            else st = STATUS_DEVICE_NOT_READY;
        } else st = STATUS_DEVICE_NOT_READY;
        ExReleaseFastMutex(&lock);
        return complete(irp, st, NT_SUCCESS(st) ? 4 : 0);
    }
    if (code == IOC_GPUWR) { /* in: {map index, offset, value}; out: {before, after, RBBM_STATUS}; allowlist + GX gate */
        ULONG *io = (ULONG *)irp->AssociatedIrp.SystemBuffer, mi, off, v, i;
        NTSTATUS st = STATUS_DEVICE_NOT_READY;
        if (!io || s->Parameters.DeviceIoControl.InputBufferLength != 12 || s->Parameters.DeviceIoControl.OutputBufferLength != 12)
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
        mi = io[0]; off = io[1]; v = io[2];
        for (i = 0; i < sizeof(gpuwr_ok) / sizeof(gpuwr_ok[0]); i++)
            if (gpuwr_ok[i].mi == mi && gpuwr_ok[i].off == off) break;
        if (i == sizeof(gpuwr_ok) / sizeof(gpuwr_ok[0])) return complete(irp, STATUS_ACCESS_DENIED, 0);
        ExAcquireFastMutex(&lock);
        if (m[mi] && gx_ok()) {
            io[0] = rd(mi, off); wr(mi, off, v); KeMemoryBarrier();
            io[1] = rd(mi, off); io[2] = rd(M_GPU0, 0x840);
            st = STATUS_SUCCESS;
        }
        ExReleaseFastMutex(&lock);
        return complete(irp, st, NT_SUCCESS(st) ? 12 : 0);
    }
    if (code == IOC_OOB) { /* in: {set, check}; set 0x40000000 = OOB GPU set (check 0x80000000), set 0x80000000 = clear (check 0) */
        ULONG *io = (ULONG *)irp->AssociatedIrp.SystemBuffer, set, check;
        ULONG i;
        OOB_REPLY *o;
        if (!io || s->Parameters.DeviceIoControl.InputBufferLength != 8 || s->Parameters.DeviceIoControl.OutputBufferLength != sizeof(OOB_REPLY))
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
        set = io[0]; check = io[1];
        if ((set != 0x40000000u && set != 0x80000000u) || (set == 0x40000000u) != (check == 0x80000000u))
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
        o = (OOB_REPLY *)irp->AssociatedIrp.SystemBuffer;
        ExAcquireFastMutex(&lock);
        if (state != ST_RELEASED || !mem) { ExReleaseFastMutex(&lock); return complete(irp, STATUS_DEVICE_NOT_READY, 0); }
        o->status = 0;
        o->info_before = rd(M_CM3, 0x648);
        wr(M_CM3, 0x650, set);
        KeMemoryBarrier();
        if (check) {
            for (i = 0; i < 100 && !(rd(M_CM3, 0x648) & check); i++) {
                LARGE_INTEGER ms; ms.QuadPart = -10000;
                KeDelayExecutionThread(KernelMode, FALSE, &ms);
            }
            o->waited_ms = i;
            if (rd(M_CM3, 0x648) & check) wr(M_CM3, 0x644, check); else o->status = 2;
        } else o->waited_ms = 0;
        o->info_after = rd(M_CM3, 0x648);
        o->gfx_pwr_clk = rd(M_CM3, 0x340);
        o->gx_gdscr = rd(M_GPUCC, 0x05c);
        o->cx_gdscr = rd(M_GPUCC, 0x108);
        o->cb_fsr = (rd(M_SMMUV, 0) & 1u) ? rd(M_CB3, 0x58) : 0xffffffffu;
        o->init_result = rd(M_CM3, 0x070);
        ExReleaseFastMutex(&lock);
        return complete(irp, STATUS_SUCCESS, sizeof(OOB_REPLY));
    }
    if (code == IOC_DUMP) {
        PUCHAR out = (PUCHAR)irp->AssociatedIrp.SystemBuffer;
        ULONG n = 0;
        if (s->Parameters.DeviceIoControl.InputBufferLength != 0 || s->Parameters.DeviceIoControl.OutputBufferLength != DUMP_LEN || !out)
            return complete(irp, STATUS_INVALID_PARAMETER, 0);
        ExAcquireFastMutex(&lock);
        if (state != ST_IDLE && mem) { RtlCopyMemory(out, iova_host(DUMP_IOVA), DUMP_LEN); n = DUMP_LEN; } /* range E backing contiguous */
        ExReleaseFastMutex(&lock);
        return complete(irp, n ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY, n);
    }
    if ((code != IOC_STATUS && code != IOC_BOOT && code != IOC_HALT) || s->Parameters.DeviceIoControl.InputBufferLength != 0 ||
        s->Parameters.DeviceIoControl.OutputBufferLength != sizeof(*r) || !r)
        return complete(irp, STATUS_INVALID_PARAMETER, 0);
    RtlZeroMemory(r, sizeof(*r));
    ExAcquireFastMutex(&lock);
    if (code == IOC_BOOT && state == ST_IDLE) boot(r);
    else if (code == IOC_STATUS && state != ST_IDLE) snapshot(r);
    else if (code == IOC_HALT && state == ST_RELEASED) {
        wr(M_CM3, 0x000, 1); KeMemoryBarrier(); KeStallExecutionProcessor(100);
        state = ST_HALTED; snapshot(r);
    } else if (code != IOC_STATUS) r->reason = R_BADSTATE;
    r->state = state;
    ExReleaseFastMutex(&lock);
    DbgPrint("GarnetGmuBoot: code=%x state=%u step=%u reason=%u\n", code, r->state, r->step, r->reason);
    return complete(irp, STATUS_SUCCESS, sizeof(*r));
}
static VOID unload(PDRIVER_OBJECT d) {
    /* After release: mappings and memory deliberately leaked (GMU may still DMA). */
    if (state != ST_IDLE) DbgPrint("GarnetGmuBoot: unload in state %u, resources leaked on purpose\n", state);
    IoDeleteSymbolicLink(&linkname);
    IoDeleteDevice(d->DeviceObject);
}
NTSTATUS DriverEntry(PDRIVER_OBJECT d, PUNICODE_STRING reg) {
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\Device\\GarnetGmuBoot");
    PDEVICE_OBJECT dev;
    NTSTATUS s;
    UNREFERENCED_PARAMETER(reg);
    ExInitializeFastMutex(&lock);
    s = IoCreateDevice(d, 0, &n, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &dev);
    if (!NT_SUCCESS(s)) return s;
    s = IoCreateSymbolicLink(&linkname, &n);
    if (!NT_SUCCESS(s)) { IoDeleteDevice(dev); return s; }
    d->MajorFunction[IRP_MJ_CREATE] = open_close;
    d->MajorFunction[IRP_MJ_CLOSE] = open_close;
    d->MajorFunction[IRP_MJ_DEVICE_CONTROL] = ioctl;
    d->DriverUnload = unload;
    dev->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}
