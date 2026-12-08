/* Osc: a tone generator in the chain (any MS-70CDR firmware: no firmware reads).
 *
 * One oscillator: Note + Octave + Fine set the pitch (C1 = 32.7 Hz .. B6 with
 * Fine), Glide slides to a new note, Wave picks the shape (Sine, Tri, and Saw,
 * Square and 25% Pulse with polyBLEP edges, so the high notes don't alias), Sub
 * adds a square one octave down, and Tone is a 2-pole low-pass (TPT state
 * variable filter) on the sum. Mode says what happens with the guitar:
 *   Add  - the tone at Level, plus the guitar;
 *   Gate - as Add, but the tone follows your playing's level (a peak follower);
 *   Ring - the guitar times the tone; Level is how much;
 *   Solo - the tone alone.
 * The pitch, filter and levels are worked out once a callback (8 samples) and
 * smoothed, so LFO or ADSR moving a knob (every 4th callback) doesn't click.
 * Note and Octave are read as whole steps: an LFO on Note plays semitones.
 *
 * ctx[5]: eight L samples then eight R samples. Rules as in ../common/zvis.h:
 * one .audio function, everything force-inlined, no writable statics, no RTS
 * helpers (no division, no switch). The state starts with the 'OSC1' tag, which
 * LFO and ADSR check before they move a knob (../common/slotmod_targets.py). */
#include <stdint.h>
#include "zoom_params.h"
#include "osc_params.h"
#include "osc_tables.h"

#define OSC_MAGIC   0x4F534331u                    /* 'OSC1' */
#define OSC_VERSION 1u
#define C1_INC      7.4157e-4f                     /* 32.7032 Hz / 44100 */
#define K_RES       0.9f                           /* the filter's damping: a little resonance (Q ~1.1) */
#define LV_K        0.02f                          /* level smoothing a sample: ~1 ms */
#define G_K         0.3f                           /* filter smoothing a callback */
#define ENV_ATT     0.05f                          /* Gate: the follower's rise a sample (~0.5 ms) */
#define ENV_REL     0.99981f                       /* and fall (~120 ms) */
#define INLINE(f)   ZOOM_ALWAYS_INLINE(f)

enum { M_ADD, M_GATE, M_RING, M_SOLO };
enum { W_SINE, W_TRI, W_SAW, W_SQR, W_PULSE };

typedef struct {
    uint32_t magic, version, on;
    float ph, sp;          /* the oscillator's and the sub's phase, 0..1 */
    float p;               /* the pitch now, semitones above C1 (Glide moves it) */
    float g;               /* the filter's frequency coefficient now */
    float lv, sub;         /* the level and the sub's level now */
    float env;             /* Gate: the playing's peak follower */
    float ic1, ic2;        /* the filter's state */
} OscState;

INLINE(osc_step)
static inline uint32_t osc_step(float raw, uint32_t max)
{
    int v = (int)(zoom_param_norm01(raw, 0.0f) * 100.0f + 0.5f);
    if (v < 0) v = 0;
    return (uint32_t)v > max ? max : (uint32_t)v;
}

/* 1/x (x > 0), without the RTS divide. */
INLINE(osc_rcp)
static inline float osc_rcp(float x)
{
#ifdef __TI_COMPILER_VERSION__
    float y = _rcpsp(x);
    y = y * (2.0f - x * y);
    return y * (2.0f - x * y);
#else
    return 1.0f / x;
#endif
}

/* 2^x for -1 < x < 8, without the RTS: 2^int as the float's exponent, 2^frac as a series. */
INLINE(osc_exp2)
static inline float osc_exp2(float x)
{
    int i = (int)x;
    float f = x - (float)i;
    union { uint32_t u; float f; } s;
    float p = 1.0f + f * (0.69314718f + f * (0.24022651f + f * (0.05550411f + f * (0.00961813f
              + f * (0.00133336f + f * 0.00015404f)))));
    s.u = (uint32_t)(127 + i) << 23;
    return p * s.f;
}

/* sin(2 pi t), t 0..1: a parabola with a correction (~0.1% off). */
INLINE(osc_sine)
static inline float osc_sine(float t)
{
    float x = t * 6.283185307f, y;
    if (x > 3.141592654f) x -= 6.283185307f;
    y = 1.27323954f * x - 0.405284735f * x * (x < 0.0f ? -x : x);
    return y + 0.225f * (y * (y < 0.0f ? -y : y) - y);
}

/* The polyBLEP correction for a step of +2 at phase 0 (t 0..1, dt the phase step, rdt = 1/dt). */
INLINE(osc_blep)
static inline float osc_blep(float t, float dt, float rdt)
{
    if (t < dt) { t *= rdt; return t + t - t * t - 1.0f; }
    if (t > 1.0f - dt) { t = (t - 1.0f) * rdt; return t * t + t + t + 1.0f; }
    return 0.0f;
}

/* A square from phase t: up at 0, down at `duty`. */
INLINE(osc_pulse)
static inline float osc_pulse(float t, float duty, float dt, float rdt)
{
    float t2 = t + (1.0f - duty);
    if (t2 >= 1.0f) t2 -= 1.0f;
    return (t < duty ? 1.0f : -1.0f) + osc_blep(t, dt, rdt) - osc_blep(t2, dt, rdt);
}

