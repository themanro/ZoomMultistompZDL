/*
 * zoom_time_sync.h -- Unified 3-zone Time parameter helper for Zoom MS ZDLs.
 *
 * Raw UI integer mapping (stored by synthesized LineSel handler as raw * 0.01f):
 *   raw == 0        : SYNC -- reads live BPM from MIDISTOMP ZMT block at
 *                     0x1181FF00 (MIDI Clock / Tap Tempo / patch TEMPO),
 *                     falling back to 120.0 BPM on stock firmware.
 *   1 <= raw <= 201 : Manual BPM (40 .. 240 BPM), combined with Div.
 *   raw >= 202      : Direct free time in milliseconds (Div bypassed):
 *                       eff = raw + ((start_ms - 10) >> 1)
 *                       202..247 -> 10..100 ms   (2 ms step)
 *                       248..327 -> 105..500 ms  (5 ms step)
 *                       >= 328   -> 510+ ms      (10 ms step)
 *
 * Hardware safety (docs/SAFE-DSP-RULES.md):
 *   - All helpers pinned with FUNC_ALWAYS_INLINE on TI cl6x.
 *   - Zero float->unsigned casts (signed int casts emit SPTRUNC).
 *   - Zero runtime variable divides or libm calls.
 *   - Pedal GetString formatter writes ASCII byte-by-byte (<= 5 chars, zero
 *     .const string pointer relocations, constant unsigned divisions only).
 */

#ifndef ZOOM_TIME_SYNC_H
#define ZOOM_TIME_SYNC_H

#include <stdint.h>

#ifdef __TI_COMPILER_VERSION__
#define ZTS_DO_PRAGMA(x) _Pragma(#x)
#define ZTS_EXPAND_PRAGMA(x) ZTS_DO_PRAGMA(x)
#define ZTS_ALWAYS_INLINE(func) ZTS_EXPAND_PRAGMA(FUNC_ALWAYS_INLINE(func))
#else
#define ZTS_ALWAYS_INLINE(func)
#endif

#define ZOOM_ZMT_ADDR  0x1181FF00u
#define ZOOM_ZMT_MAGIC 0x5A4D5401u

#define ZOOM_TIME_RAW_SYNC     0
#define ZOOM_TIME_RAW_BPM_MIN  1
#define ZOOM_TIME_RAW_BPM_MAX  201
#define ZOOM_TIME_RAW_MS_START 202

ZTS_ALWAYS_INLINE(zoom_time_raw_from_param)
static inline int zoom_time_raw_from_param(float param_val, int fallback_raw, int max_raw)
{
    if (!(param_val >= 0.0f && param_val <= 10.0f)) return fallback_raw;
    int raw = (int)(param_val * 100.0f + 0.5f);
    if (raw < 0) return 0;
    if (raw > max_raw) return max_raw;
    return raw;
}

ZTS_ALWAYS_INLINE(zoom_zmt_bpm)
static inline float zoom_zmt_bpm(float fallback_bpm)
{
#ifdef __TI_COMPILER_VERSION__
    volatile const uint32_t *zmt = (volatile const uint32_t *)(uintptr_t)ZOOM_ZMT_ADDR;
    if (zmt[0] != ZOOM_ZMT_MAGIC) return fallback_bpm;
    int tries;
    for (tries = 0; tries < 4; tries++) {
        uint32_t seq = zmt[1];
        if ((seq & 1u) != 0u) continue;
        uint32_t bpm100 = zmt[5];
        if (zmt[1] == seq) {
            if (bpm100 < 4000u) bpm100 = 4000u;
            else if (bpm100 > 25000u) bpm100 = 25000u;
            return (float)((int)bpm100) * 0.01f;
        }
    }
#endif
    return fallback_bpm;
}

ZTS_ALWAYS_INLINE(zoom_time_raw_to_ms)
static inline int zoom_time_raw_to_ms(int raw, int start_ms)
{
    int eff = raw + ((start_ms - 10) >> 1);
    int ms;
    if (eff <= 247) {
        ms = 10 + (eff - 202) * 2;
    } else if (eff <= 327) {
        ms = 105 + (eff - 248) * 5;
    } else {
        ms = 510 + (eff - 328) * 10;
    }
    if (ms < start_ms) ms = start_ms;
    return ms;
}

ZTS_ALWAYS_INLINE(zoom_time_format_pedal)
static inline int zoom_time_format_pedal(unsigned int value,
                                         unsigned int start_ms,
                                         unsigned int max_raw,
                                         char *out)
{
    if (value > max_raw) value = max_raw;

    if (value == 0u) {
        out[0] = 'S';
        out[1] = 'Y';
        out[2] = 'N';
        out[3] = 'C';
        out[4] = '\0';
        return 4;
    }

    if (value <= 201u) {
        unsigned int bpm = 39u + value;
        if (bpm >= 100u) {
            unsigned int h = bpm / 100u;
            unsigned int rem = bpm - h * 100u;
            unsigned int t = rem / 10u;
            unsigned int u = rem - t * 10u;
            out[0] = (char)('0' + h);
            out[1] = (char)('0' + t);
            out[2] = (char)('0' + u);
            out[3] = 'B';
            out[4] = '\0';
            return 4;
        } else {
            unsigned int t = bpm / 10u;
            unsigned int u = bpm - t * 10u;
            out[0] = (char)('0' + t);
            out[1] = (char)('0' + u);
            out[2] = 'B';
            out[3] = '\0';
            return 3;
        }
    }

    unsigned int ms = (unsigned int)zoom_time_raw_to_ms((int)value, (int)start_ms);
    if (ms < 100u) {
        unsigned int t = ms / 10u;
        unsigned int u = ms - t * 10u;
        out[0] = (char)('0' + t);
        out[1] = (char)('0' + u);
        out[2] = 'm';
        out[3] = '\0';
        return 3;
    }
    if (ms < 1000u) {
        unsigned int h = ms / 100u;
        unsigned int rem = ms - h * 100u;
        unsigned int t = rem / 10u;
        unsigned int u = rem - t * 10u;
        out[0] = (char)('0' + h);
        out[1] = (char)('0' + t);
        out[2] = (char)('0' + u);
        out[3] = 'm';
        out[4] = '\0';
        return 4;
    }

    unsigned int cs = ms / 10u;
    unsigned int sec = cs / 100u;
    unsigned int rem = cs - sec * 100u;
    unsigned int d1 = rem / 10u;
    unsigned int d2 = rem - d1 * 10u;
    out[0] = (char)('0' + sec);
    out[1] = '.';
    out[2] = (char)('0' + d1);
    out[3] = (char)('0' + d2);
    out[4] = 's';
    out[5] = '\0';
    return 5;
}

#endif /* ZOOM_TIME_SYNC_H */
