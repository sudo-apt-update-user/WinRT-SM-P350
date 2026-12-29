/*
 * Read-Only Live Kernel + SDCC1 + ADMA2 + GPT + GIC155 Framebuffer Tracer v2 (CPU1)
 * Target: Samsung Galaxy Tab A 8.0 with S Pen (SM-P350 / APQ8016)
 *
 * Runs exclusively on CPU1 (MMU off, D-Cache off, IRQ/FIQ masked) while
 * Windows 8.1 RT ARM32 boots single-core on CPU0.
 *
 * Strict safety invariants:
 *   - ZERO writes to SDCC1, GIC, GCC, Windows RAM, or any hardware peripheral.
 *   - NEVER reads SDCC1 +0x20 (Data Buffer Port FIFO).
 *   - NEVER reads Samsung TZ/TIMA/Modem/WCNSS/Venus reserved holes (strict
 *     conventional RAM whitelist matching DeviceMemoryMap.h).
 *   - Only writes pixels to top 330 rows (y=0..329) of 768x1024 BGRX32 FB.
 */

#include <stdint.h>
#include "../../Include/Resources/font5x12.h"

#define FB_BASE         0x83000000U
#define FB_WIDTH        768U
#define FB_HEIGHT       1024U

#define SHM_BASE        0x80110000U
/*
 * Shared handshake layout @ 0x80110000 (filled by CPU0 before waking CPU1):
 *   +0x00: magic ("CPU1" written by CPU1 _start)
 *   +0x04: wake_method (1=PSCI, 2=SCM_MC, 3=SCM_OLD)
 *   +0x40: GPT_INFO for "cache"    (32 bytes)
 *   +0x60: GPT_INFO for "userdata" (32 bytes)
 */
typedef struct {
    uint32_t valid;       /* 1 if found */
    uint32_t part_num;    /* 1-based GPT partition index */
    uint32_t first_lba;   /* low 32 bits */
    uint32_t last_lba;    /* low 32 bits */
    uint32_t type_d0;     /* TypeGUID Data1 (32-bit LE) */
    uint32_t type_d1;     /* TypeGUID Data2(16) | Data3(16)<<16 */
    uint32_t type_d2;     /* TypeGUID Data4[0..3] */
    uint32_t type_d3;     /* TypeGUID Data4[4..7] */
} GPT_INFO;

typedef struct {
    uint32_t magic;       /* "GFIX" = 0x47464958 */
    uint32_t step;        /* 1..17 fail, 98 already, 99 ok */
    uint32_t status;      /* EFI_STATUS low 32 */
    uint32_t cnt_fl;      /* [15:0]=cnt, [23:16]=flags, [31:24]=esp_sub */
    uint32_t alt_lba;     /* PriHdr->AlternateLBA */
    uint32_t last_blk;    /* Disk->Media->LastBlock */
    uint32_t info_a;      /* step-specific A */
    uint32_t info_b;      /* step-specific B */
} GFIX_DIAG;

#define SHM_GPT_CACHE   ((const volatile GPT_INFO *)(uintptr_t)(SHM_BASE + 0x40U))
#define SHM_GPT_USER    ((const volatile GPT_INFO *)(uintptr_t)(SHM_BASE + 0x60U))
#define SHM_GFIX        ((const volatile GFIX_DIAG *)(uintptr_t)(SHM_BASE + 0x80U))

#define SDCC1_CORE      0x07824000U
#define SDCC1_HC        0x07824900U
#define GICD_BASE       0x0B000000U
#define GCC_SDCC1_RCGR  0x01842008U
#define GCC_SDCC1_APPS  0x01842018U
#define GCC_SDCC1_AHB   0x0184201CU

#define R32(addr) (*(const volatile uint32_t *)(uintptr_t)(addr))
#define R16(addr) (*(const volatile uint16_t *)(uintptr_t)(addr))
#define R8(addr)  (*(const volatile uint8_t  *)(uintptr_t)(addr))

#define COL_BG          0x000A1426U
#define COL_CYAN        0x0038F0FFU
#define COL_YELLOW      0x00FFE850U
#define COL_GREEN       0x0060FF80U
#define COL_RED         0x00FF5555U
#define COL_MAGENTA     0x00FF80FFU
#define COL_LCYAN       0x0090E8FFU
#define COL_WHITE       0x00F4F4F4U

