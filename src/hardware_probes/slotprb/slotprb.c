/* SlotPrb: a hardware probe for a modulator effect (MS-70CDR 2.10 and MIDISTOMP).
 *
 * Questions, in the order the screen answers them:
 *   1. Is this effect's ctx the slot state block MIDISTOMP's notes describe,
 *      0x11F03000 + 212 x slot, with ctx[0] = the slot? (row 2: CTX ... OK)
 *   2. Can it read the other slots' blocks: params (word 1), on/off, knobs, the
 *      effect ID word in the OS's slot records (0xC009BF58 + 44 x slot, +4) and
 *      the first word of each arena (our effects keep a 4-letter magic there)?
 *   3. With Target 1-6: does a knob value written into another of OUR effects'
 *      params stay there until the next callback (HELD), or does the firmware
 *      put it back (LOST)? And by ear: does that effect follow the dip?
 *
 * Audio passes through untouched. Firmware memory is read only after the
 * MS-70CDR 2.10 fingerprint matches (zv_fw_ok), and written only into a slot
 * whose arena starts with a 4-letter magic (ours), never this slot, and only a
 * value between 0 and the knob's own current value (the dip goes from where the
 * knob is down to 0 and back). Target 0, Knob change or switching the probe off
 * puts the knob's value back.
 *
 * Rules as in ../../custom/common/zvis.h: one .audio function, everything
 * force-inlined, no globals, no RTS helpers (no division, no switch). Built
 * without software pipelining: pipelined, the emulator ran out of its cycle
 * budget in the screen code (the plain build runs, as Aurora's does). */
#include <stdint.h>
#include "zvis.h"
#include "slotprb_art.h"

extern unsigned int _Fx_SFX_SlotPrb_Info[];

#define MAGIC   0x534C5052u                    /* 'SLPR' */
#define FXID    448u
#define SLOT0   0x11F03000u                    /* slot state blocks (MIDISTOMP os-reverse-engineering.md) */
#define SLOTSZ  212u
#define FXIDS   0xC009BF58u                    /* OS slot records, 44 B, effect ID word at +4 (zvis.h) */
#define NSLOT   6u
#define COLS    32u
#define ROWS    10u
#define NONE    0xFFu

enum { R_OK, R_SELF, R_PARAMS, R_NOTOURS, R_RANGE };

typedef struct {
    unsigned magic, fw, line;
    unsigned tslot, tknob, writing, reason;
    unsigned held, lost;
    float base, wrote, ph;
    char text[ROWS][COLS];
    ZvState z;
} St;

static const unsigned P10[7] = { 1000000u, 100000u, 10000u, 1000u, 100u, 10u, 1u };

/* zv_in_ram as a macro: called from here, the emulator build kept an out-of-line copy of it. */
#define PRB_IN_RAM(a) (((a) >= 0xC0000000u && (a) < 0xC8000000u) || ((a) >= 0x11800000u && (a) < 0x11840000u) \
                       || ((a) >= 0x11F00000u && (a) < 0x11F08000u))     /* DDR, L2, L1D (the slot blocks' own memory) */
#define prb_ok_ptr(a) ((a) && ((a) & 3u) == 0u && PRB_IN_RAM(a))

ZV_INLINE(prb_knob)
static inline unsigned prb_knob(float raw, unsigned max)
{
    int v = (int)(zoom_param_norm01(raw, 0.0f) * 100.0f + 0.5f);
    if (v < 0) v = 0;
    return (unsigned)v > max ? max : (unsigned)v;
}

