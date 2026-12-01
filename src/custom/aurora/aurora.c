/*
 * aurora.c -- Aurora: a spectral reverb, MS-70CDR.
 *
 * A short-time Fourier transform keeps each frequency band's energy, lets it
 * decay, and plays it back with a random phase every frame: the sound smears
 * into a tone-coloured wash that can ring for a minute or freeze. Energy can
 * also move between bands: to the octave up (Shimmer), the octave down (Sub),
 * the octave and a fifth (Fifth) and the next band up or down (Detune). It is
 * moved, never copied, so the tail can't grow on its own. After GuitarML's
 * STM32 spectral reverb (CMSIS-DSP, 2026) and Geraint Luff's Atlantis.
 *
 * The transform: 1024 points (512 bands of 43 Hz at 44.1 kHz), a frame every
 * AU_HOP samples, sine windows in and out (they add up flat at 50% and 75%
 * overlap). The FFT is a 512-point complex one on the even and odd samples,
 * split into the real spectrum, as Spectrum does it. All of one frame's work
 * is spread over the AU_HOP / 8 callbacks until the next frame, in steps
 * small enough that no callback does much (docs/SAFE-DSP-RULES.md: the pedal
 * clicks when ONE callback overruns): window, forward FFT, band energies,
 * new spectrum, inverse FFT, overlap-add. Latency: 1024 + AU_HOP samples.
 *
 * 9 knobs, all 0..100:
 *   Decay   (params[5])  1 s .. 60 s; 100 freezes the sound
 *   Tone    (params[6])  how long the highs last: 100 as long as the rest
 *   Low     (params[7])  low cut of the wet sound, 0 .. about 650 Hz
 *   Shimmer (params[8])  energy moved to the octave up
 *   Sub     (params[9])  ... to the octave down
 *   Fifth   (params[10]) ... to the octave and a fifth
 *   Detune  (params[11]) 50 none; below the tail drifts down, above up
 *   Width   (params[12]) the right channel takes a delayed copy of the wet sound
 *   Mix     (params[13]) dry/wet
 *
 * Safe-DSP (docs/SAFE-DSP-RULES.md): no switch, no math lib, no divide
 * (reciprocals and square roots from the C674x estimates and Newton steps),
 * no writable statics (state in the ctx[3] arena, cleared a piece a callback),
 * magic shuttle preserved, every helper inlined into .audio. Tables are const.
 */

#include <stdint.h>

#include "../../airwindows/common/zoom_params.h"
#include "aurora_params.h"
#include "aurora_tables.h"
#include "../common/zvis.h"
#include "aurora_art.h"

#ifndef AURORA_AUDIO_FUNC
#define AURORA_AUDIO_FUNC Fx_DLY_Aurora
#endif

#ifdef AURORA_HOST
typedef uintptr_t au_word;
#else
typedef unsigned int au_word;
#endif

#define AU_DO_PRAGMA(x) _Pragma(#x)
#define AU_EXPAND_PRAGMA(x) AU_DO_PRAGMA(x)
#define AU_CODE_SECTION(f) AU_EXPAND_PRAGMA(CODE_SECTION(f, ".audio"))
#define AU_INLINE(f) AU_EXPAND_PRAGMA(FUNC_ALWAYS_INLINE(f))

AU_CODE_SECTION(AURORA_AUDIO_FUNC)

#define ZDL_PTR(type, word) ((type)(uintptr_t)(word))

extern unsigned int _Fx_DLY_Aurora_Info[];       /* imageInfo: the linker's symbol */
#define AU_FXID    424u
/* the screen's curtains: rows AU_TOP..AU_BOT, columns 1..AU_COLS */
#define AU_TOP     14
#define AU_BOT     35
#define AU_RANGE   42.0f                          /* dB from the loudest column to the floor */
#define AU_CELL_DECAY 38u                         /* header: the time's cells (line 1, cell 6) */