#define CHAR_W          12U /* 64 chars across 768px */
#define LINE_H          22U /* 15 lines = 330px (y=0..329) */
#define NUM_LAST        5U

typedef struct {
    uint32_t t_ds;
    uint32_t arg;
    uint32_t rsp0;
    uint32_t ists_or;
    uint16_t cmd;
    uint16_t max_blk;
    uint16_t count;
    uint8_t  pwr;
    uint8_t  tag;
} SDCC_EVENT;

static SDCC_EVENT mLast[NUM_LAST];
static uint32_t   mLastCnt;
static uint32_t   mLastHead;

/* Discovered Windows ARM32 ntoskrnl.exe live physical addresses */
static uint32_t mKBase;
static uint32_t mKImageSize;
static uint32_t mKTimeStamp;
static uint32_t mKVaBase;
static uint32_t mRvaBugCheck;
static uint32_t mRvaTickCount;
static uint32_t mRvaNumCpus;
static uint32_t mRvaLoaderBlock;
static uint32_t mRvaInitSysProc;
static uint32_t mRvaIoReadOps;
static uint32_t mRvaIoWriteOps;
static uint32_t mScanCursor;
static uint32_t mScanStage; /* 0 = 64KB stride, 1 = 4KB stride, 2 = done */

static inline uint64_t read_cntpct(void)
{
    uint32_t lo, hi;
    __asm__ volatile ("mrrc p15, 0, %0, %1, c14" : "=r"(lo), "=r"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static uint32_t ticks_to_ds(uint64_t dt)
{
    uint32_t q = (uint32_t)(dt >> 11);
    uint64_t prod = (uint64_t)q * 1118U;
    return (uint32_t)(prod >> 20);
}

/* Strict SM-P350 conventional RAM whitelist (NEVER touch TZ/TIMA/Modem/WCNSS/Venus!) */
static uint32_t is_safe_ram(uint32_t addr, uint32_t len)
{
    if (len == 0U || addr + len < addr) return 0U;
    uint32_t end = addr + len;
    if (addr >= 0x80400000U && end <= 0x83000000U) return 1U;
    if (addr >= 0x84400000U && end <= 0x85500000U) return 1U;
    if (addr >= 0x89900000U && end <= 0x8C600000U) return 1U;
    if (addr >= 0x8CB00000U && end <= 0x9FF00000U) return 1U;
    if (addr >= 0xA0000000U && end <= 0xFFF00000U) return 1U;
    return 0U;
}

static uint32_t str_eq(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a != *b) return 0U;
        a++; b++;
    }
    return (*a == *b) ? 1U : 0U;
}

static uint32_t str_ieq_ntoskrnl(const char *s)
{
    static const char tgt[] = "ntoskrnl.exe";
    for (uint32_t i = 0; i < 13U; i++) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        if (c != tgt[i]) return 0U;
    }
    return 1U;
}

