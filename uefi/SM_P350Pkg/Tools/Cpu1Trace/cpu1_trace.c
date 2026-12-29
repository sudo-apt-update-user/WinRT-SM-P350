/*
 * Read-Only Live SDCC1 + GIC155 + GCC Framebuffer Tracer for CPU1
 * Target: Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016)
 *
 * Runs exclusively on CPU1 (MMU off, D-Cache off, IRQ/FIQ masked) while
 * Windows 8.1 RT ARM32 boots single-core on CPU0.
 *
 * Strict safety invariants:
 *   - ZERO writes to SDCC1, GIC, GCC, or any hardware peripheral.
 *   - NEVER reads SDCC1 +0x20 (Data Buffer Port FIFO).
 *   - Checks GCC_SDCC1_AHB_CBCR CLK_OFF (bit 31) before touching 0x07824xxx.
 *   - Only writes pixels to top 330 rows (y=0..329) of 768x1024 BGRX32 FB
 *     at 0x83000000 (well above Windows boot logo and spinning dots).
 *   - Zero libc/libgcc dependencies (no division instructions/helpers).
 */

#include <stdint.h>
#include "../../Include/Resources/font5x12.h"

#define FB_BASE         0x83000000U
#define FB_WIDTH        768U
#define FB_HEIGHT       1024U

#define SHM_BASE        0x80110000U /* Shared handshake with CPU0 */
/* SHM[0]=magic("CPU1"), SHM[1]=wake_method(1=PSCI,2=MC,3=OLD), SHM[2..4]=smc_rc */

#define SDCC1_CORE      0x07824000U
#define SDCC1_HC        0x07824900U
#define GICD_BASE       0x0B000000U
#define GCC_SDCC1_RCGR  0x01842008U
#define GCC_SDCC1_APPS  0x01842018U
#define GCC_SDCC1_AHB   0x0184201CU

#define R32(addr) (*(const volatile uint32_t *)(uintptr_t)(addr))
#define R16(addr) (*(const volatile uint16_t *)(uintptr_t)(addr))
#define R8(addr)  (*(const volatile uint8_t  *)(uintptr_t)(addr))

#define COL_BG          0x000A1426U /* Dark navy */
#define COL_CYAN        0x0038F0FFU
#define COL_YELLOW      0x00FFE850U
#define COL_GREEN       0x0060FF80U
#define COL_RED         0x00FF5555U
#define COL_LCYAN       0x0090E8FFU
#define COL_WHITE       0x00F4F4F4U

#define CHAR_W          12U /* 5*2 + 2px gap -> 64 chars across 768px */
#define LINE_H          22U /* 11*2 -> 15 lines = 330px (y=0..329) */
#define NUM_FIRST       3U
#define NUM_LAST        5U

typedef struct {
    uint32_t t_ds;      /* tenths of a second since start */
    uint32_t arg;
    uint32_t rsp0;
    uint32_t ists_or;   /* OR-accumulated normal|err status */
    uint16_t cmd;
    uint16_t clk;
    uint8_t  pwr;
    uint8_t  rst;
    uint8_t  hc1;
    uint8_t  tag;       /* 'C'=cmd,'R'=rst,'P'=pwr,'K'=clk,'I'=isig,'H'=hc2,'0'=init */
    uint16_t count;     /* consecutive dedup repeat counter */
    uint16_t seq;       /* monotonic event index */
} SDCC_EVENT;

static SDCC_EVENT mFirst[NUM_FIRST];
static uint32_t   mFirstCnt;
static SDCC_EVENT mLast[NUM_LAST];
static uint32_t   mLastCnt;
static uint32_t   mLastHead; /* index of most recent entry in mLast */

static inline uint64_t read_cntpct(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
    return ((uint64_t)hi << 32) | lo;
}

/* Convert 19.2 MHz ticks to tenths of a second (~1,920,000 ticks/ds) without division.
 * 1 / 1,920,000 = 0.0000005208333... ~= 1118 / 2^31 (error < 0.04%). */
