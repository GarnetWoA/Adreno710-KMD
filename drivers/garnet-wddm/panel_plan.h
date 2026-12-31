/* Read order, gates and stop values; no OS dependency so test.c can check it on the host.
 * A failed gate or value ends the run: nothing after it is touched. Stages: A clocks, STAGE_B + DSI0, STAGE_C + INTF1 and CTL0. */
#ifdef STAGE_C
#define STAGE_B
#endif
#define GCC_PAGE 0x00137000u
#define DISPCC_PAGE 0x0AF08000u
#define GDSC_PAGE 0x0AF09000u
#define DSI_PAGE 0x0AE94000u
#define INTF_PAGE 0x0AE36000u
#define CTL_PAGE 0x0AE16000u
#ifdef GW_REFRESH
#define PANEL_TOTAL (((rf_vt[rf_index]-1u)<<16) | 0x022cu)
#else
#define PANEL_TOTAL 0x157f022cu
#endif

/* BRANCH: CLK_OFF(31)=0, EN(0)=1. GDSC: PWR_ON(31)=1, SW_COLLAPSE(0)=0.
 * STABLE: both reads must match. LIVE: may change between reads. */
enum { BRANCH, GDSC, STABLE, LIVE };
enum { R_OK, R_MAP, R_UNSTABLE, R_ONES, R_GATE, R_VALUE };

typedef struct { unsigned page, off, kind; } TARGET;
static const TARGET targets[] = {
    {GCC_PAGE, 0x004, BRANCH},    /* DISP_AHB: register bus of DISPCC and MDSS */
    {GCC_PAGE, 0x014, LIVE},      /* DISP_XO: was off at firmware stage (G90/G99) */
    {GCC_PAGE, 0x00c, LIVE},      /* DISP_HF_AXI: HW clock gating */
    {GDSC_PAGE, 0x000, GDSC},     /* MDSS core */
    {DISPCC_PAGE, 0x094, BRANCH}, /* MDSS AHB */
    {DISPCC_PAGE, 0x008, BRANCH}, /* MDP */
    {DISPCC_PAGE, 0x024, BRANCH}, /* BYTE0 */
    {DISPCC_PAGE, 0x028, BRANCH}, /* BYTE0_INTF */
    {DISPCC_PAGE, 0x004, BRANCH}, /* PCLK0 */
    {DISPCC_PAGE, 0x02c, BRANCH}, /* ESC0 */
#ifdef STAGE_B
    {DSI_PAGE, 0x000, STABLE},    /* HW_VERSION */
    {DSI_PAGE, 0x004, STABLE},    /* CTRL: enable + video */
    {DSI_PAGE, 0x008, LIVE},      /* STATUS: command engines idle */
    {DSI_PAGE, 0x00c, LIVE},      /* FIFO_STATUS */
    {DSI_PAGE, 0x010, STABLE},    /* VIDEO_MODE_CTRL */
    {DSI_PAGE, 0x028, STABLE},    /* ACTIVE_V */
    {DSI_PAGE, 0x02c, STABLE},    /* TOTAL: current mode */
    {DSI_PAGE, 0x03c, STABLE},    /* DMA_CTRL (read back may be unreliable: record) */
    {DSI_PAGE, 0x04c, STABLE},    /* DMA_LEN */
    {DSI_PAGE, 0x084, STABLE},    /* TRIG_CTRL: software trigger, VC0 */
    {DSI_PAGE, 0x100, STABLE},    /* DMA_SCHEDULE_CTRL */
    {DSI_PAGE, 0x104, STABLE},    /* DMA_SCHEDULE_CTRL2 */
    {DSI_PAGE, 0x110, LIVE},      /* INT_CTRL: no error */
    {DSI_PAGE, 0x11c, STABLE},    /* CLK_CTRL */
    {DSI_PAGE, 0x120, LIVE},      /* CLK_STATUS */
    {DSI_PAGE, 0x15c, STABLE},    /* TPG/DMA FIFO CTRL */
    {DSI_PAGE, 0x1dc, LIVE},
    {DSI_PAGE, 0x1e8, STABLE},    /* timing double buffer: off */
#endif
#ifdef STAGE_C
    {INTF_PAGE, 0x000, STABLE},   /* TIMING_ENGINE_EN */
    {INTF_PAGE, 0x004, STABLE},   /* CONFIG: programmable fetch */
    {INTF_PAGE, 0x008, STABLE},   /* HSYNC_CTL */
    {INTF_PAGE, 0x00c, STABLE},   /* VSYNC_PERIOD_F0 */
    {INTF_PAGE, 0x01c, STABLE},   /* DISPLAY_V_START_F0 */
    {INTF_PAGE, 0x024, STABLE},   /* DISPLAY_V_END_F0 */
    {INTF_PAGE, 0x0a8, STABLE},   /* FRAME_LINE_COUNT_EN */
    {INTF_PAGE, 0x0ac, LIVE},     /* FRAME_COUNT */
    {INTF_PAGE, 0x0b0, LIVE},     /* LINE_COUNT */
    {INTF_PAGE, 0x170, STABLE},   /* PROG_FETCH_START */
    {CTL_PAGE, 0x0f4, STABLE},    /* INTF_ACTIVE: INTF1 */
    {CTL_PAGE, 0x018, STABLE},    /* FLUSH: nothing pending */
    {CTL_PAGE, 0x110, STABLE},    /* INTF_FLUSH: nothing pending */
#endif
};
#define NTARGET ((unsigned)(sizeof(targets) / sizeof(targets[0])))

