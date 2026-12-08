/* ADSR: an envelope started by each note you pick, moving one knob of one of this
 * project's effects in another slot, with no editor connected (MS-70CDR 2.10 and
 * MIDISTOMP).
 *
 * Audio passes through untouched; ADSR listens to it. A fast follower (instant
 * rise, 40 ms fall: a 10 ms one dipped between a low note's cycles and found a
 * second pick in each) and a slow one (~150 ms) of the block's peak find the picks: a
 * new note is the fast one above the Sens level and twice the slow one, at
 * most one per 40 ms and only once the last one has settled (the fast follower
 * back near the slow one: else the tail of one pick's attack starts it again). Then the envelope rises to 1 in Attack, falls toward
 * Sustain in Decay and holds there while the note rings (the fast follower above
 * half the Sens level), and falls to 0 in Release once the note has faded. A new
 * pick starts the attack again from where the envelope is.
 *
 * The knob: as LFO (../lfo/lfo.c, proven on the pedal 2026-12-02), copied, not
 * shared, so LFO's proven build stays as it is. Slot blocks at 0x11F03000 + 212 x
 * slot (word 1 = knob storage, word 3 = arena); a slot is moved only when the OS
 * slot record (0xC009BF58 + 44 x slot, +4) holds an effect ID from ADS_TG_FX AND
 * that slot's state carries the effect's tag in one of its first 8 words. The
 * knob's own position is where the envelope starts (Dir Up: upward; Down:
 * downward); a value there that isn't the last one written means you turned the
 * knob or loaded a patch, and it becomes the new start. Off, Slot Off, or another
 * Slot or Knob puts the knob back. Values stay between 0 and the knob's maximum.
 *
 * Rules as in ../common/zvis.h: one .audio function, everything force-inlined,
 * no writable statics, no RTS helpers (no division, no switch); firmware memory
 * is read only after zv_fw_ok() says MS-70CDR 2.10. */
#include <stdint.h>
#include "zvis.h"
#include "adsr_params.h"
#include "adsr_art.h"

extern unsigned int _Fx_DLY_ADSR_Info[];

#define ADS_MAGIC   0x41445331u                    /* 'ADS1' */
#define ADS_VERSION 2u
#define ADS_FXID    426u
#define SLOT0       0x11F03000u
#define SLOTSZ      212u
#define FXIDS       0xC009BF58u                    /* zvis.h zv_fws[0].fxids */
#define NONE        0xFFu
#define TOP         14                             /* the plot: rows TOP..BOT, columns 1..126 */
#define BOT         34
#define HIST        126u
/* The envelope and the knob move every TICK-th callback (1378 a second; the attack's start waits at most
 * 0.7 ms): with Horizon in the chain, whose 330 KB of delay lines keep the cache cold, LFO's and ADSR's
 * per-callback work crackled (2026-12-02). The picks still see every block: its peak is kept until the next
 * update. The times below are per update. */
#define TICK        4u
#define RECHECK     1024u                          /* updates between full checks of a slot that passed one */
#define PLOT_CBS    11u                            /* a plot point every 11 updates: ~1 s across */
#define HOLDOFF     55u                            /* updates (40 ms) between two picks */
#define FAST_K      0.98197f                       /* the fast follower's fall an update: ~40 ms (rides over a low E's cycles) */
#define SLOW_K      0.004832f                      /* the slow follower's step an update: ~150 ms */

#define ADS_IN_RAM(a) (((a) >= 0xC0000000u && (a) < 0xC8000000u) || ((a) >= 0x11800000u && (a) < 0x11840000u) \
                       || ((a) >= 0x11F00000u && (a) < 0x11F08000u))
#define ADS_OK_PTR(a) ((a) && ((a) & 3u) == 0u && ADS_IN_RAM(a))

enum { ST_OK, ST_OFF, ST_SELF, ST_NOTOURS, ST_NOKNOB, ST_RANGE, ST_FW };
enum { EN_IDLE, EN_ATK, EN_DEC, EN_SUS, EN_REL };