#pragma CODE_SECTION(Fx_DLY_Osc, ".audio")
void Fx_DLY_Osc(uintptr_t *ctx)
{
    float *params = (float *)ctx[1];
    float *fx = (float *)ctx[5];
    uintptr_t *desc = (uintptr_t *)ctx[3];
    unsigned int *magic_src = (unsigned int *)ctx[12];
    unsigned int *magic_dst = *(unsigned int **)ctx[11];
    uintptr_t base, end;
    OscState *st;
    uint32_t i;
    *magic_dst = *magic_src;
    if (!desc) return;
    base = desc[0]; end = desc[1];
    if (!base || end <= base) return;
    base += (8u - (base & 7u)) & 7u;
    if (end - base < sizeof(OscState)) return;
    st = (OscState *)base;
    if (st->magic != OSC_MAGIC || st->version != OSC_VERSION) {
        st->magic = OSC_MAGIC; st->version = OSC_VERSION; st->on = 0;
        st->ph = 0.0f; st->sp = 0.0f; st->p = -1.0f; st->g = 0.0f;
        st->lv = 0.0f; st->sub = 0.0f; st->env = 0.0f; st->ic1 = 0.0f; st->ic2 = 0.0f;
    }
    if (params[0] < 0.5f) { st->on = 0; return; }      /* off: the guitar passes untouched */

    {
        uint32_t note = osc_step(params[OSC_NOTE_SLOT], 11u);
        uint32_t oct = osc_step(params[OSC_OCTAVE_SLOT], 5u);
        uint32_t wave = osc_step(params[OSC_WAVE_SLOT], 4u);
        uint32_t mode = osc_step(params[OSC_MODE_SLOT], 3u);
        float level = zoom_param_norm01(params[OSC_LEVEL_SLOT], OSC_LEVEL_DEFAULT_NORM);
        float tone = zoom_param_norm01(params[OSC_TONE_SLOT], OSC_TONE_DEFAULT_NORM) * 100.0f;
        float fine = zoom_param_norm01(params[OSC_FINE_SLOT], OSC_FINE_DEFAULT_NORM);
        uint32_t glide = osc_step(params[OSC_GLIDE_SLOT], 100u);
        float subk = zoom_param_norm01(params[OSC_SUB_SLOT], 0.0f) * 0.6f;
        float p = (float)(int)(12u * oct + note) + fine - 0.5f, inc, rdt, g, a1, a2, a3, lvt, wg;
        int ti;

        if (!st->on) { st->on = 1u; st->lv = 0.0f; }   /* just switched on: fade in */
        if (st->p < 0.0f || glide == 0u) st->p = p;    /* a jump, or the first note */
        else st->p = p + (st->p - p) * OSC_GLIDE[glide];
        inc = C1_INC * osc_exp2(st->p * (1.0f / 12.0f));
        rdt = osc_rcp(inc);

        ti = (int)tone;                                /* the filter: the table, between its steps */
        if (ti < 0) ti = 0;
        if (ti > 99) ti = 99;
        g = OSC_TONE_G[ti] + (tone - (float)ti) * (OSC_TONE_G[ti + 1] - OSC_TONE_G[ti]);
        st->g += (g - st->g) * G_K;
        g = st->g;
        a1 = osc_rcp(1.0f + g * (g + K_RES));
        a2 = g * a1;
        a3 = g * a2;

        wg = OSC_WAVE_GAIN[wave];                      /* about the same loudness for every wave */
        lvt = mode == M_RING ? level : level * level * 0.35f;

        for (i = 0; i < 8u; ++i) {
            float l = fx[i], r = fx[i + 8u], t = st->ph, o, v1, v2, v3, a, sub = 0.0f;
            /* ---- the wave */
            if (wave == W_SINE) o = osc_sine(t);
            else if (wave == W_TRI) { o = t - 0.5f; o = 1.0f - 4.0f * (o < 0.0f ? -o : o); }
            else if (wave == W_SAW) o = 2.0f * t - 1.0f - osc_blep(t, inc, rdt);
            else if (wave == W_SQR) o = osc_pulse(t, 0.5f, inc, rdt);
            else o = osc_pulse(t, 0.25f, inc, rdt) + 0.5f;
            o *= wg;
            /* ---- the sub, one octave down */
            st->sub += (subk - st->sub) * LV_K;
            if (st->sub > 0.0005f) sub = osc_pulse(st->sp, 0.5f, 0.5f * inc, 2.0f * rdt);
            o += st->sub * sub;
            t += inc;
            if (t >= 1.0f) t -= 1.0f;
            st->ph = t;
            st->sp += 0.5f * inc;
            if (st->sp >= 1.0f) st->sp -= 1.0f;
            /* ---- the filter: low-pass */
            v3 = o - st->ic2;
            v1 = a1 * st->ic1 + a2 * v3;
            v2 = st->ic2 + a2 * st->ic1 + a3 * v3;
            st->ic1 = 2.0f * v1 - st->ic1;
            st->ic2 = 2.0f * v2 - st->ic2;
            o = v2;
            /* ---- with the guitar */
            st->lv += (lvt - st->lv) * LV_K;
            if (mode == M_RING) {
                fx[i] = l + st->lv * (l * o - l);
                fx[i + 8u] = r + st->lv * (r * o - r);
                continue;
            }
            if (mode == M_SOLO) { o *= st->lv; fx[i] = o; fx[i + 8u] = o; continue; }
            if (mode == M_GATE) {
                a = 0.5f * (l + r);
                if (a < 0.0f) a = -a;
                st->env = a > st->env ? st->env + (a - st->env) * ENV_ATT : st->env * ENV_REL;
                a = st->env * 8.0f - 0.02f;            /* a picked note ~1, the hiss below 0 */
                if (a < 0.0f) a = 0.0f;
                if (a > 1.0f) a = 1.0f;
                o *= a;
            }
            o *= st->lv;
            fx[i] = l + o;
            fx[i + 8u] = r + o;
        }
    }
}