/* Check if `base` is mapped ntoskrnl.exe PE ARMNT and resolve key export RVAs */
static uint32_t try_match_ntoskrnl(uint32_t base)
{
    if (!is_safe_ram(base, 0x1000U)) return 0U;
    if (R16(base) != 0x5A4DU) return 0U; /* "MZ" */
    uint32_t lfanew = R32(base + 0x3CU);
    if (lfanew < 0x40U || lfanew > 0x400U || (lfanew & 3U) != 0U) return 0U;
    if (R32(base + lfanew) != 0x00004550U) return 0U; /* "PE\0\0" */
    if (R16(base + lfanew + 4U) != 0x01C4U) return 0U; /* IMAGE_FILE_MACHINE_ARMNT */
    if (R16(base + lfanew + 24U) != 0x010BU) return 0U; /* PE32 OptionalHeader */

    uint32_t img_size = R32(base + lfanew + 24U + 56U);
    if (img_size < 0x300000U || img_size > 0x900000U) return 0U;
    if (!is_safe_ram(base, img_size)) return 0U;

    /* Export Directory is DataDirectory[0] at OptionalHeader + 96 */
    uint32_t exp_rva = R32(base + lfanew + 24U + 96U);
    uint32_t exp_sz  = R32(base + lfanew + 24U + 100U);
    if (exp_rva == 0U || exp_sz < 40U || exp_rva + 40U > img_size) return 0U;

    uint32_t name_rva = R32(base + exp_rva + 12U);
    if (name_rva == 0U || name_rva + 16U > img_size) return 0U;
    if (!str_ieq_ntoskrnl((const char *)(uintptr_t)(base + name_rva))) return 0U;

    /* Matched ntoskrnl.exe! Parse its live PE Export Table for exact RVAs */
    mKBase      = base;
    mKImageSize = img_size;
    mKTimeStamp = R32(base + lfanew + 8U);
    mKVaBase    = R32(base + lfanew + 24U + 28U);

    uint32_t num_names = R32(base + exp_rva + 24U);
    uint32_t funcs_rva = R32(base + exp_rva + 28U);
    uint32_t names_rva = R32(base + exp_rva + 32U);
    uint32_t ords_rva  = R32(base + exp_rva + 36U);
    if (num_names > 8192U) num_names = 8192U;

    for (uint32_t i = 0; i < num_names; i++) {
        uint32_t nrva = R32(base + names_rva + i * 4U);
        if (nrva == 0U || nrva + 32U > img_size) continue;
        const char *nm = (const char *)(uintptr_t)(base + nrva);
        uint16_t ord = R16(base + ords_rva + i * 2U);
        uint32_t frva = R32(base + funcs_rva + (uint32_t)ord * 4U);
        if (frva == 0U || frva + 4U > img_size) continue;

        if (str_eq(nm, "KiBugCheckData"))              mRvaBugCheck    = frva;
        else if (str_eq(nm, "KeTickCount"))            mRvaTickCount   = frva;
        else if (str_eq(nm, "KeNumberProcessors"))     mRvaNumCpus     = frva;
        else if (str_eq(nm, "KeLoaderBlock"))          mRvaLoaderBlock = frva;
        else if (str_eq(nm, "PsInitialSystemProcess")) mRvaInitSysProc = frva;
        else if (str_eq(nm, "IoReadOperationCount"))   mRvaIoReadOps   = frva;
        else if (str_eq(nm, "IoWriteOperationCount"))  mRvaIoWriteOps  = frva;
    }

    /* Fallback to verified 9600.17328 RVAs for non-exported symbols like KeLoaderBlock */
    if (mKTimeStamp == 0x53FE6BBDU && mKImageSize == 0x00544000U) {
        if (!mRvaBugCheck)    mRvaBugCheck    = 0x001DF780U;
        if (!mRvaTickCount)   mRvaTickCount   = 0x00239B80U;
        if (!mRvaNumCpus)     mRvaNumCpus     = 0x0023A0E3U;
        if (!mRvaLoaderBlock) mRvaLoaderBlock = 0x0023A344U;
        if (!mRvaInitSysProc) mRvaInitSysProc = 0x0023AF1CU;
    }
    return 1U;
}

/* Incremental non-blocking scan so SDCC1 polling stays fast */
static void step_kernel_scan(void)
{
    if (mKBase != 0U || mScanStage >= 2U) return;
    if (mScanCursor < 0x80400000U || mScanCursor >= 0xFE800000U) {
        mScanCursor = 0x80400000U;
    }
    uint32_t stride = (mScanStage == 0U) ? 0x10000U : 0x1000U;
    uint32_t budget = (mScanStage == 0U) ? 4096U : 2048U;

    while (budget--) {
        /* Jump over reserved holes cleanly */
        if (mScanCursor >= 0x83000000U && mScanCursor < 0x84400000U) mScanCursor = 0x84400000U;
        else if (mScanCursor >= 0x85500000U && mScanCursor < 0x89900000U) mScanCursor = 0x89900000U;
        else if (mScanCursor >= 0x8C600000U && mScanCursor < 0x8CB00000U) mScanCursor = 0x8CB00000U;
        else if (mScanCursor >= 0x9FF00000U && mScanCursor < 0xA0000000U) mScanCursor = 0xA0000000U;

        if (mScanCursor >= 0xFE800000U) {
            mScanStage++;
            mScanCursor = 0x80400000U;
            return;
        }
        if (try_match_ntoskrnl(mScanCursor)) {
            return;
        }
        mScanCursor += stride;
    }
}