typedef struct {
    uint32_t magic, version;
    uint32_t fw;                    /* MS-70CDR 2.10: firmware reads allowed */
    uint32_t tslot, tknob, tidx;    /* the knob being moved: slot 0-5, knob 1-9, target table index */
    uint32_t writing;               /* 1 = a value of ours is in that knob */
    uint32_t status, sslot;         /* what the header says, and about which slot */
    uint32_t hpos, step, pcb, mark; /* the plot: next point, drawing step, callbacks to the next point, a pick in it */
    uint32_t stage, hold, armed;    /* the envelope's stage; callbacks until a pick may start it again; settled since */
    uint32_t dfx, dw;               /* NOT OURS: the slot record's ID word and the arena's first word, shown */
    uint32_t tick;                  /* callbacks, for TICK */
    uint32_t cslot, cfx, cidx, cage;/* the last slot that passed the full check: its ID word, table index, updates left */
    float pk4;                      /* the input's peak since the last update */
    float base, wrote, range;       /* the knob's own value, the value written last, its maximum */
    float fast, slow, env, u;       /* the followers, the envelope 0..1, the plot's value 0..1 */
    unsigned char hist[HIST];       /* the plot: y per point (bit 7: a pick), oldest at hpos */
    unsigned char ln[64];           /* the header: two lines of 32 font indices */
    ZvState z;
} AdsState;

ZV_INLINE(ads_knob)
static inline uint32_t ads_knob(float raw, uint32_t max)
{
    int v = (int)(zoom_param_norm01(raw, 0.0f) * 100.0f + 0.5f);
    if (v < 0) v = 0;
    return (uint32_t)v > max ? max : (uint32_t)v;
}

/* 1/x (x > 0), without the RTS divide. */
ZV_INLINE(ads_rcp)
static inline float ads_rcp(float x)
{
#ifdef __TI_COMPILER_VERSION__
    float y = _rcpsp(x);
    y = y * (2.0f - x * y);
    return y * (2.0f - x * y);
#else
    return 1.0f / x;
#endif
}

/* Index of our effect in slot s, or NONE (st->status says why). */
ZV_INLINE(ads_find)
static inline uint32_t ads_find(AdsState *st, uint32_t s, uint32_t own)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    uint32_t fx, i, d, a, w;
    if (s == own) { st->status = ST_SELF; return NONE; }
    st->dfx = ZV_U32(FXIDS + 44u * s + 4u);
    st->dw = ADS_OK_PTR(blk[3]) && ADS_OK_PTR(ZV_U32(blk[3])) ? ZV_U32(ZV_U32(blk[3])) : 0u;
    fx = st->dfx & 0xFFFFu;
    for (i = 0; i < ADS_NT; ++i) if (ADS_TG_FX[i] == fx) break;
    if (i >= ADS_NT || !ADS_OK_PTR(blk[1])) { st->status = ST_NOTOURS; return NONE; }
    d = blk[3];
    if (!ADS_OK_PTR(d)) { st->status = ST_NOTOURS; return NONE; }
    a = ZV_U32(d);
    if (!ADS_OK_PTR(a)) { st->status = ST_NOTOURS; return NONE; }
    for (w = 0; w < 8u; ++w) if (ZV_U32(a + 4u * w) == ADS_TG_TAG[i]) break;
    if (w >= 8u) { st->status = ST_NOTOURS; return NONE; }
    return i;
}

/* The knob's storage in slot s if it may be written (st->range set), else 0. */
ZV_INLINE(ads_target)
static inline volatile float *ads_target(AdsState *st, uint32_t s, uint32_t k, uint32_t own, uint32_t *idx)
{
    const volatile uint32_t *blk = (const volatile uint32_t *)(uintptr_t)(SLOT0 + SLOTSZ * s);
    volatile float *v;
    uint32_t i, word = s != own ? ZV_U32(FXIDS + 44u * s + 4u) : 0u;
    float r;
    /* The full check (ads_find: the ID in the slot record, then the effect's tag in its state) when the slot
     * or its ID word changed, and every RECHECK updates; in between, the ID word alone. */
    if (s == st->cslot && word == st->cfx && st->cage && ADS_OK_PTR(blk[1])) { i = st->cidx; st->cage--; }
    else {
        i = ads_find(st, s, own);
        st->cslot = i == NONE ? NONE : s; st->cfx = word; st->cidx = i; st->cage = RECHECK;
    }
    *idx = i;
    if (i == NONE) return 0;
    if (k > ADS_TG_NK[i]) { st->status = ST_NOKNOB; return 0; }
    r = (float)(int)ADS_TG_MAX[9u * i + k - 1u] * 0.01f;
    v = (volatile float *)(uintptr_t)blk[1] + 4u + k;
    if (!(*v >= 0.0f && *v <= r + 1e-6f)) { st->status = ST_RANGE; return 0; }
    st->status = ST_OK;
    st->range = r;
    return v;
}