ZV_INLINE(prb_letter)
static inline int prb_letter(unsigned b) { return (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9'); }

/* The slot's arena magic if it is 4 letters/digits (ours), else 0. Our effects keep
 * it in the first word of their state: at the arena's start (Horizon, Aurora) or
 * at the start rounded up to 8 bytes (Ring, Scope, Spectrum). */
ZV_INLINE(prb_word_ok)
static inline int prb_word_ok(unsigned m)
{
    return prb_letter(m >> 24) && prb_letter((m >> 16) & 255u) && prb_letter((m >> 8) & 255u) && prb_letter(m & 255u);
}

ZV_INLINE(prb_magic)
static inline unsigned prb_magic(unsigned s)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    unsigned d = blk[3], a, m;
    if (!prb_ok_ptr(d)) return 0u;
    a = ZV_U32(d);
    if (!prb_ok_ptr(a)) return 0u;
    m = ZV_U32(a);
    if (prb_word_ok(m)) return m;
    if (a & 7u) { m = ZV_U32(a + 4u); if (prb_word_ok(m)) return m; }
    return 0u;
}

/* ------------------------------------------------------------ text */
ZV_INLINE(prb_str)
static inline void prb_str(St *st, unsigned r, unsigned c, const char *s)
{
    while (*s && c < COLS) st->text[r][c++] = *s++;
}

ZV_INLINE(prb_hex)
static inline void prb_hex(St *st, unsigned r, unsigned c, unsigned v, unsigned n)
{
    unsigned i;
    for (i = 0; i < n && c + i < COLS; ++i) {
        unsigned d = (v >> (4u * (n - 1u - i))) & 15u;
        st->text[r][c + i] = (char)(d < 10u ? '0' + d : 'A' + d - 10u);
    }
}

ZV_INLINE(prb_dec)
static inline void prb_dec(St *st, unsigned r, unsigned c, unsigned v, unsigned n)
{
    unsigned i;
    if (v >= P10[6u - n]) v = P10[6u - n] - 1u;              /* n digits: cap at 9..9 (P10[6 - n] = 10^n) */
    for (i = 7u - n; i < 7u; ++i) {
        unsigned d = 0;
        while (v >= P10[i]) { v -= P10[i]; ++d; }
        if (c < COLS) st->text[r][c++] = (char)('0' + d);
    }
}

/* A knob value in 4 characters: .500, 1.00, 50.0, 1234 or ---- . */
ZV_INLINE(prb_par)
static inline void prb_par(St *st, unsigned r, unsigned c, float v)
{
    unsigned m;
    if (!(v >= 0.0f) || !(v < 9999.5f)) { prb_str(st, r, c, "----"); return; }
    if (v < 0.9995f) { m = (unsigned)(int)(v * 1000.0f + 0.5f); st->text[r][c] = '.'; prb_dec(st, r, c + 1u, m, 3u); return; }
    if (v < 9.995f) { m = (unsigned)(int)(v * 100.0f + 0.5f); prb_dec(st, r, c, m, 3u); st->text[r][c + 3u] = st->text[r][c + 2u];
                      st->text[r][c + 2u] = st->text[r][c + 1u]; st->text[r][c + 1u] = '.'; return; }
    if (v < 99.95f) { m = (unsigned)(int)(v * 10.0f + 0.5f); prb_dec(st, r, c, m, 3u); st->text[r][c + 3u] = st->text[r][c + 2u];
                      st->text[r][c + 2u] = '.'; return; }
    prb_dec(st, r, c, (unsigned)(int)(v + 0.5f), 4u);
}

ZV_INLINE(prb_fidx)
static inline unsigned prb_fidx(char ch)
{
    if (ch >= '0' && ch <= '9') return 1u + (unsigned)(ch - '0');
    if (ch >= 'A' && ch <= 'Z') return 11u + (unsigned)(ch - 'A');
    if (ch == '.') return 37u;
    if (ch == '-') return 38u;
    if (ch == '+') return 39u;
    return 0u;
}

ZV_INLINE(prb_draw)
static inline void prb_draw(St *st, unsigned r, unsigned c0, unsigned c1)
{
    unsigned c, x, y;
    for (c = c0; c < c1; ++c) {
        const unsigned char *g = &PRB_FONT[3u * prb_fidx(st->text[r][c])];
        for (x = 0; x < 3u; ++x)
            for (y = 0; y < 5u; ++y)
                if ((g[x] >> y) & 1u) zv_px(&st->z, (int)(4u * c + x), (int)(2u + 6u * r + y), 1);
    }
}

/* The screen's text, a part per callback (prb_step): the header, then one slot row each, then the test rows. */
ZV_INLINE(prb_head)
static inline void prb_head(St *st, const uintptr_t *ctx)
{
    unsigned r, c, own = (unsigned)ctx[0];
    for (r = 0; r < ROWS; ++r) for (c = 0; c < COLS; ++c) st->text[r][c] = ' ';
    prb_str(st, 0, 0, "SLOTPRB");
    prb_str(st, 0, 9, st->fw ? "FW OK" : "FW NO");
    if (!st->fw) { prb_str(st, 2, 0, "NOT MS-70CDR 2.10"); prb_str(st, 3, 0, "READS NOTHING"); return; }
    prb_str(st, 0, 16, "SELF");
    if (own < NSLOT) st->text[0][21] = (char)('1' + own); else prb_str(st, 0, 21, "-");
    prb_str(st, 1, 0, "CTX");
    prb_hex(st, 1, 4, (unsigned)(uintptr_t)ctx, 8u);
    prb_str(st, 1, 13, own < NSLOT && (unsigned)(uintptr_t)ctx == SLOT0 + SLOTSZ * own ? "OK" : "NO");
}

ZV_INLINE(prb_slot)
static inline void prb_slot(St *st, const uintptr_t *ctx, unsigned s)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    unsigned p, m, r = 2u + s;
    if (!st->fw) return;
    p = blk[1]; m = prb_magic(s);
    if (s == (unsigned)ctx[0]) st->text[r][0] = '+';
    st->text[r][1] = (char)('1' + s);
    prb_hex(st, r, 6, ZV_U32(FXIDS + 44u * s + 4u), 8u);
    if (m) { st->text[r][15] = (char)(m >> 24); st->text[r][16] = (char)((m >> 16) & 255u);
             st->text[r][17] = (char)((m >> 8) & 255u); st->text[r][18] = (char)(m & 255u); }
    else prb_str(st, r, 15, "----");
    if (!prb_ok_ptr(p)) { prb_str(st, r, 20, "NO PARAMS"); return; }
    prb_str(st, r, 3, *(const volatile float *)(uintptr_t)p >= 0.5f ? "ON" : "--");
    prb_par(st, r, 20, ((const volatile float *)(uintptr_t)p)[5]);
    prb_par(st, r, 25, ((const volatile float *)(uintptr_t)p)[6]);
}

