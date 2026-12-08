/* LFO: moves one knob of one of this project's effects in another slot, with no
 * editor connected (MS-70CDR 2.10 and MIDISTOMP).
 *
 * Audio passes through untouched. Every callback it works out the wave and
 * writes the target knob's new value straight into that slot's knob storage,
 * which the target reads on its next callback. How it finds and trusts a slot:
 *
 *   - Slot blocks: 0x11F03000 + 212 x slot is each slot's ctx, word 1 its knob
 *     storage (params), word 3 its arena (MIDISTOMP's reverse engineering,
 *     confirmed on a pedal by src/hardware_probes/slotprb, 2026-12-02).
 *   - Ours only: the OS's slot record (0xC009BF58 + 44 x slot, +4, as zvis.h
 *     reads it) must hold an effect ID from LFO_TG_FX (build.py's table of our
 *     effects that store a knob as value x 0.01), AND that slot's state must
 *     carry the effect's tag in one of its first 8 words. A Zoom effect never
 *     matches, so it is never written to; Zoom's own edit code, which froze the
 *     pedal when called from audio (MIDISTOMP's notes), is never called.
 *   - The knob's own position is the centre (Mid) or the start (Up, Down). A
 *     value there that isn't the last one written means you turned the knob or
 *     loaded a patch: it becomes the new position. Slot Off, another Slot or
 *     Knob, or the LFO switched off puts the knob back where it was.
 *   - Values stay between 0 and the knob's maximum (LFO_TG_MAX x 0.01).
 *   - Quant snaps the movement to a scale, counted in the knob's own steps from
 *     its position (the root): on Osc's Note a step is a semitone, so the note
 *     you set is the key. A note past the knob's range takes the nearest one of
 *     the scale inside it.
 *
 * Sync reads MIDISTOMP's transport block (docs/MIDISTOMP-TRANSPORT.md): locked
 * to the clock count while MIDI clock runs, at the tempo word otherwise, and
 * the Rate knob without MIDISTOMP.
 *
 * Rules as in ../common/zvis.h: one .audio function, everything force-inlined,
 * no writable statics, no RTS helpers (no division, no switch); firmware memory
 * is read only after zv_fw_ok() says MS-70CDR 2.10. */
#include <stdint.h>
#include "zvis.h"
#include "lfo_params.h"
#include "lfo_art.h"

extern unsigned int _Fx_DLY_LFO_Info[];

/* Test stages (build.py LFO_STAGE=n, default 2): 0 = the file only, the code returns at once;
 * 1 = the wave and the screen, but no reads of the pedal's memory (as on other firmware); 2 = all. */
#ifndef LFO_STAGE
#define LFO_STAGE 2
#endif
/* Screen pace: zvis shows a frame every 184 callbacks (~30 a second), or every 1100 (~5) on
 * MIDISTOMP, where 30 starved the pedal's buttons (LFO's stage 1 test, 2026-12-02; ZV_GAP_MST).
 * LFO_FRAME_CBS adds a wait of its own after each frame (test builds). LFO_NOSCREEN: no screen. */
#ifndef LFO_FRAME_CBS
#define LFO_FRAME_CBS 0u
#endif
#define LFO_MAGIC   0x4C464F31u                    /* 'LFO1' */
#define LFO_VERSION 2u
#define LFO_FXID    425u
#define SLOT0       0x11F03000u
#define SLOTSZ      212u
#define FXIDS       0xC009BF58u                    /* zvis.h zv_fws[0].fxids (0xC00EE748 is its slot map) */
#define TRANSPORT   0x1181FF00u
#define TR_MAGIC    0x5A4D5401u
#define NSLOT       6u
#define NONE        0xFFu
#define TOP         14                             /* the plot: rows TOP..BOT, columns 1..126 */
#define BOT         34
#define HIST        126u
/* The knob moves every TICK-th callback (1378 a second): with Horizon in the chain, whose 330 KB of
 * delay lines keep the cache cold, LFO's and ADSR's per-callback reads crackled (2026-12-02). */