static uint32_t ticks_to_ds(uint64_t dt)
{
    /* Shift down by 11 first: dt>>11 fits 32-bit for >400s; scale by 1118 >> 20 */
    uint32_t q = (uint32_t)(dt >> 11);
    uint64_t prod = (uint64_t)q * 1118U;
    return (uint32_t)(prod >> 20);
}

/* Decimal conversion up to 9999 without hardware division */
static char *put_dec(char *p, uint32_t v, uint32_t digits)
{
    static const uint32_t pow10[5] = { 10000U, 1000U, 100U, 10U, 1U };
    uint32_t start = 5U - digits;
    if (v > 99999U) v = 99999U;
    for (uint32_t i = start; i < 5U; i++) {
        uint32_t d = 0;
        uint32_t step = pow10[i];
        while (v >= step) {
            v -= step;
            d++;
        }
        *p++ = (char)('0' + d);
    }
    return p;
}

static char *put_hex(char *p, uint32_t v, uint32_t nibbles)
{
    static const char hx[16] = "0123456789ABCDEF";
    for (int i = (int)nibbles - 1; i >= 0; i--) {
        *p++ = hx[(v >> (i * 4)) & 0xFU];
    }
    return p;
}

static char *put_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

static void draw_char_2x(uint32_t col, uint32_t row, char c, uint32_t fg)
{
    if (col >= 64U || row >= 15U) return;
    if (c < 32 || c > 126) c = ' ';
    const unsigned *g = &font5x12[(uint32_t)(c - 32) * 2U];
    uint32_t x0 = col * CHAR_W;
    uint32_t y0 = row * LINE_H;
    volatile uint32_t *fb = (volatile uint32_t *)(uintptr_t)FB_BASE;

    /* Draw 11 font rows (0..10) at 2x2 scale = 10x22 px, plus 2px right gap */
    for (uint32_t fy = 0; fy < 11U; fy++) {
        uint32_t bits = (fy < 6U) ? (g[0] >> (fy * 5U)) : (g[1] >> ((fy - 6U) * 5U));
        volatile uint32_t *r0 = fb + (y0 + fy * 2U) * FB_WIDTH + x0;
        volatile uint32_t *r1 = r0 + FB_WIDTH;
        for (uint32_t fx = 0; fx < 5U; fx++) {
            uint32_t pix = (bits & (1U << fx)) ? fg : COL_BG;
            r0[fx * 2U]      = pix;
            r0[fx * 2U + 1U] = pix;
            r1[fx * 2U]      = pix;
            r1[fx * 2U + 1U] = pix;
        }
        r0[10] = COL_BG; r0[11] = COL_BG;
        r1[10] = COL_BG; r1[11] = COL_BG;
    }
}

static void draw_line(uint32_t row, const char *s, uint32_t fg)
{
    uint32_t col = 0;
    while (col < 64U && *s) {
        draw_char_2x(col++, row, *s++, fg);
    }
    while (col < 64U) {
        draw_char_2x(col++, row, ' ', fg);
    }
}

static void format_event(char *buf, char prefix, uint32_t idx, const SDCC_EVENT *e)
{
    char *p = buf;
    *p++ = prefix;
    *p++ = (char)('0' + (idx % 10U));
    *p++ = ' ';
    *p++ = (char)e->tag;
    uint32_t cidx = (e->cmd >> 8) & 0x3FU;
    p = put_dec(p, cidx, 2);
    *p++ = ' ';
    p = put_str(p, "A="); p = put_hex(p, e->arg, 8);
    *p++ = ' ';
    p = put_str(p, "R="); p = put_hex(p, e->rsp0, 8);
    *p++ = ' ';
    p = put_str(p, "S="); p = put_hex(p, e->ists_or, 8);
    *p++ = ' ';
    p = put_str(p, "P="); p = put_hex(p, e->pwr, 2);
    *p++ = ' ';
    p = put_str(p, "K="); p = put_hex(p, e->clk, 4);
    *p++ = ' ';
    *p++ = 'x';
    p = put_dec(p, e->count, 4);
    *p = '\0';
}