#define AU_MAGIC   0x41555231u        /* 'AUR1' */
#define AU_VERSION 1u
#define AU_FS      44100.0f
#define AU_N       1024u              /* transform size */
#define AU_HALF    512u               /* complex FFT size, and bands */
#ifndef AU_HOP
#define AU_HOP     512u               /* a frame every AU_HOP samples: 512 (2 laps) or 256 (4) */
#endif
#define AU_CBS     (AU_HOP / 8u)      /* callbacks per frame */
#define AU_INLEN   2048u              /* input ring */
#define AU_INMASK  (AU_INLEN - 1u)
#define AU_OLEN    4096u              /* overlap-add ring */
#define AU_OMASK   (AU_OLEN - 1u)
#define AU_WLEN    1024u              /* the right channel's delay ring */
#define AU_WMASK   (AU_WLEN - 1u)
#define AU_BFLY    2304u              /* 9 stages x 256 butterflies */
#define AU_CLEAR   2048u              /* words cleared per callback at start */

/* The frame's steps, as callback counts: window, forward FFT, energies,
 * spectrum, inverse FFT, overlap-add. They fill AU_CBS callbacks. */
#if AU_HOP == 512u                   /* measured in the emulator: the band energies cost ~160 cycles a band, */
#define AU_CW 4u                      /* the FFT ~31 a butterfly, windowing and overlap-add ~15 a sample */
#define AU_CF 16u
#define AU_CE 16u
#define AU_CS 8u
#define AU_CO 4u
#else
#define AU_CW 4u
#define AU_CF 8u
#define AU_CE 4u
#define AU_CS 4u
#define AU_CO 4u
#endif
#define AU_S1 AU_CW
#define AU_S2 (AU_S1 + AU_CF)
#define AU_S3 (AU_S2 + AU_CE)
#define AU_S4 (AU_S3 + AU_CS)
#define AU_S5 (AU_S4 + AU_CF)
#define AU_S6 (AU_S5 + AU_CO)
#if AU_S6 > AU_CBS
#error "the frame's steps don't fit in its callbacks"
#endif
/* the inverse FFT gives 512 x z; overlap-add of sine windows sums to 1 (2 laps) or 2 (4) */
#if AU_HOP == 512u
#define AU_OSCALE (1.0f / 512.0f)
#else
#define AU_OSCALE (0.5f / 512.0f)
#endif

typedef struct AuState {
    uint32_t magic, version;
    uint32_t clearPos, ready;
    uint32_t t;                       /* samples taken in, all time */
    uint32_t cb;                      /* callback within the frame, 0 .. AU_CBS-1 */
    uint32_t fend;                    /* the frame's last input sample + 1 */
    uint32_t rng;
    uint32_t wwp;                     /* the right channel's delay: write position */
    float g, inG, dmp, sh, sb, fi, dt; /* this frame's settings */
    int32_t lo, dts;                  /* low cut band; detune direction */
    uint32_t frz;
    uint32_t step, tick;              /* the screen: drawing step, frame count */
    float rt, pk;                     /* the reverb time (header); the loudest column, dB, falling */
    unsigned char ln[64];
    ZvState z;
    float re[AU_HALF], im[AU_HALF];   /* forward FFT, in place */
    float zr[AU_HALF], zi[AU_HALF];   /* inverse FFT, in place */
    float pw[AU_HALF];                /* this frame's input energy per band */
    float en[AU_HALF];                /* the reverb's energy per band */
    float nx[AU_HALF];                /* next frame's energy, collected */
#ifdef AU_IDENTITY
    float xr[AU_HALF], xi[AU_HALF];   /* test build: the spectrum straight through */
#endif
    float in[AU_INLEN];
    float ola[AU_OLEN];
    float wd[AU_WLEN];
} AuState;

/* 1/x (x > 0) */
AU_INLINE(au_rcp)
static inline float au_rcp(float x)
{
#ifdef __TI_COMPILER_VERSION__
    float y = _rcpsp(x);
    y = y * (2.0f - x * y);
    return y * (2.0f - x * y);
#else
    union { float f; uint32_t u; } c;
    c.f = x;
    c.u = 0x7EF311C7u - c.u;
    float y = c.f;
    y = y * (2.0f - x * y);
    y = y * (2.0f - x * y);
    return y * (2.0f - x * y);
#endif
}