typedef struct { unsigned value[sizeof(targets) / sizeof(targets[0])], stop, reason; } REPLY;

/* The state UEFI leaves. A mismatch means the model is wrong: read no further, write nothing later. */
static int expected(const TARGET *t, unsigned v) {
    if (t->page == DSI_PAGE) switch (t->off) {
        case 0x004: return (v & 3) == 3;
        case 0x008: return !(v & 7);
        case 0x028: return v == 0x0aa80010u;
        case 0x02c: return v == PANEL_TOTAL;
        case 0x084: return (v & ~0x80001000u) == 4;
        case 0x100: case 0x104: case 0x15c: case 0x1e8: return !v;
        case 0x110: return !(v & 0x01000000u);
    }
    if (t->page == INTF_PAGE) switch (t->off) {
        case 0x000: return v == 1;
        case 0x004: return !!(v & 0x80000000u);
        case 0x008: return v == 0x022d0010u;
        case 0x00c: return v == 0x002ec780u;
        case 0x01c: return v == 0x000022d0u;
        case 0x024: return v == 0x00172f87u;
        case 0x170: return v > 2728u * 557 && v < 0x002ec780u;
    }
    if (t->page == CTL_PAGE) return v == (t->off == 0x0f4 ? 2u : 0u);
    return 1;
}

/* rd returns 0 if the page cannot be mapped. stop = index that failed, or count. */
static void run_plan(REPLY *r, unsigned count, int (*rd)(void *, unsigned, unsigned, unsigned *), void *ctx) {
    unsigned i, a, b;
    r->reason = R_OK;
    for (i = 0; i < count; i++) {
        const TARGET *t = &targets[i];
        if (!rd(ctx, t->page, t->off, &a) || !rd(ctx, t->page, t->off, &b)) { r->reason = R_MAP; break; }
        r->value[i] = b;
        if (a == 0xffffffffu || b == 0xffffffffu) { r->reason = R_ONES; break; }
        if (a != b && t->kind != LIVE) { r->reason = R_UNSTABLE; break; }
        if ((t->kind == BRANCH && (b & 0x80000001u) != 1u) ||
            (t->kind == GDSC && (b & 0x80000001u) != 0x80000000u)) { r->reason = R_GATE; break; }
        if (!expected(t, b)) { r->reason = R_VALUE; break; }
    }
    r->stop = i;
}