#define TICK        4u
#define TICKF       4.0f
#define RECHECK     1024u                          /* updates between full checks of a slot that passed one */

#define LFO_IN_RAM(a) (((a) >= 0xC0000000u && (a) < 0xC8000000u) || ((a) >= 0x11800000u && (a) < 0x11840000u) \
                       || ((a) >= 0x11F00000u && (a) < 0x11F08000u))
#define LFO_OK_PTR(a) ((a) && ((a) & 3u) == 0u && LFO_IN_RAM(a))

enum { ST_OK, ST_OFF, ST_SELF, ST_NOTOURS, ST_NOKNOB, ST_RANGE, ST_FW };

typedef struct {
    uint32_t magic, version;
    uint32_t fw;                    /* MS-70CDR 2.10: firmware reads allowed */
    uint32_t tslot, tknob, tidx;    /* the knob being moved: slot 0-5, knob 1-9, target table index */
    uint32_t writing;               /* 1 = a value of ours is in that knob */
    uint32_t status, sslot;         /* what the header says, and about which slot */
    uint32_t rng, seg, hpos, step, idle;
    uint32_t tempo, bpm100;         /* the header: 1 = synced to a tempo, its BPM x 100 */
    uint32_t clk, starts, cbs;      /* the transport: clock count, Starts, callbacks since the count moved */
    uint32_t dfx, dw;               /* NOT OURS: the slot record's ID word and the arena's first word, shown */
    uint32_t tick;                  /* callbacks, for TICK */
    uint32_t cslot, cfx, cidx, cage;/* the last slot that passed the full check: its ID word, table index, updates left */
    float base, wrote, range;       /* the knob's own value, the value written last, its maximum */
    float ph, ra, rb, u;            /* phase 0..1, random from / to, the plot's value 0..1 */
    unsigned char hist[HIST];       /* the plot: y per point, oldest at hpos */
    unsigned char ln[64];           /* the header: two lines of 32 font indices */
    ZvState z;
} LfoState;

ZV_INLINE(lfo_knob)
static inline uint32_t lfo_knob(float raw, uint32_t max)
{
    int v = (int)(zoom_param_norm01(raw, 0.0f) * 100.0f + 0.5f);
    if (v < 0) v = 0;
    return (uint32_t)v > max ? max : (uint32_t)v;
}

/* sin(2 pi p), p in 0..1, parabola plus one correction (error ~0.001). */
ZV_INLINE(lfo_sin)
static inline float lfo_sin(float p)
{
    float x = 1.0f - 2.0f * p;                     /* sin(2 pi p) = sin(pi x) */
    float ax = x < 0.0f ? -x : x;
    float y = 4.0f * x * (1.0f - ax);
    float ay = y < 0.0f ? -y : y;
    return y + 0.225f * (y * ay - y);
}

/* 1/x (x > 0), without the RTS divide. */
ZV_INLINE(lfo_rcp)
static inline float lfo_rcp(float x)
{
#ifdef __TI_COMPILER_VERSION__
    float y = _rcpsp(x);
    y = y * (2.0f - x * y);
    return y * (2.0f - x * y);
#else
    return 1.0f / x;
#endif
}

ZV_INLINE(lfo_rand)
static inline float lfo_rand(LfoState *st)
{
    uint32_t r = st->rng;
    r ^= r << 13; r ^= r >> 17; r ^= r << 5;
    st->rng = r;
    return (float)(int)(r >> 9) * (2.0f / 8388608.0f) - 1.0f;   /* -1 .. 1 */
}

/* The knob's new value with Quant on: base (the knob's position, the root) plus the offset d x r (r: the
 * knob's maximum, in storage units of a step x 0.01), moved to the nearest note of the scale `mask` (bit n:
 * n semitones above the root; bit 0 always set) inside 0 .. r, counted in steps. A tie goes down. The root
 * itself is inside, and a scale has a root every 12 steps, so the nearest note is at most 11 steps away. */