/* sqrt(x), x >= 0 */
AU_INLINE(au_sqrt)
static inline float au_sqrt(float x)
{
    if (!(x > 1e-30f)) return 0.0f;
#ifdef __TI_COMPILER_VERSION__
    float y = _rsqrsp(x);
#else
    union { float f; uint32_t u; } c;
    c.f = x;
    c.u = 0x5F3759DFu - (c.u >> 1);
    float y = c.f;
#endif
    y = y * (1.5f - 0.5f * x * y * y);
    y = y * (1.5f - 0.5f * x * y * y);
    return x * y;
}

/* 2^x for x in -40..40 */
AU_INLINE(au_exp2)
static inline float au_exp2(float x)
{
    int i = (int)x;
    if ((float)i > x) i--;
    float fr = (x - (float)i) * 0.69314718f;
    union { float f; uint32_t u; } c;
    c.u = (uint32_t)(i + 127) << 23;
    return c.f * (1.0f + fr * (1.0f + fr * (0.5f + fr * (0.16666667f + fr * (0.041666668f + fr * 0.0083333338f)))));
}

AU_INLINE(au_rev9)
static inline uint32_t au_rev9(uint32_t x)
{
    x = ((x & 0x5555u) << 1) | ((x >> 1) & 0x5555u);
    x = ((x & 0x3333u) << 2) | ((x >> 2) & 0x3333u);
    x = ((x & 0x0F0Fu) << 4) | ((x >> 4) & 0x0F0Fu);
    x = ((x & 0x00FFu) << 8) | ((x >> 8) & 0x00FFu);
    return (x >> 7) & 511u;
}

/* soft clip: x (27 + x^2) / (27 + 9 x^2), flat past +-3 */
AU_INLINE(au_sat)
static inline float au_sat(float x)
{
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    float x2 = x * x;
    return x * (27.0f + x2) * au_rcp(27.0f + 9.0f * x2);
}

/* Butterflies g0 .. g1-1 of the 9 radix-2 stages (256 each) over re/im, in place;
 * the input is in bit-reversed order, the output in natural order. */
AU_INLINE(au_fft)
static inline void au_fft(float *re, float *im, uint32_t g0, uint32_t g1)
{
    uint32_t g;
    for (g = g0; g < g1; g++) {
        uint32_t s = (g >> 8) + 1u, bf = g & 255u, hm = 1u << (s - 1u);
        uint32_t j = bf & (hm - 1u), a = ((bf >> (s - 1u)) << s) + j, b = a + hm, t = j * (AU_N >> s);
        float c = AU_COS[t], sn = AU_COS[(t + 768u) & 1023u];         /* W = c - i sn, sn = sin(2 pi t / 1024) */
        float xr = re[b] * c + im[b] * sn, xi = im[b] * c - re[b] * sn;
        re[b] = re[a] - xr; im[b] = im[a] - xi;
        re[a] += xr; im[a] += xi;
    }
}