/* ---------------------------------------------------------------- header */
ZV_INLINE(ads_put)
static inline uint32_t ads_put(unsigned char *ln, uint32_t cell, const unsigned char *s, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n && cell < 64u; ++i) ln[cell++] = s[i];
    return cell;
}

ZV_INLINE(ads_hex)
static inline void ads_hex(unsigned char *ln, uint32_t cell, uint32_t v)
{
    uint32_t i, d;
    for (i = 0; i < 8u; ++i) {
        d = (v >> (28u - 4u * i)) & 15u;
        ln[cell + i] = (unsigned char)(d < 10u ? 1u + d : 11u + d - 10u);
    }
}

ZV_INLINE(ads_header)
static inline void ads_header(AdsState *st, uint32_t sens)
{
    unsigned char *ln = st->ln;
    uint32_t i;
    for (i = 0; i < 64u; ++i) ln[i] = 0;
    ads_put(ln, 0, ADS_T_ADSR, 4u);
    ads_put(ln, 28, &ADS_STAGE_TXT[4u * st->stage], 4u);
    ads_put(ln, 59, &ADS_SENS_TXT[5u * sens], 5u);
    if (st->status == ST_FW) { ads_put(ln, 5, ADS_T_FW, sizeof ADS_T_FW); return; }
    if (st->status == ST_OFF) { ads_put(ln, 5, ADS_T_OFF, sizeof ADS_T_OFF); return; }
    ln[5] = 29u;                                       /* 'S' */
    ln[6] = (unsigned char)(2u + st->sslot);           /* digit sslot + 1 */
    if (st->status == ST_SELF) { ads_put(ln, 8, ADS_T_SELF, sizeof ADS_T_SELF); return; }
    if (st->status == ST_NOTOURS) {                    /* and what was read: ID word, arena's first word */
        ads_put(ln, 8, ADS_T_NOTOURS, sizeof ADS_T_NOTOURS);
        ln[32] = 19u; ln[33] = 14u;                    /* 'I' 'D' */
        ads_hex(ln, 35, st->dfx);
        ln[44] = 33u;                                  /* 'W' */
        ads_hex(ln, 46, st->dw);
        return;
    }
    ads_put(ln, 8, &ADS_TG_NAME[10u * st->tidx], 10u);
    ln[32] = 21u;                                      /* 'K' */
    ln[33] = (unsigned char)(1u + st->tknob);
    if (st->status == ST_NOKNOB) ads_put(ln, 35, ADS_T_NOKNOB, sizeof ADS_T_NOKNOB);
    else if (st->status == ST_RANGE) ads_put(ln, 35, ADS_T_RANGE, sizeof ADS_T_RANGE);
    else ads_put(ln, 35, &ADS_TG_KNOB[5u * (9u * st->tidx + st->tknob - 1u)], 5u);
}