ZV_INLINE(lfo_quant)
static inline float lfo_quant(float base, float d, float r, uint32_t mask)
{
    float of = d * r * 100.0f;
    int b = (int)(base * 100.0f + 0.5f), lo = -b, hi = (int)(r * 100.0f + 0.5f) - b;
    int t = (int)(of + (of < 0.0f ? -0.5f : 0.5f)), j, x, m;
    if (t > hi) t = hi;
    if (t < lo) t = lo;
    for (j = 0; j < 12; ++j) {
        x = t - j;                                     /* below first, so a tie goes down */
        if (x >= lo) { m = x + 120; m -= 12 * (int)((float)m * 0.083333336f + 1e-4f); if ((mask >> m) & 1u) break; }
        x = t + j;
        if (x <= hi) { m = x + 120; m -= 12 * (int)((float)m * 0.083333336f + 1e-4f); if ((mask >> m) & 1u) break; }
    }
    return base + (float)x * 0.01f;
}

/* The wave, -1 .. 1. */
ZV_INLINE(lfo_wave)
static inline float lfo_wave(const LfoState *st, uint32_t shape)
{
    float p = st->ph, t;
    if (shape == 0u) return lfo_sin(p);
    if (shape == 1u) return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p;
    if (shape == 2u) return 2.0f * p - 1.0f;
    if (shape == 3u) return 1.0f - 2.0f * p;
    if (shape == 4u) return p < 0.5f ? 1.0f : -1.0f;
    if (shape == 5u) return st->ra;
    t = p * p * (3.0f - 2.0f * p);
    return st->ra + (st->rb - st->ra) * t;
}

/* Index of our effect in slot s, or NONE (st->status says why). */
ZV_INLINE(lfo_find)
static inline uint32_t lfo_find(LfoState *st, uint32_t s, uint32_t own)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    uint32_t fx, i, d, a, w;
    if (s == own) { st->status = ST_SELF; return NONE; }
    st->dfx = ZV_U32(FXIDS + 44u * s + 4u);
    st->dw = LFO_OK_PTR(blk[3]) && LFO_OK_PTR(ZV_U32(blk[3])) ? ZV_U32(ZV_U32(blk[3])) : 0u;
    fx = st->dfx & 0xFFFFu;
    for (i = 0; i < LFO_NT; ++i) if (LFO_TG_FX[i] == fx) break;
    if (i >= LFO_NT || !LFO_OK_PTR(blk[1])) { st->status = ST_NOTOURS; return NONE; }
    d = blk[3];
    if (!LFO_OK_PTR(d)) { st->status = ST_NOTOURS; return NONE; }
    a = ZV_U32(d);
    if (!LFO_OK_PTR(a)) { st->status = ST_NOTOURS; return NONE; }
    for (w = 0; w < 8u; ++w) if (ZV_U32(a + 4u * w) == LFO_TG_TAG[i]) break;
    if (w >= 8u) { st->status = ST_NOTOURS; return NONE; }
    return i;
}

/* The knob's storage in slot s if it may be written (st->range set), else 0. */
ZV_INLINE(lfo_target)
static inline volatile float *lfo_target(LfoState *st, uint32_t s, uint32_t k, uint32_t own, uint32_t *idx)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    volatile float *v;
    uint32_t i, word = s != own ? ZV_U32(FXIDS + 44u * s + 4u) : 0u;
    float r;
    /* The full check (lfo_find: the ID in the slot record, then the effect's tag in its state) when the slot
     * or its ID word changed, and every RECHECK updates; in between, the ID word alone. */
    if (s == st->cslot && word == st->cfx && st->cage && LFO_OK_PTR(blk[1])) { i = st->cidx; st->cage--; }
    else {
        i = lfo_find(st, s, own);
        st->cslot = i == NONE ? NONE : s; st->cfx = word; st->cidx = i; st->cage = RECHECK;
    }
    *idx = i;
    if (i == NONE) return 0;
    if (k > LFO_TG_NK[i]) { st->status = ST_NOKNOB; return 0; }
    r = (float)(int)LFO_TG_MAX[9u * i + k - 1u] * 0.01f;
    v = (volatile float *)(uintptr_t)blk[1] + 4u + k;
    if (!(*v >= 0.0f && *v <= r + 1e-6f)) { st->status = ST_RANGE; return 0; }
    st->status = ST_OK;
    st->range = r;
    return v;
}