void AURORA_AUDIO_FUNC(au_word *ctx)
{
    float *params = ZDL_PTR(float *, ctx[1]);
    float *fxBuf  = ZDL_PTR(float *, ctx[5]);

    au_word *magicSrc = ZDL_PTR(au_word *, ctx[12]);
    au_word *magicDst = ZDL_PTR(au_word *, *(au_word *)ZDL_PTR(au_word *, ctx[11]));
    *magicDst = *magicSrc;

    if (params[0] < 0.5f) return;

    volatile au_word *desc = ZDL_PTR(volatile au_word *, ctx[3]);
    if (!desc) return;
    uintptr_t base = (uintptr_t)desc[0];
    uintptr_t end  = (uintptr_t)desc[1];
    if (base == 0u || end <= base) return;
    if ((base & 3u) != 0u) return;
    if (base + sizeof(AuState) > end) return;

    AuState *st = (AuState *)base;
    uint32_t i;

    if (st->magic != AU_MAGIC || st->version != AU_VERSION) {
        st->magic = AU_MAGIC;
        st->version = AU_VERSION;
        st->clearPos = 0u; st->ready = 0u;
        st->t = 0u; st->cb = 0u; st->fend = 0u; st->rng = 0x13579BDFu; st->wwp = 0u;
        st->g = 0.9f; st->inG = 0.3f; st->dmp = 0.0f; st->sh = st->sb = st->fi = st->dt = 0.0f;
        st->lo = 1; st->dts = 1; st->frz = 0u;
        st->step = 0u; st->tick = 0u; st->rt = 1.0f; st->pk = -60.0f;
        zv_init(&st->z, AU_FXID, _Fx_DLY_Aurora_Info);
        return;
    }
    if (!st->ready) {                                 /* clear the arrays, a piece a callback */
        float *w = &st->re[0];
        uint32_t total = (uint32_t)((sizeof(AuState) - (uint32_t)((uintptr_t)w - (uintptr_t)st)) >> 2);
        uint32_t e = st->clearPos + AU_CLEAR;
        if (e > total) e = total;
        for (i = st->clearPos; i < e; i++) w[i] = 0.0f;
        st->clearPos = e;
        if (e >= total) st->ready = 1u;
        return;
    }

    float mix   = zoom_param_norm01(params[AURORA_MIX_SLOT],   AURORA_MIX_DEFAULT_NORM);
    float width = zoom_param_norm01(params[AURORA_WIDTH_SLOT], AURORA_WIDTH_DEFAULT_NORM);

    /* --- audio: in to the ring, out of the overlap-add --- */
    {
        uint32_t t = st->t, w = st->wwp;
        float wetG = mix, dryG = 1.0f - mix;
        for (i = 0u; i < 8u; i++) {
            float x = 0.5f * (fxBuf[i] + fxBuf[i + 8u]);
            st->in[(t + i) & AU_INMASK] = x;
            uint32_t o = (t + i) & AU_OMASK;
            float y = st->ola[o];
            st->ola[o] = 0.0f;
            st->wd[w] = y;
            float yR = y + width * (st->wd[(w - 389u) & AU_WMASK] - y);   /* 8.8 ms later on the right */
            w = (w + 1u) & AU_WMASK;
            fxBuf[i]      = dryG * fxBuf[i]      + wetG * au_sat(y);
            fxBuf[i + 8u] = dryG * fxBuf[i + 8u] + wetG * au_sat(yR);
        }
        st->t = t + 8u; st->wwp = w;
    }

    /* --- one step of the frame's work --- */
    uint32_t cb = st->cb;
    if (cb == 0u) {                                   /* a new frame: its input ends here; the settings */
        st->fend = st->t;
        float decay  = zoom_param_norm01(params[AURORA_DECAY_SLOT],   AURORA_DECAY_DEFAULT_NORM);
        float tone   = zoom_param_norm01(params[AURORA_TONE_SLOT],    AURORA_TONE_DEFAULT_NORM);
        float low    = zoom_param_norm01(params[AURORA_LOW_SLOT],     AURORA_LOW_DEFAULT_NORM);
        float shim   = zoom_param_norm01(params[AURORA_SHIMMER_SLOT], AURORA_SHIMMER_DEFAULT_NORM);
        float sub    = zoom_param_norm01(params[AURORA_SUB_SLOT],     AURORA_SUB_DEFAULT_NORM);
        float fifth  = zoom_param_norm01(params[AURORA_FIFTH_SLOT],   AURORA_FIFTH_DEFAULT_NORM);
        float detune = zoom_param_norm01(params[AURORA_DETUNE_SLOT],  AURORA_DETUNE_DEFAULT_NORM);
        float hopT = (float)AU_HOP * (1.0f / AU_FS);
        st->frz = decay > 0.995f ? 1u : 0u;
        float rt = au_exp2(decay * 5.9069f);                           /* 1 s .. 60 s */
        st->rt = rt;
        st->g = au_exp2(-19.9316f * hopT * au_rcp(rt));                /* energy: -60 dB in rt */
        st->inG = au_sqrt(1.0f - st->g);                               /* between steady-state and pluck level */
        st->dmp = (1.0f - tone) * 0.6f;                                /* extra loss of the top band per frame */
        float perF = hopT * 4.0f;                                      /* moves: up to ~4 x per second */
        st->sh = shim * shim * perF; st->sb = sub * sub * perF; st->fi = fifth * fifth * perF;
        float d = detune - 0.5f;
        st->dts = d < 0.0f ? -1 : 1;
        st->dt = d * d * 4.0f * perF;
        st->lo = 1 + (int32_t)(low * 15.0f);                           /* bands below are cut (43 Hz each) */
    }

    if (cb < AU_S1) {                                 /* window: frame samples n0.., bit-reversed into re/im */
        uint32_t n = cb * (AU_N / AU_CW), e = n + AU_N / AU_CW, s0 = st->fend - AU_N;
        for (; n < e; n++) {
            float v = st->in[(s0 + n) & AU_INMASK] * AU_WIN[n];
            uint32_t r = au_rev9(n >> 1);
            if (n & 1u) st->im[r] = v; else st->re[r] = v;
        }
    } else if (cb < AU_S2) {                          /* forward FFT */
        uint32_t g0 = (cb - AU_S1) * (AU_BFLY / AU_CF);
        au_fft(st->re, st->im, g0, g0 + AU_BFLY / AU_CF);
    } else if (cb < AU_S3) {                          /* split into bands; energies in, decay, moves */
        uint32_t k = (cb - AU_S2) * (AU_HALF / AU_CE), e = k + AU_HALF / AU_CE;
        float g = st->g, inG = st->inG, dmp = st->dmp, sh = st->sh, sb = st->sb, fi = st->fi, dt = st->dt;
        int32_t dts = st->dts, lo = st->lo;
        uint32_t frz = st->frz;
        for (; k < e; k++) {
            uint32_t q = (AU_HALF - k) & (AU_HALF - 1u);
            float ar = st->re[k], ai = st->im[k], br = st->re[q], bi = -st->im[q];
            float er = 0.5f * (ar + br), ei = 0.5f * (ai + bi), orr = 0.5f * (ar - br), oi = 0.5f * (ai - bi);
            float c = AU_COS[k], sn = AU_COS[(k + 768u) & 1023u];
            float wr = orr * c + oi * sn, wi = oi * c - orr * sn;
            float xr = er + wi, xi = ei - wr;
            float p = xr * xr + xi * xi;
#ifdef AU_IDENTITY
            st->xr[k] = xr; st->xi[k] = xi;
#endif
            float r = st->en[k];
            if (frz) { st->nx[k] += r; continue; }
            if ((int32_t)k < lo || k >= AU_HALF - 2u) { st->nx[k] += 0.0f; continue; }
            float kf = (float)k * (1.0f / (float)AU_HALF);
            r = r * g * (1.0f - dmp * kf) + p * inG;
            /* moves: a share of the band's energy to other bands */
            float mu = k * 2u + 1u < AU_HALF - 2u ? sh * r : 0.0f;
            float md = k >= 4u ? sb * r : 0.0f;
            float m5 = k * 3u + 1u < AU_HALF - 2u ? fi * r : 0.0f;
            int32_t kd = (int32_t)k + dts;
            float mt = kd > lo && kd < (int32_t)AU_HALF - 2 ? dt * r : 0.0f;
            st->nx[k] += r - mu - md - m5 - mt;
            if (mu > 0.0f) { st->nx[2u * k - 1u] += 0.25f * mu; st->nx[2u * k] += 0.5f * mu; st->nx[2u * k + 1u] += 0.25f * mu; }
            if (md > 0.0f) { st->nx[(k >> 1) - 1u] += 0.25f * md; st->nx[k >> 1] += 0.5f * md; st->nx[(k >> 1) + 1u] += 0.25f * md; }
            if (m5 > 0.0f) { st->nx[3u * k - 1u] += 0.25f * m5; st->nx[3u * k] += 0.5f * m5; st->nx[3u * k + 1u] += 0.25f * m5; }
            if (mt > 0.0f) st->nx[kd] += mt;
        }
    } else if (cb < AU_S4) {                          /* the new spectrum, a pair of bands (k, 512-k) at a time:
                                                       * energy -> amplitude, random phase, then unsplit into the
                                                       * inverse FFT's input, conjugated and bit-reversed */
        uint32_t k = (cb - AU_S3) * (256u / AU_CS), e = k + 256u / AU_CS;
        uint32_t rng = st->rng;
        if (e == 256u) e = 257u;                      /* the last step takes the middle band too */
        for (; k < e; k++) {
            uint32_t q = (AU_HALF - k) & (AU_HALF - 1u), side;
            float yk[2], yq[2];
            for (side = 0u; side < 2u; side++) {
                uint32_t b = side ? q : k;
                if (side && q == k) { yq[0] = yk[0]; yq[1] = yk[1]; break; }   /* the middle band pairs with itself */
#ifdef AU_IDENTITY
                if (side) { yq[0] = st->xr[b]; yq[1] = st->xi[b]; } else { yk[0] = st->xr[b]; yk[1] = st->xi[b]; }
                continue;
#endif
                float r = st->nx[b];
                if (r < 1e-24f || b == 0u) r = 0.0f;  /* no DC */
                st->en[b] = r; st->nx[b] = 0.0f;
                float amp = au_sqrt(r);
                rng = rng * 1664525u + 1013904223u;
                uint32_t ph = rng >> 22;
                float vr = amp * AU_COS[ph], vi = amp * AU_COS[(ph + 768u) & 1023u];
                if (side) { yq[0] = vr; yq[1] = vi; } else { yk[0] = vr; yk[1] = vi; }
            }
            if (k == 0u) { st->zr[0] = 0.0f; st->zi[0] = 0.0f; continue; }
            /* E = (Y[k] + conj Y[q]) / 2, D = (Y[k] - conj Y[q]) / 2, O = D W^-k (W^-k = c + i sn);
             * Z[k] = E + i O and Z[q] = conj E + i conj O */
            float er = 0.5f * (yk[0] + yq[0]), ei = 0.5f * (yk[1] - yq[1]);
            float dr = 0.5f * (yk[0] - yq[0]), di = 0.5f * (yk[1] + yq[1]);
            float c = AU_COS[k], sn = AU_COS[(k + 768u) & 1023u];
            float orr = dr * c - di * sn, oi = dr * sn + di * c;
            uint32_t rk = au_rev9(k);
            st->zr[rk] = er - oi; st->zi[rk] = -(ei + orr);           /* conj(E + i O) */
            if (q != k) {
                uint32_t rq = au_rev9(q);
                st->zr[rq] = er + oi; st->zi[rq] = -(-ei + orr);      /* conj(conj E + i conj O) */
            }
        }
        st->rng = rng;
    } else if (cb < AU_S5) {                          /* inverse FFT: the forward one on the conjugate */
        uint32_t g0 = (cb - AU_S4) * (AU_BFLY / AU_CF);
        au_fft(st->zr, st->zi, g0, g0 + AU_BFLY / AU_CF);
    } else if (cb < AU_S6) {                          /* overlap-add, windowed, from frame end + hop on */
        uint32_t n = (cb - AU_S5) * (AU_N / AU_CO), e = n + AU_N / AU_CO;
        uint32_t o0 = st->fend + AU_HOP;
        for (; n < e; n++) {
            uint32_t m = n >> 1;
            float v = (n & 1u) ? -st->zi[m] : st->zr[m];
            st->ola[(o0 + n) & AU_OMASK] += v * AU_WIN[n] * AU_OSCALE;
        }
    }
    cb++;
    st->cb = cb >= AU_CBS ? 0u : cb;

    /* --- the screen: the reverb's bands as curtains of light, a small piece a callback --- */
    {
        unsigned int *info = _Fx_DLY_Aurora_Info;
        int visible = zv_visible(&st->z, (const uintptr_t *)ctx);
        zv_service(&st->z, info, visible);
        if (!visible) { st->step = 0u; return; }
        if (st->z.phase != ZV_IDLE) return;
        uint32_t step = st->step;
        if (step == 0u) {                             /* background: the header's rule, the dials */
            for (i = 0u; i < 512u; i++) {
                st->z.frame[i] = (unsigned char)((i >> 7) == 1u ? 0x10u : 0u);
                st->z.frame[512u + i] = AUR_BG[i];
            }
            st->pk -= 0.35f;                          /* the loudest column falls ~10 dB a second */
            st->tick++;
            st->step = 1u;
            return;
        }
        if (step == 1u) {                             /* the header: AURORA, then the time or FREEZE */
            uint32_t c;
            unsigned char *ln = st->ln;
            for (i = 0u; i < 64u; i++) ln[i] = AUR_TAGS[i];
            if (st->frz) {
                for (i = 0u; i < 6u; i++) ln[AU_CELL_DECAY + i] = AUR_FREEZE[i];
            } else {                                  /* "12.4S" / " 1.0S" / "60S" */
                int t10 = (int)(st->rt * 10.0f + 0.5f);
                int sm = t10 >= 100 ? 0 : 1;
                int whole = sm ? ((t10 * 6554) >> 16) : (((t10 + 5) * 6554) >> 16);
                int tenth = t10 - ((t10 * 6554) >> 16) * 10;
                uint32_t cpos = AU_CELL_DECAY;
                if (whole >= 10) ln[cpos++] = (unsigned char)(1 + ((whole * 6554) >> 16));
                ln[cpos++] = (unsigned char)(1 + whole - ((whole * 6554) >> 16) * 10);
                if (sm) { ln[cpos++] = AUR_DOT; ln[cpos++] = (unsigned char)(1 + tenth); }
                ln[cpos] = AUR_S;
            }
            for (i = 0u; i < 64u; i++) {
                uint32_t gl = ln[i], x = 1u + 4u * (i & 31u), sh = (i >> 5) * 6u;
                if (!gl) continue;
                for (c = 0u; c < 3u; c++) {
                    uint32_t v = (uint32_t)AUR_FONT[3u * gl + c] << sh;
                    st->z.frame[x + c] |= (unsigned char)v;
                    st->z.frame[ZV_W + x + c] |= (unsigned char)(v >> 8);
                }
            }
            st->step = 2u;
            return;
        }
        {                                             /* the curtains, 8 columns a step (steps 2..17) */
            uint32_t c0 = (step - 2u) * 8u, c, b;
            float floor = st->pk - AU_RANGE, irange = 1.0f / AU_RANGE;
            for (c = c0; c < c0 + 8u && c < AUR_COLS; c++) {
                uint32_t b0 = AUR_B0[c], nb = AUR_NB[c];
                float e = st->en[b0];
                for (b = 1u; b < nb; b++) if (st->en[b0 + b] > e) e = st->en[b0 + b];
                union { float f; uint32_t u; } cv; cv.f = e + 1e-20f;
                float ex = (float)((int)((cv.u >> 23) & 255u) - 127);
                cv.u = (cv.u & 0x7FFFFFu) | 0x3F800000u;
                float m = cv.f - 1.0f;
                float d = 3.0103f * (ex + m * (1.3465552f - 0.3465552f * m));    /* 10 log10 e */
                if (d > st->pk) st->pk = d;
                float lv = (d - floor) * irange;
                if (!(lv > 0.0f)) continue;
                if (lv > 1.0f) lv = 1.0f;
                /* a curtain hangs from a wavy top edge that drifts with time; as long as the band is loud,
                 * its lower hem solid (an aurora's brightest edge), the rest a moving shimmer, a byte (8 rows)
                 * at a time */
                int x = (int)c + 1, blk;
                int y0 = AU_TOP + 2 + (int)(2.4f * AU_COS[((uint32_t)x * 23u + st->tick * 7u) & 1023u]);
                int y1 = y0 + (int)(lv * (float)(AU_BOT - AU_TOP - 4) + 0.5f);
                if (y1 > AU_BOT) y1 = AU_BOT;
                uint32_t k = (uint32_t)(x + (x >> 2)) + st->tick;
                unsigned char shim = (unsigned char)~(0x11u << ((0u - k) & 3u));
                for (blk = y0 >> 3; blk <= y1 >> 3; blk++) {
                    int lo = blk == (y0 >> 3) ? (y0 & 7) : 0, hi = blk == (y1 >> 3) ? (y1 & 7) : 7;
                    unsigned char m = (unsigned char)((0xFFu << lo) & (0xFFu >> (7 - hi)));
                    unsigned char v = (unsigned char)(m & shim);
                    if (blk == (y1 >> 3)) v |= (unsigned char)(1u << hi);
                    st->z.frame[blk * ZV_W + x] |= v;
                }
            }
            if (c < AUR_COLS) { st->step = step + 1u; return; }
#ifdef AURORA_HOST
            { extern void au_host_frame(const unsigned char *f); au_host_frame(st->z.frame); }
#endif
            zv_submit(&st->z);
            st->step = 0u;
        }
    }
}