ZV_INLINE(prb_test_rows)
static inline void prb_test_rows(St *st)
{
    if (!st->fw) return;
    prb_str(st, 8, 0, "TEST");
    if (st->tslot == NONE) { prb_str(st, 8, 5, "OFF"); }
    else {
        st->text[8][5] = 'S'; st->text[8][6] = (char)('1' + st->tslot);
        st->text[8][8] = 'K'; st->text[8][9] = (char)('0' + st->tknob);
        if (st->reason == R_SELF) prb_str(st, 8, 11, "REFUSED SELF");
        else if (st->reason == R_PARAMS) prb_str(st, 8, 11, "REFUSED NO PARAMS");
        else if (st->reason == R_NOTOURS) prb_str(st, 8, 11, "REFUSED NOT OURS");
        else if (st->reason == R_RANGE) prb_str(st, 8, 11, "REFUSED RANGE");
        else { prb_str(st, 8, 11, "B"); prb_par(st, 8, 13, st->base); prb_str(st, 8, 18, "N"); prb_par(st, 8, 20, st->wrote); }
    }
    prb_str(st, 9, 0, "HELD"); prb_dec(st, 9, 5, st->held, 6u);
    prb_str(st, 9, 13, "LOST"); prb_dec(st, 9, 18, st->lost, 6u);
}

/* The target's knob value, or 0 with st->reason set when it must not be touched. */
ZV_INLINE(prb_target)
static inline volatile float *prb_target(St *st, const uintptr_t *ctx, unsigned s, unsigned k)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    unsigned p;
    volatile float *v;
    if (s == (unsigned)ctx[0]) { st->reason = R_SELF; return 0; }
    p = blk[1];
    if (!prb_ok_ptr(p)) { st->reason = R_PARAMS; return 0; }
    if (!prb_magic(s)) { st->reason = R_NOTOURS; return 0; }
    v = (volatile float *)(uintptr_t)p + 4u + k;
    if (!(*v >= 0.0f && *v <= 1.0f)) { st->reason = R_RANGE; return 0; }
    st->reason = R_OK;
    return v;
}