static char *put_dec(char *p, uint32_t v, uint32_t digits)
{
    static const uint32_t pow10[5] = { 10000U, 1000U, 100U, 10U, 1U };
    uint32_t start = 5U - digits;
    if (v > 99999U) v = 99999U;
    for (uint32_t i = start; i < 5U; i++) {
        uint32_t d = 0;
        uint32_t step = pow10[i];
        while (v >= step) { v -= step; d++; }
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

static void record_event(
    uint32_t t_ds, uint16_t cmd, uint32_t arg, uint32_t rsp0,
    uint32_t ists, uint16_t blkcnt, uint8_t pwr, uint8_t tag)
{
    if (mLastCnt > 0U) {
        SDCC_EVENT *cur = &mLast[mLastHead];
        if (cur->cmd == cmd && cur->arg == arg && cur->pwr == pwr && cur->tag == tag) {
            if (cur->count < 9999U) cur->count++;
            cur->ists_or |= ists;
            cur->rsp0 = rsp0;
            if (blkcnt > cur->max_blk) cur->max_blk = blkcnt;
            return;
        }
    }

    if (mLastCnt == 0U) {
        mLastHead = 0U;
        mLastCnt = 1U;
    } else {
        mLastHead++;
        if (mLastHead >= NUM_LAST) mLastHead = 0U;
        if (mLastCnt < NUM_LAST) mLastCnt++;
    }

    SDCC_EVENT *e = &mLast[mLastHead];
    e->t_ds    = t_ds;
    e->arg     = arg;
    e->rsp0    = rsp0;
    e->ists_or = ists;
    e->cmd     = cmd;
    e->max_blk = blkcnt;
    e->count   = 1U;
    e->pwr     = pwr;
    e->tag     = tag;
}

static void format_gpt(char *buf, const char *label, const volatile GPT_INFO *g)
{
    char *p = buf;
    p = put_str(p, label);
    if (!g->valid) {
        p = put_str(p, " NOT_FOUND");
        *p = '\0';
        return;
    }
    p = put_str(p, " P"); p = put_dec(p, g->part_num, 2);
    p = put_str(p, " L="); p = put_hex(p, g->first_lba, 8);
    p = put_str(p, ".."); p = put_hex(p, g->last_lba, 8);
    p = put_str(p, " T=");
    p = put_hex(p, g->type_d0, 8); *p++ = '-';
    p = put_hex(p, g->type_d1 & 0xFFFFU, 4); *p++ = '-';
    p = put_hex(p, g->type_d1 >> 16, 4);
    *p = '\0';
}

void cpu1_trace_main(void)
{
    extern uint32_t __bss_start[], __bss_end[];
    for (uint32_t *z = __bss_start; z < __bss_end; z++) {
        *z = 0;
    }

    uint64_t t0 = read_cntpct();
    uint64_t next_draw = t0;
    uint64_t next_dt = t0 + 19200000ULL;

    uint32_t ev_total = 0, cnt_cmd = 0;
    uint32_t or_ists = 0;
    uint32_t have_prev = 0;
    uint16_t prev_cmd = 0;
    uint32_t prev_arg = 0;
    uint8_t  prev_pwr = 0, prev_rst = 0;

    uint32_t prev_tick = 0, dt_tick = 0;
    uint32_t s_ahb = 0, s_blk = 0, s_arg = 0, s_rsp0 = 0, s_prsnt = 0;
    uint32_t s_hc1w = 0, s_clkw = 0, s_ists = 0, s_adma_e = 0, s_adma_a = 0;
    uint16_t s_cmd = 0, s_xfr = 0;
    uint32_t sdcc_on = 0;

    char line[72];

    for (;;) {
        uint64_t now = read_cntpct();
        uint32_t t_ds = ticks_to_ds(now - t0);

        s_ahb = R32(GCC_SDCC1_AHB);
        sdcc_on = ((s_ahb & (1U << 31)) == 0U);

        if (sdcc_on) {
            uint32_t cmd_xfr = R32(SDCC1_HC + 0x0CU);
            s_xfr    = (uint16_t)(cmd_xfr & 0xFFFFU);
            s_cmd    = (uint16_t)(cmd_xfr >> 16);
            s_blk    = R32(SDCC1_HC + 0x04U);
            s_arg    = R32(SDCC1_HC + 0x08U);
            s_rsp0   = R32(SDCC1_HC + 0x10U);
            s_prsnt  = R32(SDCC1_HC + 0x24U);
            s_hc1w   = R32(SDCC1_HC + 0x28U);
            s_clkw   = R32(SDCC1_HC + 0x2CU);
            s_ists   = R32(SDCC1_HC + 0x30U);
            s_adma_e = R32(SDCC1_HC + 0x54U);
            s_adma_a = R32(SDCC1_HC + 0x58U);

            or_ists |= s_ists;

            uint8_t  cur_pwr = (uint8_t)((s_hc1w >> 8) & 0xFFU);
            uint8_t  cur_rst = (uint8_t)((s_clkw >> 24) & 0xFFU);
            uint16_t cur_bc  = (uint16_t)(s_blk >> 16);

            if (mLastCnt > 0U) {
                mLast[mLastHead].ists_or |= s_ists;
                mLast[mLastHead].rsp0 = s_rsp0;
                if (cur_bc > mLast[mLastHead].max_blk) mLast[mLastHead].max_blk = cur_bc;
            }

            if (!have_prev) {
                have_prev = 1U;
                prev_cmd = s_cmd; prev_arg = s_arg; prev_pwr = cur_pwr; prev_rst = cur_rst;
            } else {
                uint8_t tag = 0;
                if (cur_rst != 0U && cur_rst != prev_rst) tag = 'R';
                else if (s_cmd != prev_cmd || s_arg != prev_arg) { tag = 'C'; cnt_cmd++; }
                else if (cur_pwr != prev_pwr) tag = 'P';

                prev_cmd = s_cmd; prev_arg = s_arg; prev_pwr = cur_pwr; prev_rst = cur_rst;
                if (tag != 0U) {
                    record_event(t_ds, s_cmd, s_arg, s_rsp0, s_ists, cur_bc, cur_pwr, tag);
                    ev_total++;
                }
            }
        }

        if (now >= next_draw) {
            next_draw = now + 3840000ULL; /* ~200 ms */

            /* Start scanning RAM for ntoskrnl.exe after t >= 2.0s */
            if (t_ds >= 20U && mKBase == 0U) {
                step_kernel_scan();
                /* Retry full scan periodically if kernel loaded late */
                if (mKBase == 0U && mScanStage >= 2U && (t_ds & 0x1FU) == 0U) {
                    mScanStage = 0U;
                    mScanCursor = 0x80400000U;
                }
            }

            uint32_t ktick = 0, kcpus = 0, kldr = 0, kproc = 0, kior = 0, kiow = 0;
            uint32_t bc0 = 0, bc1 = 0, bc2 = 0, bc3 = 0, bc4 = 0;
            if (mKBase != 0U) {
                if (mRvaTickCount)   ktick = R32(mKBase + mRvaTickCount);
                if (mRvaNumCpus)     kcpus = R8(mKBase + mRvaNumCpus);
                if (mRvaLoaderBlock) kldr  = R32(mKBase + mRvaLoaderBlock);
                if (mRvaInitSysProc) kproc = R32(mKBase + mRvaInitSysProc);
                if (mRvaIoReadOps)   kior  = R32(mKBase + mRvaIoReadOps);
                if (mRvaIoWriteOps)  kiow  = R32(mKBase + mRvaIoWriteOps);
                if (mRvaBugCheck) {
                    bc0 = R32(mKBase + mRvaBugCheck + 0U);
                    bc1 = R32(mKBase + mRvaBugCheck + 4U);
                    bc2 = R32(mKBase + mRvaBugCheck + 8U);
                    bc3 = R32(mKBase + mRvaBugCheck + 12U);
                    bc4 = R32(mKBase + mRvaBugCheck + 16U);
                }
            }
            if (now >= next_dt) {
                next_dt = now + 19200000ULL; /* 1.0s */
                dt_tick = ktick - prev_tick;
                prev_tick = ktick;
            }

            /* GIC 155 live */
            uint32_t e155 = (R32(GICD_BASE + 0x110U) >> 27) & 1U;
            uint32_t p155 = (R32(GICD_BASE + 0x210U) >> 27) & 1U;
            uint32_t a155 = (R32(GICD_BASE + 0x310U) >> 27) & 1U;
            uint32_t t155 = R8(GICD_BASE + 0x800U + 155U);

            uint32_t secs = 0, rem = t_ds;
            while (rem >= 10U) { rem -= 10U; secs++; }

            /* L00: Heartbeat + SDCC count + GIC155 */
            char *p = line;
            p = put_str(p, "CPU1v2 t="); p = put_dec(p, secs, 3); *p++ = '.'; p = put_dec(p, rem, 1); *p++ = 's';
            p = put_str(p, " ev="); p = put_dec(p, ev_total, 4);
            p = put_str(p, " C="); p = put_dec(p, cnt_cmd, 4);
            p = put_str(p, " G155="); p = put_hex(p, e155, 1); p = put_hex(p, p155, 1); p = put_hex(p, a155, 1);
            *p++ = '/'; p = put_hex(p, t155, 2);
            p = put_str(p, " OR="); p = put_hex(p, or_ists, 8);
            *p = '\0';
            draw_line(0, line, sdcc_on ? COL_CYAN : COL_RED);

            /* L01: Live ntoskrnl.exe physical base, VA base, timestamp, size */
            p = line;
            if (mKBase != 0U) {
                p = put_str(p, "NT PA="); p = put_hex(p, mKBase, 8);
                p = put_str(p, " VA="); p = put_hex(p, mKVaBase, 8);
                p = put_str(p, " TS="); p = put_hex(p, mKTimeStamp, 8);
                p = put_str(p, " SZ="); p = put_hex(p, mKImageSize, 6);
            } else {
                p = put_str(p, "NT SCAN st="); p = put_hex(p, mScanStage, 1);
                p = put_str(p, " cur="); p = put_hex(p, mScanCursor, 8);
            }
            *p = '\0';
            draw_line(1, line, mKBase ? COL_GREEN : COL_YELLOW);

            /* L02: Live kernel tick, delta/s, CPU count, LoaderBlock, SysProc */
            p = line;
            p = put_str(p, "TICK="); p = put_hex(p, ktick, 8);
            p = put_str(p, " dT="); p = put_dec(p, dt_tick, 4);
            p = put_str(p, " CPU="); p = put_dec(p, kcpus, 2);
            p = put_str(p, " LDR="); p = put_hex(p, kldr, 8);
            p = put_str(p, " PRC="); p = put_hex(p, kproc, 8);
            *p = '\0';
            draw_line(2, line, (dt_tick > 0U) ? COL_GREEN : COL_RED);

            /* L03: Live KiBugCheckData[0..4] */
            p = line;
            p = put_str(p, "BC="); p = put_hex(p, bc0, 8);
            p = put_str(p, " "); p = put_hex(p, bc1, 8);
            p = put_str(p, " "); p = put_hex(p, bc2, 8);
            p = put_str(p, " "); p = put_hex(p, bc3, 8);
            p = put_str(p, " "); p = put_hex(p, bc4, 8);
            *p = '\0';
            draw_line(3, line, (bc0 != 0U) ? COL_RED : COL_LCYAN);

            /* L04: Live IoReadOperationCount / IoWriteOperationCount + PRS/IST */
            p = line;
            p = put_str(p, "IO R="); p = put_hex(p, kior, 8);
            p = put_str(p, " W="); p = put_hex(p, kiow, 8);
            p = put_str(p, " PRS="); p = put_hex(p, s_prsnt, 8);
            p = put_str(p, " IST="); p = put_hex(p, s_ists, 8);
            *p = '\0';
            draw_line(4, line, COL_LCYAN);

            /* L05: Last ADMA2 descriptor (ADMA_ADDR - 8) & buffer physical address */
            uint32_t desc_pa = (s_adma_a >= 8U) ? (s_adma_a - 8U) : 0U;
            uint32_t d_w0 = 0, d_buf = 0, have_desc = 0;
            if ((desc_pa & 3U) == 0U && is_safe_ram(desc_pa, 8U)) {
                d_w0  = R32(desc_pa);
                d_buf = R32(desc_pa + 4U);
                have_desc = 1U;
            }
            p = line;
            p = put_str(p, "ADMA="); p = put_hex(p, s_adma_e, 2); *p++ = '/'; p = put_hex(p, s_adma_a, 8);
            p = put_str(p, " D="); p = put_hex(p, d_w0, 8);
            p = put_str(p, " BUF="); p = put_hex(p, d_buf, 8);
            *p = '\0';
            draw_line(5, line, COL_MAGENTA);

            /* L06: First 16 bytes of RAM at last ADMA2 DMA buffer! */
            p = line;
            p = put_str(p, "DMA0: ");
            if (have_desc && (d_buf & 3U) == 0U && is_safe_ram(d_buf, 16U)) {
                p = put_hex(p, R32(d_buf + 0U), 8); *p++ = ' ';
                p = put_hex(p, R32(d_buf + 4U), 8); *p++ = ' ';
                p = put_hex(p, R32(d_buf + 8U), 8); *p++ = ' ';
                p = put_hex(p, R32(d_buf + 12U), 8);
            } else {
                p = put_str(p, "(unreadable/unaligned)");
            }
            *p = '\0';
            draw_line(6, line, COL_MAGENTA);

            /* L07..L08: GPT Type GUIDs & LBAs for cache & userdata */
            format_gpt(line, "ESP", SHM_GPT_CACHE);
            draw_line(7, line, COL_YELLOW);
            format_gpt(line, "WIN", SHM_GPT_USER);
            draw_line(8, line, COL_YELLOW);

            /* L09: Current SDHCI CMD/XFR/ARG/BLK/HC1 */
            p = line;
            p = put_str(p, "NOW C="); p = put_hex(p, s_cmd, 4);
            p = put_str(p, " X="); p = put_hex(p, s_xfr, 4);
            p = put_str(p, " A="); p = put_hex(p, s_arg, 8);
            p = put_str(p, " B="); p = put_hex(p, s_blk, 8);
            p = put_str(p, " H="); p = put_hex(p, s_hc1w, 4);
            *p = '\0';
            draw_line(9, line, COL_GREEN);

            /* L10..L14: Last 5 distinct SDCC1 events with timestamp + max_blkcnt */
            for (uint32_t i = 0; i < NUM_LAST; i++) {
                if (i < mLastCnt) {
                    uint32_t start = (mLastCnt < NUM_LAST) ? 0U : (mLastHead + 1U);
                    if (start >= NUM_LAST) start -= NUM_LAST;
                    uint32_t slot = start + i;
                    if (slot >= NUM_LAST) slot -= NUM_LAST;
                    const SDCC_EVENT *e = &mLast[slot];
                    uint32_t es = 0, er = e->t_ds;
                    while (er >= 10U) { er -= 10U; es++; }
                    p = line;
                    *p++ = 'L'; *p++ = (char)('0' + i); *p++ = ' ';
                    p = put_dec(p, es, 3); *p++ = '.'; p = put_dec(p, er, 1); *p++ = ' ';
                    *p++ = (char)e->tag;
                    p = put_dec(p, (e->cmd >> 8) & 0x3FU, 2);
                    p = put_str(p, " A="); p = put_hex(p, e->arg, 8);
                    p = put_str(p, " N="); p = put_hex(p, e->max_blk, 4);
                    p = put_str(p, " S="); p = put_hex(p, e->ists_or, 8);
                    p = put_str(p, " x"); p = put_dec(p, e->count, 3);
                    *p = '\0';
                    draw_line(10U + i, line, COL_WHITE);
                } else {
                    draw_line(10U + i, "L- (waiting)", COL_WHITE);
                }
            }

            /* L15..L16: GptTypeFix live telemetry */
            if (SHM_GFIX->magic == 0x47464958U) {
                uint32_t gst  = SHM_GFIX->step;
                uint32_t grc  = SHM_GFIX->status;
                uint32_t gcf  = SHM_GFIX->cnt_fl;
                uint32_t gcnt = gcf & 0xFFFFU;
                uint32_t gfl  = (gcf >> 16) & 0xFFU;
                uint32_t gesp = (gcf >> 24) & 0xFFU;
                uint32_t gcol = (gst >= 98U) ? COL_GREEN : COL_RED;

                p = line;
                p = put_str(p, "GF st="); p = put_dec(p, gst, 2);
                p = put_str(p, " rc="); p = put_hex(p, grc, 8);
                p = put_str(p, " fl="); p = put_hex(p, gfl, 2);
                p = put_str(p, " c="); p = put_hex(p, gcnt, 4);
                p = put_str(p, " alt="); p = put_hex(p, SHM_GFIX->alt_lba, 8);
                p = put_str(p, " lb="); p = put_hex(p, SHM_GFIX->last_blk, 8);
                *p = '\0';
                draw_line(15, line, gcol);

                p = line;
                p = put_str(p, "GF esp="); p = put_dec(p, gesp, 2);
                p = put_str(p, " a="); p = put_hex(p, SHM_GFIX->info_a, 8);
                p = put_str(p, " b="); p = put_hex(p, SHM_GFIX->info_b, 8);
                *p = '\0';
                draw_line(16, line, gcol);
            } else {
                draw_line(15, "GF (not invoked)", COL_YELLOW);
            }
        }
    }
}