static void record_event(
    uint32_t t_ds, uint16_t cmd, uint32_t arg, uint32_t rsp0, uint32_t ists,
    uint16_t clk, uint8_t pwr, uint8_t rst, uint8_t hc1, uint8_t tag, uint32_t seq)
{
    /* Deduplicate consecutive identical event in mLast */
    if (mLastCnt > 0U) {
        SDCC_EVENT *cur = &mLast[mLastHead];
        if (cur->cmd == cmd && cur->arg == arg && cur->pwr == pwr &&
            cur->clk == clk && cur->rst == rst && cur->tag == tag) {
            if (cur->count < 9999U) cur->count++;
            cur->ists_or |= ists;
            cur->rsp0 = rsp0;
            /* Also keep mFirst in sync if this is still one of the first entries */
            if (mFirstCnt > 0U && mFirst[mFirstCnt - 1U].seq == cur->seq) {
                mFirst[mFirstCnt - 1U] = *cur;
            }
            return;
        }
    }

    SDCC_EVENT ev;
    ev.t_ds    = t_ds;
    ev.arg     = arg;
    ev.rsp0    = rsp0;
    ev.ists_or = ists;
    ev.cmd     = cmd;
    ev.clk     = clk;
    ev.pwr     = pwr;
    ev.rst     = rst;
    ev.hc1     = hc1;
    ev.tag     = tag;
    ev.count   = 1U;
    ev.seq     = (uint16_t)seq;

    if (mFirstCnt < NUM_FIRST) {
        mFirst[mFirstCnt++] = ev;
    }

    if (mLastCnt == 0U) {
        mLastHead = 0U;
        mLast[0] = ev;
        mLastCnt = 1U;
    } else {
        mLastHead = (mLastHead + 1U) % NUM_LAST;
        mLast[mLastHead] = ev;
        if (mLastCnt < NUM_LAST) mLastCnt++;
    }
}