ZV_INLINE(prb_restore)
static inline void prb_restore(St *st, const uintptr_t *ctx)
{
    if (st->writing) {
        volatile float *v = prb_target(st, ctx, st->tslot, st->tknob);
        if (v && *v == st->wrote) *v = st->base;   /* untouched since: put the knob's value back */
    }
    st->writing = 0;
}

#pragma CODE_SECTION(Fx_SFX_SlotPrb, ".audio")
void Fx_SFX_SlotPrb(uintptr_t *ctx)
{
    float *params = (float *)ctx[1];
    uintptr_t *desc = (uintptr_t *)ctx[3];
    unsigned int *magic_src = (unsigned int *)ctx[12];
    unsigned int *magic_dst = *(unsigned int **)ctx[11];
    unsigned int *info = _Fx_SFX_SlotPrb_Info;
    uintptr_t base, end;
    St *st;
    unsigned r;
    int visible;
    *magic_dst = *magic_src;
    if (!desc) return;
    base = desc[0]; end = desc[1];
    if (!base || end <= base) return;
    base += (8u - (base & 7u)) & 7u;
    if (end - base < sizeof(St)) return;
    st = (St *)base;
    if (st->magic != MAGIC) {
        st->magic = MAGIC; st->line = 0; st->tslot = NONE; st->tknob = 1; st->writing = 0; st->reason = R_OK;
        st->held = 0; st->lost = 0; st->base = 0.0f; st->wrote = 0.0f; st->ph = 0.0f;
        st->fw = zv_fw_ok() == ZV_FW_MS70 ? 1u : 0u;
        zv_init(&st->z, FXID, info);
        return;
    }

    /* ---- the write test */
    if (st->fw) {
        unsigned want = params[0] >= 0.5f ? prb_knob(params[5], 6u) : 0u;
        unsigned k = prb_knob(params[6], 9u);
        if (k < 1u) k = 1u;
        if (st->writing && (want != st->tslot + 1u || k != st->tknob)) prb_restore(st, ctx);
        if (!want) { st->tslot = NONE; }
        else {
            volatile float *v = prb_target(st, ctx, want - 1u, k);
            if (!st->writing || st->tslot != want - 1u || st->tknob != k) { st->held = 0; st->lost = 0; st->ph = 0.0f; }
            st->tslot = want - 1u; st->tknob = k;
            if (!v) st->writing = 0;
            else {
                float cur = *v, rate = zoom_param_norm01(params[7], 0.3f), tri, out;
                if (!st->writing) { st->base = cur; st->writing = 1; }
                else if (cur == st->wrote) st->held++;
                else { st->lost++; st->base = cur; }     /* someone else set it: the knob, or the firmware */
                /* A dip from the knob's value to 0 and back: 8 s at Rate 0 .. 0.25 s at 100
                 * (5512.5 callbacks a second: 2 / (8 s x 5512.5) = 4.535e-5 of phase per callback). */
                st->ph += 4.535e-5f * (1.0f + 31.0f * rate * rate);
                if (st->ph >= 2.0f) st->ph -= 2.0f;
                tri = st->ph < 1.0f ? st->ph : 2.0f - st->ph;
                out = st->base * (1.0f - tri);
                *v = out; st->wrote = out;
            }
        }
    }

    /* ---- the screen, in steps of at most a few thousand cycles: text (8 steps), then
     * 8 characters a step (40 steps), then zvis encodes and shows it */
    visible = zv_visible(&st->z, ctx);
    zv_service(&st->z, info, visible);
    if (!visible || st->z.phase != ZV_IDLE) { st->line = 0; return; }
    if (st->line == 0u) {
        if (st->fw) st->fw = zv_fw_ok() == ZV_FW_MS70 ? 1u : 0u;
        prb_head(st, ctx);
    } else if (st->line <= NSLOT) prb_slot(st, ctx, st->line - 1u);
    else if (st->line == NSLOT + 1u) {
        prb_test_rows(st);
        for (r = 0; r < 1024u; ++r) st->z.frame[r] = 0;   /* white */
    } else {
        unsigned j = st->line - (NSLOT + 2u);              /* 0 .. 4 x ROWS - 1 */
        prb_draw(st, j >> 2, 8u * (j & 3u), 8u * (j & 3u) + 8u);
    }
    if (++st->line >= NSLOT + 2u + 4u * ROWS) { zv_submit(&st->z); st->line = 0; }
}
