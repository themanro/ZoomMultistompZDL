# Aurora

A spectral reverb. A short-time Fourier transform keeps each frequency band's
energy, lets it decay and plays it back with a random phase every frame, so the
sound smears into a tone-coloured wash that can ring for a minute or freeze.
Energy can also move between bands: to the octave up (Shimmer), the octave
down (Sub), the octave and a fifth (Fifth) and the next band up or down
(Detune). It is moved, never copied, so the tail can't grow on its own. After
GuitarML's STM32 spectral reverb (CMSIS-DSP) and Geraint Luff's Atlantis.

MS-70CDR, Delay group, effect ID 424. File: [dist/Aurora.ZDL](../../../dist/Aurora.ZDL).
Not yet tried on the pedal.

## Knobs

| Knob | What it does |
| --- | --- |
| Decay | Reverb time, 1 s to 60 s. 100 freezes the sound: no new input, no decay |
| Tone | How long the highs last: 100 as long as the rest, 0 they die fast |
| Low | Low cut of the wet sound, 0 to about 650 Hz |
| Shimmer | Energy moved to the octave up, each frame |
| Sub | ... to the octave down |
| Fifth | ... to the octave and a fifth up |
| Detune | 50 none; below, the tail drifts down a band (43 Hz) at a time, above it drifts up |
| Width | The right channel takes a copy of the wet sound 8.8 ms later |
| Mix | Dry/wet |

## Screen

The reverb's own band energies as curtains of light, low notes on the left,
each hanging from a wavy edge that drifts and as long as its band is loud; the
header shows the reverb time, or FREEZE. Drawn 8 columns a callback, a byte
(8 rows) at a time, so the screen adds at most ~1,700 emulated cycles.

## DSP

1024 points (512 bands of 43 Hz), a frame every 512 samples, sine windows in
and out. The FFT is a 512-point complex one on the even and odd samples, split
into the real spectrum (as Spectrum does it). One frame's work is spread over
the 64 callbacks until the next, in steps sized from emulator timings: window
(4 callbacks), forward FFT (16), band energies (16), new spectrum and the
inverse's input (8), inverse FFT (16), overlap-add (4). Every callback costs
5,600 to 8,600 emulated cycles with the screen running, whatever the knobs
(Cloud peaks at 8,900). Frames every 256 samples sound a little smoother but
peaked near 24,000, so they're off (`AU_HOP=256` builds them).

Latency 1536 samples (35 ms). In pass-through mode (`-DAU_IDENTITY`) the
output is the input 1536 samples later, within -47 dB (the wet soft clip).
Memory: about 30 KB of the ctx[3] arena, cleared a piece a callback. Stack
frame 60 bytes. The TI build in the emulator matches the desktop build
(-75 dB).

## Building

    python3 src/custom/aurora/build.py

Writes `dist/Aurora.ZDL`, its Effect Manager thumbnail and the generated headers
(`aurora_params.h`, `aurora_art.h`, `aurora_tables.h`); run it before the host
build. `host.c` runs the same C on a computer (WAV in, WAV out, optional screen
frames, `AURORA_FRAMES=dir`):

    cc -O2 -DAURORA_HOST -DZV_HOST -I../../airwindows/common -I../common -o /tmp/aurora_host host.c aurora.c
    /tmp/aurora_host in.wav out.wav [Decay Tone Low Shimmer Sub Fifth Detune Width Mix]