#pragma CODE_SECTION(Fx_DLY_ADSR, ".audio")
void Fx_DLY_ADSR(uintptr_t *ctx)
{
    float *params = (float *)ctx[1];
    float *fx = (float *)ctx[5];
    uintptr_t *desc = (uintptr_t *)ctx[3];
    unsigned int *magic_src = (unsigned int *)ctx[12];
    unsigned int *magic_dst = *(unsigned int **)ctx[11];
    unsigned int *info = _Fx_DLY_ADSR_Info;
    uint32_t own = (uint32_t)ctx[0], i;
    uintptr_t base, end;
    AdsState *st;
    *magic_dst = *magic_src;
    if (!desc) return;
    base = desc[0]; end = desc[1];
    if (!base || end <= base) return;
    base += (8u - (base & 7u)) & 7u;
    if (end - base < sizeof(AdsState)) return;
    st = (AdsState *)base;
    if (st->magic != ADS_MAGIC || st->version != ADS_VERSION) {
        st->magic = ADS_MAGIC; st->version = ADS_VERSION;
        st->fw = zv_fw_ok() == ZV_FW_MS70 ? 1u : 0u;
        st->tslot = NONE; st->tknob = 1u; st->tidx = NONE; st->writing = 0;
        st->status = ST_OFF; st->sslot = 0; st->hpos = 0; st->step = 0; st->pcb = 0; st->mark = 0;
        st->stage = EN_IDLE; st->hold = 0; st->armed = 1u; st->dfx = 0; st->dw = 0;
        st->tick = 0; st->cslot = NONE; st->cfx = 0; st->cidx = NONE; st->cage = 0; st->pk4 = 0.0f;
        st->base = 0.0f; st->wrote = 0.0f; st->range = 1.0f;
        st->fast = 0.0f; st->slow = 0.0f; st->env = 0.0f; st->u = 0.0f;
        for (i = 0; i < HIST; ++i) st->hist[i] = (unsigned char)BOT;
        zv_init(&st->z, ADS_FXID, info);
        return;
    }

    {                                                  /* every callback: the block's peak, for the picks */
        float pk = st->pk4;
        for (i = 0; i < 8u; ++i) {
            float a = fx[i], b = fx[i + 8u];
            if (a < 0.0f) a = -a;
            if (b < 0.0f) b = -b;
            if (a > pk) pk = a;
            if (b > pk) pk = b;
        }
        st->pk4 = pk;
    }
    if ((++st->tick & (TICK - 1u)) != 0u && st->step == 0u && st->z.phase == ZV_IDLE) {
        if ((int)st->z.since < (int)ZV_GAP) st->z.since++;          /* between updates, nothing being drawn: */
        return;                                                       /* zvis's frame clock, as zv_service keeps it */
    }
    {
        int modtick = (st->tick & (TICK - 1u)) == 0u;
        int on = params[0] >= 0.5f;
        uint32_t slot = ads_knob(params[ADS_SLOT_SLOT], 6u);
        uint32_t k = ads_knob(params[ADS_KNOB_SLOT], 8u) + 1u;
        float depth = zoom_param_norm01(params[ADS_DEPTH_SLOT], ADS_DEPTH_DEFAULT_NORM);
        uint32_t att = ads_knob(params[ADS_ATTACK_SLOT], 100u);
        uint32_t dec = ads_knob(params[ADS_DECAY_SLOT], 100u);
        float sus = zoom_param_norm01(params[ADS_SUSTAIN_SLOT], ADS_SUSTAIN_DEFAULT_NORM);
        uint32_t rel = ads_knob(params[ADS_RELEASE_SLOT], 100u);
        uint32_t sens = ads_knob(params[ADS_SENS_SLOT], 100u);
        uint32_t dir = ads_knob(params[ADS_DIR_SLOT], 1u);
        float th = ADS_SENS[sens], pk = st->pk4, e = st->env, d;
        if (!modtick) { if (!on) { st->step = 0; return; } goto screen; }   /* mid-drawing: only the screen */
        st->pk4 = 0.0f;

        /* ---- the picks: the peak since the last update, a fast and a slow follower */
        st->fast = pk > st->fast ? pk : st->fast * FAST_K;
        st->slow += (st->fast - st->slow) * SLOW_K;
        if (st->hold) st->hold--;
        if (st->fast < 1.3f * st->slow + 0.25f * th) st->armed = 1u;   /* the last pick has settled */
        if (st->armed && !st->hold && st->fast > th && st->fast > 2.0f * st->slow + 0.3f * th) {
            st->stage = EN_ATK; st->hold = HOLDOFF; st->armed = 0; st->mark = 1u;
        }

        /* ---- the envelope */
        if (st->stage == EN_ATK) {
            e += ADS_ATT[att];
            if (e >= 1.0f) { e = 1.0f; st->stage = EN_DEC; }
        } else if (st->stage == EN_DEC || st->stage == EN_SUS) {
            float g = e - sus;
            e = sus + g * ADS_DEC[dec];
            st->stage = (g < 0.002f && g > -0.002f) ? EN_SUS : EN_DEC;
            if (!(st->fast > 0.5f * th)) st->stage = EN_REL;   /* the note has faded */
        } else if (st->stage == EN_REL) {
            e *= ADS_REL[rel];
            if (e < 0.0005f) { e = 0.0f; st->stage = EN_IDLE; }
        }
        st->env = e;
        d = (dir ? -1.0f : 1.0f) * depth * e;

        /* ---- the knob: one target check a callback (each call site is a copy of it: keep one) */
        {
            uint32_t want = !st->fw || !on || !slot ? NONE : slot - 1u, idx = NONE;
            int moving = st->writing && (want != st->tslot || k != st->tknob);   /* put the old knob back first */
            uint32_t ts = moving ? st->tslot : want, tk = moving ? st->tknob : k;
            volatile float *v = ts != NONE ? ads_target(st, ts, tk, own, &idx) : (volatile float *)0;
            if (moving) {                              /* off, Slot Off, or another Slot or Knob */
                if (v && idx == st->tidx && *v == st->wrote) *v = st->base;   /* untouched since: put it back */
                st->writing = 0;
                st->u = e;
            } else if (want == NONE) {
                st->status = st->fw ? ST_OFF : ST_FW;
                st->u = e;
            } else {
                if (st->writing && idx != st->tidx) st->writing = 0;   /* another effect there now: it has its own values */
                st->sslot = ts; st->tslot = ts; st->tknob = tk; st->tidx = idx;
                if (!v) { st->writing = 0; st->u = e; }
                else {
                    float cur = *v, out, r = st->range;
                    if (!st->writing || cur != st->wrote) { st->base = cur; st->writing = 1u; }  /* the knob, a patch load, or a start */
                    out = st->base + d * r;
                    if (out < 0.0f) out = 0.0f;
                    if (out > r) out = r;
                    *v = out; st->wrote = out;
                    st->u = r > 0.0f ? out * ads_rcp(r) : 0.0f;
                }
            }
        }
        if (!on) { st->step = 0; return; }             /* off: the knob went back, the screen rests */

        /* ---- the plot's history: a point every PLOT_CBS callbacks, about a second across */
        if (++st->pcb >= PLOT_CBS) {
            float u = st->u;
            st->pcb = 0;
            if (u < 0.0f) u = 0.0f;
            if (u > 1.0f) u = 1.0f;
            st->hist[st->hpos] = (unsigned char)((BOT - (int)(u * (float)(BOT - TOP) + 0.5f)) | (st->mark ? 0x80 : 0));
            st->mark = 0;
            st->hpos = st->hpos + 1u >= HIST ? 0u : st->hpos + 1u;
        }

        /* ---- the screen, a small piece a callback: background, header, then the plot 16 columns a step */
screen:
        {
            int visible = zv_visible(&st->z, (const uintptr_t *)ctx);
            zv_service(&st->z, info, visible);
            if (!visible) { st->step = 0; return; }
            if (st->z.phase != ZV_IDLE) return;
            if (st->step == 0u) {
                for (i = 0; i < 512u; ++i) {
                    st->z.frame[i] = (unsigned char)((i >> 7) == 1u ? 0x10u : 0u);   /* the header's rule, row 12 */
                    st->z.frame[512u + i] = ADS_BG[i];
                }
                st->step = 1u;
                return;
            }
            if (st->step == 1u) {
                uint32_t c;
                ads_header(st, sens);
                for (i = 0; i < 64u; ++i) {
                    uint32_t gl = st->ln[i], x = 1u + 4u * (i & 31u), sh = (i >> 5) * 6u;
                    if (!gl) continue;
                    for (c = 0; c < 3u; ++c) {
                        uint32_t v = (uint32_t)ADS_FONT[3u * gl + c] << sh;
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
                    y1 = st->hist[a] & 0x7F;
                    y0 = c == 0u ? y1 : (st->hist[b] & 0x7F);
                    if (y0 > y1) { int t = y0; y0 = y1; y1 = t; }
                    for (blk = y0 >> 3; blk <= y1 >> 3; ++blk) {   /* the span from the last point, a byte at a time */
                        int lo = blk == (y0 >> 3) ? (y0 & 7) : 0, hi = blk == (y1 >> 3) ? (y1 & 7) : 7;
                        st->z.frame[(uint32_t)blk * ZV_W + 1u + c] |= (unsigned char)((0xFFu << lo) & (0xFFu >> (7 - hi)));
                    }
                    if (st->hist[a] & 0x80) st->z.frame[ZV_W + 1u + c] |= 0xC0u;   /* a pick: a tick under the rule, rows 14-15 */
                }
                if (c < HIST) { st->step++; return; }
                zv_submit(&st->z);
                st->step = 0;
            }
        }
    }
}