/* MIDISTOMP's transport: 1 and the BPM x 100 (and *run, *clk) if present and consistent. */
ZV_INLINE(lfo_transport)
static inline int lfo_transport(uint32_t *bpm100, uint32_t *run, uint32_t *clk, uint32_t *starts)
{
    uint32_t q0, q1, b, r, c, s;
    if (ZV_U32(TRANSPORT) != TR_MAGIC) return 0;
    q0 = ZV_U32(TRANSPORT + 4u);
    r = ZV_U32(TRANSPORT + 8u); s = ZV_U32(TRANSPORT + 12u); c = ZV_U32(TRANSPORT + 16u); b = ZV_U32(TRANSPORT + 20u);
    q1 = ZV_U32(TRANSPORT + 4u);
    if ((q0 & 1u) || q0 != q1 || b < 2000u || b > 99900u) return 0;   /* being written, or no sane tempo: next callback */
    *bpm100 = b; *run = r; *clk = c; *starts = s;
    return 1;
}

/* ---------------------------------------------------------------- header */
ZV_INLINE(lfo_put)
static inline uint32_t lfo_put(unsigned char *ln, uint32_t cell, const unsigned char *s, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n && cell < 64u; ++i) ln[cell++] = s[i];
    return cell;
}

ZV_INLINE(lfo_hex)
static inline void lfo_hex(unsigned char *ln, uint32_t cell, uint32_t v)
{
    uint32_t i, d;
    for (i = 0; i < 8u; ++i) {
        d = (v >> (28u - 4u * i)) & 15u;
        ln[cell + i] = (unsigned char)(d < 10u ? 1u + d : 11u + d - 10u);
    }
}

ZV_INLINE(lfo_header)
static inline void lfo_header(LfoState *st, uint32_t shape, uint32_t sync, uint32_t rate, uint32_t quant)
{
    unsigned char *ln = st->ln;
    uint32_t i, c;
    for (i = 0; i < 64u; ++i) ln[i] = 0;
    lfo_put(ln, 0, LFO_T_LFO, 3u);
    lfo_put(ln, 27, &LFO_SHAPE_TXT[5u * shape], 5u);
    if (st->status == ST_FW) { lfo_put(ln, 4, LFO_T_FW, sizeof LFO_T_FW); }
    else if (st->status == ST_OFF) { lfo_put(ln, 4, LFO_T_OFF, sizeof LFO_T_OFF); }
    else {
        ln[4] = 29u;                                   /* 'S' */
        ln[5] = (unsigned char)(2u + st->sslot);       /* digit sslot + 1 */
        if (st->status == ST_SELF) lfo_put(ln, 7, LFO_T_SELF, sizeof LFO_T_SELF);
        else if (st->status == ST_NOTOURS) {         /* and what was read: ID word, arena's first word */
            lfo_put(ln, 7, LFO_T_NOTOURS, sizeof LFO_T_NOTOURS);
            ln[32] = 19u; ln[33] = 14u;                /* 'I' 'D' */
            lfo_hex(ln, 35, st->dfx);
            ln[44] = 33u;                              /* 'W' */
            lfo_hex(ln, 46, st->dw);
        }
        else {
            lfo_put(ln, 7, &LFO_TG_NAME[10u * st->tidx], 10u);
            ln[32] = 21u;                              /* 'K' */
            ln[33] = (unsigned char)(1u + st->tknob);
            if (st->status == ST_NOKNOB) lfo_put(ln, 35, LFO_T_NOKNOB, sizeof LFO_T_NOKNOB);
            else if (st->status == ST_RANGE) lfo_put(ln, 35, LFO_T_RANGE, sizeof LFO_T_RANGE);
            else {
                lfo_put(ln, 35, &LFO_TG_KNOB[5u * (9u * st->tidx + st->tknob - 1u)], 5u);
                if (quant) lfo_put(ln, 41, &LFO_QUANT_TXT[5u * quant], 5u);   /* the scale */
            }
        }
    }
    /* line 2, right: the rate, or the sync and its BPM */
    if (!sync) { lfo_put(ln, 58, &LFO_RATE_TXT[6u * rate], 6u); return; }
    c = lfo_put(ln, 50, &LFO_SYNC_TXT[4u * sync], 4u) + 1u;
    if (!st->tempo) { lfo_put(ln, c, LFO_T_NOTEMPO, sizeof LFO_T_NOTEMPO); return; }
    {
        uint32_t bpm = (uint32_t)(int)((float)(int)st->bpm100 * 0.01f + 0.5f), d, p;
        for (i = 0; i < 3u; ++i) {
            p = i == 0u ? 100u : (i == 1u ? 10u : 1u);
            d = 0;
            while (bpm >= p) { bpm -= p; ++d; }
            if (d || i == 2u || ln[c - 1u] != 0u) ln[c] = (unsigned char)(1u + d);
            ++c;
        }
        lfo_put(ln, c, LFO_T_BPM, 3u);
    }
}