void cpu1_trace_main(void)
{
    /* Zero BSS explicitly just in case */
    extern uint32_t __bss_start[], __bss_end[];
    for (uint32_t *z = __bss_start; z < __bss_end; z++) {
        *z = 0;
    }

    uint64_t t0 = read_cntpct();
    uint64_t next_draw = t0;

    uint32_t ev_total = 0;
    uint32_t cnt_rst = 0, cnt_pwr = 0, cnt_clk = 0, cnt_isig = 0, cnt_cmd = 0;
    uint32_t or_ists = 0;
    uint32_t have_prev = 0;

    uint16_t prev_cmd = 0, prev_clk = 0, prev_hc2 = 0;
    uint32_t prev_arg = 0, prev_isig = 0;
    uint8_t  prev_pwr = 0, prev_rst = 0;

    /* Snapshot registers for display */
    uint32_t s_ahb = 0, s_apps = 0, s_rcg = 0;
    uint32_t s_blk = 0, s_arg = 0, s_rsp0 = 0, s_prsnt = 0;
    uint32_t s_hc1w = 0, s_clkw = 0, s_ists = 0, s_iste = 0, s_isig = 0, s_hc2w = 0;
    uint32_t s_adma_e = 0, s_adma_a = 0, s_c1 = 0, s_c2 = 0, s_v10c = 0;
    uint32_t s_hc_mode = 0, s_psts = 0, s_pmask = 0, s_pctl = 0;
    uint16_t s_cmd = 0, s_xfr = 0;
    uint32_t sdcc_on = 0;

    char line[72];

    for (;;) {
        uint64_t now = read_cntpct();
        uint32_t t_ds = ticks_to_ds(now - t0);

        s_ahb  = R32(GCC_SDCC1_AHB);
        s_apps = R32(GCC_SDCC1_APPS);
        s_rcg  = R32(GCC_SDCC1_RCGR);
        sdcc_on = ((s_ahb & (1U << 31)) == 0U);

        if (sdcc_on) {
            /* Safe read-only snapshot (NEVER read +0x20 Data Port!) */
            uint32_t cmd_xfr = R32(SDCC1_HC + 0x0CU);
            s_xfr   = (uint16_t)(cmd_xfr & 0xFFFFU);
            s_cmd   = (uint16_t)(cmd_xfr >> 16);
            s_blk   = R32(SDCC1_HC + 0x04U);
            s_arg   = R32(SDCC1_HC + 0x08U);
            s_rsp0  = R32(SDCC1_HC + 0x10U);
            s_prsnt = R32(SDCC1_HC + 0x24U);
            s_hc1w  = R32(SDCC1_HC + 0x28U);
            s_clkw  = R32(SDCC1_HC + 0x2CU);
            s_ists  = R32(SDCC1_HC + 0x30U);
            s_iste  = R32(SDCC1_HC + 0x34U);
            s_isig  = R32(SDCC1_HC + 0x38U);
            s_hc2w  = R32(SDCC1_HC + 0x3CU);
            s_adma_e = R32(SDCC1_HC + 0x54U);
            s_adma_a = R32(SDCC1_HC + 0x58U);

            or_ists |= s_ists;

            uint8_t  cur_hc1 = (uint8_t)(s_hc1w & 0xFFU);
            uint8_t  cur_pwr = (uint8_t)((s_hc1w >> 8) & 0xFFU);
            uint16_t cur_clk = (uint16_t)(s_clkw & 0xFFFFU);
            uint8_t  cur_rst = (uint8_t)((s_clkw >> 24) & 0xFFU);
            uint16_t cur_hc2 = (uint16_t)(s_hc2w >> 16);

            /* Accumulate status & latest RSP0 onto active event */
            if (mLastCnt > 0U) {
                mLast[mLastHead].ists_or |= s_ists;
                mLast[mLastHead].rsp0 = s_rsp0;
                if (mFirstCnt > 0U && mFirst[mFirstCnt - 1U].seq == mLast[mLastHead].seq) {
                    mFirst[mFirstCnt - 1U].ists_or |= s_ists;
                    mFirst[mFirstCnt - 1U].rsp0 = s_rsp0;
                }
            }

            if (!have_prev) {
                have_prev = 1U;
                prev_cmd = s_cmd; prev_arg = s_arg; prev_pwr = cur_pwr;
                prev_clk = cur_clk; prev_rst = cur_rst; prev_isig = s_isig;
                prev_hc2 = cur_hc2;
                record_event(t_ds, s_cmd, s_arg, s_rsp0, s_ists,
                             cur_clk, cur_pwr, cur_rst, cur_hc1, '0', ev_total++);
            } else {
                uint8_t tag = 0;
                if (cur_rst != 0U && cur_rst != prev_rst) {
                    tag = 'R'; cnt_rst++;
                } else if (s_cmd != prev_cmd || s_arg != prev_arg) {
                    tag = 'C'; cnt_cmd++;
                } else if (cur_pwr != prev_pwr) {
                    tag = 'P'; cnt_pwr++;
                } else if (cur_clk != prev_clk) {
                    tag = 'K'; cnt_clk++;
                } else if (s_isig != prev_isig) {
                    tag = 'I'; cnt_isig++;
                } else if (cur_hc2 != prev_hc2) {
                    tag = 'H';
                }

                prev_cmd = s_cmd; prev_arg = s_arg; prev_pwr = cur_pwr;
                prev_clk = cur_clk; prev_rst = cur_rst; prev_isig = s_isig;
                prev_hc2 = cur_hc2;

                if (tag != 0U) {
                    record_event(t_ds, s_cmd, s_arg, s_rsp0, s_ists,
                                 cur_clk, cur_pwr, cur_rst, cur_hc1, tag, ev_total++);
                }
            }
        }

        /* Redraw top overlay every ~200 ms (3,840,000 ticks @ 19.2 MHz) */
        if (now >= next_draw) {
            next_draw = now + 3840000ULL;

            if (sdcc_on) {
                s_c1      = R32(SDCC1_HC + 0x40U);
                s_c2      = R32(SDCC1_HC + 0x44U);
                s_v10c    = R32(SDCC1_HC + 0x10CU);
                s_hc_mode = R32(SDCC1_CORE + 0x78U);
                s_psts    = R32(SDCC1_CORE + 0xDCU);
                s_pmask   = R32(SDCC1_CORE + 0xE0U);
                s_pctl    = R32(SDCC1_CORE + 0xE8U);
            }

            /* GICv2 Distributor read-only status for IRQ 155 (word 4 bit 27) & IRQ 170 (word 5 bit 10) */
            uint32_t gic_ctl = R32(GICD_BASE + 0x000U) & 0xFU;
            uint32_t e155 = (R32(GICD_BASE + 0x110U) >> 27) & 1U;
            uint32_t p155 = (R32(GICD_BASE + 0x210U) >> 27) & 1U;
            uint32_t a155 = (R32(GICD_BASE + 0x310U) >> 27) & 1U;
            uint32_t t155 = R8(GICD_BASE + 0x800U + 155U);
            uint32_t f155 = (R32(GICD_BASE + 0xC00U + (155U / 16U) * 4U) >> ((155U % 16U) * 2U)) & 3U;
            uint32_t pr155 = R8(GICD_BASE + 0x400U + 155U);

            uint32_t e170 = (R32(GICD_BASE + 0x114U) >> 10) & 1U;
            uint32_t p170 = (R32(GICD_BASE + 0x214U) >> 10) & 1U;
            uint32_t a170 = (R32(GICD_BASE + 0x314U) >> 10) & 1U;

            uint32_t wake_m = R32(SHM_BASE + 4U);
            uint32_t secs = 0;
            uint32_t rem = t_ds;
            while (rem >= 10U) { rem -= 10U; secs++; }

            /* Line 0: Heartbeat + wake method + GCC SDCC1 clocks */
            char *p = line;
            p = put_str(p, "CPU1 M="); p = put_hex(p, wake_m, 1);
            p = put_str(p, " t="); p = put_dec(p, secs, 3); *p++ = '.'; p = put_dec(p, rem, 1); *p++ = 's';
            p = put_str(p, " ev="); p = put_dec(p, ev_total, 4);
            p = put_str(p, " AHB="); p = put_hex(p, s_ahb, 8);
            p = put_str(p, " APP="); p = put_hex(p, s_apps, 8);
            p = put_str(p, " R="); p = put_hex(p, s_rcg, 4);
            *p = '\0';
            draw_line(0, line, sdcc_on ? COL_CYAN : COL_RED);

            /* Line 1 */
            p = line;
            p = put_str(p, "CMD="); p = put_hex(p, s_cmd, 4);
            p = put_str(p, " XFR="); p = put_hex(p, s_xfr, 4);
            p = put_str(p, " ARG="); p = put_hex(p, s_arg, 8);
            p = put_str(p, " BLK="); p = put_hex(p, s_blk, 8);
            p = put_str(p, " R0="); p = put_hex(p, s_rsp0, 8);
            *p = '\0';
            draw_line(1, line, COL_YELLOW);

            /* Line 2 */
            p = line;
            p = put_str(p, "PRS="); p = put_hex(p, s_prsnt, 8);
            p = put_str(p, " HC1="); p = put_hex(p, s_hc1w, 8);
            p = put_str(p, " CLK="); p = put_hex(p, s_clkw, 8);
            p = put_str(p, " HC2="); p = put_hex(p, s_hc2w, 8);
            *p = '\0';
            draw_line(2, line, COL_YELLOW);

            /* Line 3 */
            p = line;
            p = put_str(p, "IST="); p = put_hex(p, s_ists, 8);
            p = put_str(p, " ISE="); p = put_hex(p, s_iste, 8);
            p = put_str(p, " ISG="); p = put_hex(p, s_isig, 8);
            p = put_str(p, " ADM="); p = put_hex(p, s_adma_e, 2); *p++ = '/'; p = put_hex(p, s_adma_a, 8);
            *p = '\0';
            draw_line(3, line, COL_YELLOW);

            /* Line 4 */
            p = line;
            p = put_str(p, "C1="); p = put_hex(p, s_c1, 8);
            p = put_str(p, " C2="); p = put_hex(p, s_c2, 8);
            p = put_str(p, " V="); p = put_hex(p, s_v10c, 8);
            p = put_str(p, " HC="); p = put_hex(p, s_hc_mode, 4);
            p = put_str(p, " P="); p = put_hex(p, s_psts, 2); *p++ = '/'; p = put_hex(p, s_pmask, 2); *p++ = '/'; p = put_hex(p, s_pctl, 2);
            *p = '\0';
            draw_line(4, line, COL_GREEN);

            /* Line 5: GIC 155 & 170 */
            p = line;
            p = put_str(p, "GIC C="); p = put_hex(p, gic_ctl, 1);
            p = put_str(p, " 155:E="); p = put_hex(p, e155, 1);
            p = put_str(p, " P="); p = put_hex(p, p155, 1);
            p = put_str(p, " A="); p = put_hex(p, a155, 1);
            p = put_str(p, " T="); p = put_hex(p, t155, 2);
            p = put_str(p, " F="); p = put_hex(p, f155, 1);
            p = put_str(p, " PR="); p = put_hex(p, pr155, 2);
            p = put_str(p, " | 170:"); p = put_hex(p, e170, 1); p = put_hex(p, p170, 1); p = put_hex(p, a170, 1);
            *p = '\0';
            draw_line(5, line, COL_GREEN);

            /* Line 6: Transition counters + OR-accumulated INT_STS */
            p = line;
            p = put_str(p, "CNT R="); p = put_dec(p, cnt_rst, 3);
            p = put_str(p, " P="); p = put_dec(p, cnt_pwr, 3);
            p = put_str(p, " K="); p = put_dec(p, cnt_clk, 3);
            p = put_str(p, " I="); p = put_dec(p, cnt_isig, 3);
            p = put_str(p, " C="); p = put_dec(p, cnt_cmd, 4);
            p = put_str(p, " OR_ST="); p = put_hex(p, or_ists, 8);
            *p = '\0';
            draw_line(6, line, (or_ists & 0xFFFF0000U) ? COL_RED : COL_CYAN);

            /* Lines 7..9: First 3 distinct events */
            for (uint32_t i = 0; i < NUM_FIRST; i++) {
                if (i < mFirstCnt) {
                    format_event(line, 'F', i, &mFirst[i]);
                    draw_line(7U + i, line, COL_LCYAN);
                } else {
                    draw_line(7U + i, "F- (waiting)", COL_LCYAN);
                }
            }

            /* Lines 10..14: Last 5 distinct events (oldest -> newest) */
            for (uint32_t i = 0; i < NUM_LAST; i++) {
                if (i < mLastCnt) {
                    uint32_t start = (mLastCnt < NUM_LAST) ? 0U : ((mLastHead + 1U) % NUM_LAST);
                    uint32_t slot = (start + i) % NUM_LAST;
                    format_event(line, 'L', i, &mLast[slot]);
                    draw_line(10U + i, line, COL_WHITE);
                } else {
                    draw_line(10U + i, "L- (waiting)", COL_WHITE);
                }
            }
        }
    }
}