#pragma CODE_SECTION(Fx_DLY_LFO, ".audio")
void Fx_DLY_LFO(uintptr_t *ctx)
{
    float *params = (float *)ctx[1];
    uintptr_t *desc = (uintptr_t *)ctx[3];
    unsigned int *magic_src = (unsigned int *)ctx[12];
    unsigned int *magic_dst = *(unsigned int **)ctx[11];
    unsigned int *info = _Fx_DLY_LFO_Info;
    uint32_t own = (uint32_t)ctx[0], i;
    uintptr_t base, end;
    LfoState *st;
    *magic_dst = *magic_src;
#if LFO_STAGE == 0
    (void)params; (void)desc; (void)info; (void)own; (void)i; (void)base; (void)end; (void)st;
    return;
#endif
    if (!desc) return;
    base = desc[0]; end = desc[1];
    if (!base || end <= base) return;
    base += (8u - (base & 7u)) & 7u;
    if (end - base < sizeof(LfoState)) return;
    st = (LfoState *)base;
    if (st->magic != LFO_MAGIC || st->version != LFO_VERSION) {
        st->magic = LFO_MAGIC; st->version = LFO_VERSION;
        st->fw = LFO_STAGE >= 2 && zv_fw_ok() == ZV_FW_MS70 ? 1u : 0u;
        st->tslot = NONE; st->tknob = 1u; st->tidx = NONE; st->writing = 0;
        st->status = ST_OFF; st->sslot = 0; st->rng = 0x2545F491u; st->seg = 0; st->hpos = 0; st->step = 0; st->idle = 0;
        st->tempo = 0; st->bpm100 = 12000u; st->clk = 0; st->starts = 0; st->cbs = 0;
        st->tick = 0; st->cslot = NONE; st->cfx = 0; st->cidx = NONE; st->cage = 0;
        st->base = 0.0f; st->wrote = 0.0f; st->range = 1.0f;
        st->ph = 0.0f; st->ra = 0.0f; st->rb = 0.0f; st->u = 0.5f;
        for (i = 0; i < HIST; ++i) st->hist[i] = (unsigned char)((TOP + BOT) / 2);
        zv_init(&st->z, LFO_FXID, info);
        return;
    }
    if ((++st->tick & (TICK - 1u)) != 0u && st->step == 0u && st->z.phase == ZV_IDLE) {
        if ((int)st->z.since < (int)ZV_GAP) st->z.since++;          /* between updates, nothing being drawn: */
        return;                                                       /* zvis's frame clock, as zv_service keeps it */
    }
    {
        int modtick = (st->tick & (TICK - 1u)) == 0u;
        int on = params[0] >= 0.5f;
        uint32_t slot = lfo_knob(params[LFO_SLOT_SLOT], 6u);
        uint32_t k = lfo_knob(params[LFO_KNOB_SLOT], 8u) + 1u;
        float depth = zoom_param_norm01(params[LFO_DEPTH_SLOT], LFO_DEPTH_DEFAULT_NORM);
        uint32_t rate = lfo_knob(params[LFO_RATE_SLOT], 100u);
        uint32_t shape = lfo_knob(params[LFO_SHAPE_SLOT], 6u);
        uint32_t sync = lfo_knob(params[LFO_SYNC_SLOT], 11u);
        uint32_t mode = lfo_knob(params[LFO_MODE_SLOT], 2u);
        uint32_t quant = lfo_knob(params[LFO_QUANT_SLOT], LFO_NQ - 1u);
        float ph = st->ph, w, d;
        int wrapped = 0;
        if (!modtick) { if (!on) { st->step = 0; return; } goto screen; }   /* mid-drawing: only the screen */

        /* ---- the phase */
        st->tempo = 0;
        if (sync && st->fw) {
            uint32_t bpm100, run, clk, starts;
            if (lfo_transport(&bpm100, &run, &clk, &starts)) {
                st->tempo = 1u; st->bpm100 = bpm100;
                if (run && clk >= 1u) {                /* locked to the clock: the bar decides the phase */
                    float pos, np;
                    if (clk != st->clk || starts != st->starts) { st->clk = clk; st->starts = starts; st->cbs = 0; }
                    else st->cbs++;
                    pos = (float)st->cbs * (float)(int)bpm100 * (7.2562358e-7f * TICKF);   /* clocks since the last one */
                    if (pos > 0.999f) pos = 0.999f;
                    pos = ((float)(int)(clk - 1u) + pos) * LFO_SYNC_C[sync];
                    np = pos - (float)(int)pos;
                    wrapped = np < ph;
                    ph = np;
                } else {
                    ph += (float)(int)bpm100 * LFO_SYNC_K[sync] * TICKF;
                }
            } else ph += LFO_RATE_INC[rate] * TICKF;
        } else ph += LFO_RATE_INC[rate] * TICKF;
        if (ph >= 1.0f) { ph -= 1.0f; wrapped = 1; }
        if (wrapped) { st->ra = st->rb; st->rb = lfo_rand(st); }
        st->ph = ph;
        w = lfo_wave(st, shape);
        d = mode == 0u ? 0.5f * depth * w : (mode == 1u ? 1.0f : -1.0f) * depth * 0.5f * (w + 1.0f);

        /* ---- the knob: one target check a callback (each call site is a copy of it: keep one) */
        {
            uint32_t want = !st->fw || !on || !slot ? NONE : slot - 1u, idx = NONE;
            int moving = st->writing && (want != st->tslot || k != st->tknob);   /* put the old knob back first */
            uint32_t ts = moving ? st->tslot : want, tk = moving ? st->tknob : k;
            volatile float *v = ts != NONE ? lfo_target(st, ts, tk, own, &idx) : (volatile float *)0;
            if (moving) {                              /* off, Slot Off, or another Slot or Knob */
                if (v && idx == st->tidx && *v == st->wrote) *v = st->base;   /* untouched since: put it back */
                st->writing = 0;
                st->u = 0.5f + 0.5f * w;
            } else if (want == NONE) {
                st->status = st->fw ? ST_OFF : ST_FW;
                st->u = 0.5f + 0.5f * w;
            } else {
                if (st->writing && idx != st->tidx) st->writing = 0;   /* another effect there now: it has its own values */
                st->sslot = ts; st->tslot = ts; st->tknob = tk; st->tidx = idx;
                if (!v) { st->writing = 0; st->u = 0.5f + 0.5f * w; }
                else {
                    float cur = *v, out, r = st->range;
                    if (!st->writing || cur != st->wrote) { st->base = cur; st->writing = 1u; }  /* the knob, a patch load, or a start */
                    out = quant ? lfo_quant(st->base, d, r, LFO_Q_MASK[quant]) : st->base + d * r;
                    if (out < 0.0f) out = 0.0f;
                    if (out > r) out = r;
                    *v = out; st->wrote = out;
                    st->u = r > 0.0f ? out * lfo_rcp(r) : 0.0f;
                }
            }
        }
        if (!on) { st->step = 0; return; }             /* off: the knob went back, the screen rests */

        /* ---- the plot's history: a point every 1/63 of a cycle, so two cycles fill the screen */
        {
            uint32_t sg = (uint32_t)(int)(ph * 63.0f);
            if (sg != st->seg) {
                float u = st->u;
                st->seg = sg;
                if (u < 0.0f) u = 0.0f;
                if (u > 1.0f) u = 1.0f;
                st->hist[st->hpos] = (unsigned char)(BOT - (int)(u * (float)(BOT - TOP) + 0.5f));
                st->hpos = st->hpos + 1u >= HIST ? 0u : st->hpos + 1u;
            }
        }

        /* ---- the screen, a small piece a callback: background, header, then the plot 16 columns a step */
screen:;
#ifndef LFO_NOSCREEN
        {
            int visible = zv_visible(&st->z, (const uintptr_t *)ctx);
            if (zv_service(&st->z, info, visible)) st->idle = 0;          /* a frame was shown */
            if (!visible) { st->step = 0; return; }
            if (st->z.phase != ZV_IDLE) return;
            if (st->step == 0u && st->idle < LFO_FRAME_CBS) { st->idle++; return; }
            if (st->step == 0u) {
                for (i = 0; i < 512u; ++i) {
                    st->z.frame[i] = (unsigned char)((i >> 7) == 1u ? 0x10u : 0u);   /* the header's rule, row 12 */
                    st->z.frame[512u + i] = LFO_BG[i];
                }
                st->step = 1u;
                return;
            }
            if (st->step == 1u) {
                uint32_t c;
                lfo_header(st, shape, sync, rate, quant);
                for (i = 0; i < 64u; ++i) {
                    uint32_t gl = st->ln[i], x = 1u + 4u * (i & 31u), sh = (i >> 5) * 6u;
                    if (!gl) continue;
                    for (c = 0; c < 3u; ++c) {
                        uint32_t v = (uint32_t)LFO_FONT[3u * gl + c] << sh;
                        st->z.frame[x + c] |= (unsigned char)v;
                        st->z.frame[ZV_W + x + c] |= (unsigned char)(v >> 8);
                    }
                }
                st->step = 2u;
                return;
            }
            {
                uint32_t c0 = (st->step - 2u) * 16u, c;
                for (c = c0; c < c0 + 16u && c < HIST; ++c) {
                    uint32_t a = st->hpos + c, b;
                    int y0, y1, blk;
                    if (a >= HIST) a -= HIST;
                    b = a == 0u ? HIST - 1u : a - 1u;
                    y1 = st->hist[a];
                    y0 = c == 0u ? y1 : st->hist[b];
                    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
                    for (blk = y0 >> 3; blk <= y1 >> 3; ++blk) {   /* the span from the last point, a byte at a time */
                        int lo = blk == (y0 >> 3) ? (y0 & 7) : 0, hi = blk == (y1 >> 3) ? (y1 & 7) : 7;
                        st->z.frame[(uint32_t)blk * ZV_W + 1u + c] |= (unsigned char)((0xFFu << lo) & (0xFFu >> (7 - hi)));
                    }
                }
                if (c < HIST) { st->step++; return; }
                zv_submit(&st->z);
                st->step = 0;
            }
        }
#else
        (void)info;
#endif
    }
}
