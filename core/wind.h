/* SPDX-License-Identifier: GPL-3.0-only */
/* Wind: a breath controller's MIDI, cleaned up before a synth hears it. The C port of the Breath Router's core
 * (music-suite examples/breath-router/src/router.ts), the same stages, the same tests (core/wind_test.c), so the
 * page, this firmware and a plugin made from it behave alike. Portable C99, freestanding: no allocation, no library,
 * no clock (the caller gives times in ms).
 *
 *   0. Dropout filter: a fall to 0 that comes back within dropout_ms is ignored (the Zefiro's hard-blow glitch).
 *   1. Shape: deadzone, curve (> 1: quieter low and middle), ceiling.
 *   1b. Dequantize: a stepped controller reports a new value as the breath crosses into the next step; the estimate
 *      starts on that boundary and keeps moving at the rate the last steps implied, never leaving the step.
 *   2. Smooth: one or two one-pole stages toward the shaped value, attack and release apart, at frame_ms.
 *   3. Gate: a lip sensor CC can close the breath.
 *   3b. Key delay: a legato note change is held key_delay_ms; a note replaced within it never sounds (a flub), and
 *      the old note's release waits for the new note, so legato stays legato.
 *   4. Route: up to WIND_MAX_DEST destinations (7-bit CC, 14-bit CC pair, channel pressure).
 *   5. Bend: the controller's pitch bend (bite or lip) gets a rest point, a deadzone, travel each way, a curve and
 *      semitones up and down for the synth's bend range, two-stage smoothing, and leaves as 14-bit bend.
 *
 * Everything else on the source channel passes through, apart from the breath (and its LSB), the gate if it is
 * listed in drop_cc, and the drop_cc list (the Diosynth repeats its breath on CC11). */
#ifndef MVANE_WIND_H
#define MVANE_WIND_H

#include <stdint.h>

#define WIND_MAX_DEST 4u
#define WIND_MAX_DROP 8u
#define WIND_MAX_DEFER 8u
#define WIND_SRC_PRESSURE 0xFFu           /* source: channel pressure instead of a CC */
#define WIND_NO_GATE 0xFFu

enum { WIND_CC7, WIND_CC14, WIND_PRESSURE };
typedef struct { uint8_t kind, channel, cc; float min, max; } wind_dest;   /* channel 1..16; cc14: 0..31 (LSB +32) */

typedef struct {
    uint8_t source_channel;              /* 1..16, 0 any */
    uint8_t source;                      /* CC number, or WIND_SRC_PRESSURE */
    uint8_t source14;                    /* also take CC n + 32 as its LSB */
    uint8_t gate_cc;                     /* WIND_NO_GATE: none */
    uint8_t drop_cc[WIND_MAX_DROP], n_drop;
    uint8_t dequantize;
    float dropout_ms, dropout_from;      /* 0: no dropout filter; only falls from at least dropout_from count */
    float deadzone, curve, ceiling;
    float attack_ms, release_ms;         /* each stage's time constant */
    uint8_t smooth_order;                /* 1 or 2 stages */
    float frame_ms;
    wind_dest dest[WIND_MAX_DEST];
    uint8_t n_dest;
    uint8_t pass_through;
    float key_delay_ms;                  /* 0: off */
    /* bend (step 5); off: bend passes through */
    uint8_t bend_on, bend_invert, bend_block;   /* bend_block (with bend_on): no bend at all, held at the centre */
    float bend_zero, bend_deadzone, bend_in_up, bend_in_down, bend_up_semis, bend_down_semis, bend_curve;
    float bend_range_semis, bend_smooth_ms;
} wind_cfg;

typedef struct { uint8_t st, d1, d2; } wind_msg;

typedef struct {
    float raw_in, raw, target, value, value1;
    uint8_t gate_open, drop_pending, dq_init, lsb_seen;
    float drop_at;
    float last_frame_t; uint8_t have_frame;
    int32_t last_sent[WIND_MAX_DEST];
    uint8_t msb[16];
    float dq_prev, dq_edge, dq_rate, dq_t, dq_lo, dq_hi, dq_quantum;
    /* key delay */
    int16_t sounding;                    /* -1: none */
    uint8_t has_pending; wind_msg pending; float pending_at;
    wind_msg deferred[WIND_MAX_DEFER]; uint8_t n_deferred;
    uint32_t suppressed, dropouts_ignored;
    /* bend */
    float bend_in, bend_semis, bend_semis1; int16_t bend_ch; int32_t bend_sent;
} wind_state;

/* Called for every message the router sends: pass-through at input time, shaped breath and bend on frames. 2-byte
 * messages (channel pressure) leave d2 0. */
typedef void (*wind_emit)(void *ctx, float t_ms, uint8_t st, uint8_t d1, uint8_t d2);

void wind_default(wind_cfg *c);
void wind_preset_zefiro(wind_cfg *c);    /* measured starting points (Manifold's probe, 2026-11-28) */
void wind_preset_diosynth(wind_cfg *c);
void wind_init(wind_state *s);

/* One incoming channel message (system messages: the caller's to pass on). */
void wind_input(wind_state *s, const wind_cfg *c, float t, uint8_t st, uint8_t d1, uint8_t d2, wind_emit out, void *ctx);
/* Frames up to `until`, on multiples of frame_ms; each sends only what changed. */
void wind_render(wind_state *s, const wind_cfg *c, float until, wind_emit out, void *ctx);

float wind_shape(float x, const wind_cfg *c);              /* step 1, 0..1 in and out */
float wind_estimate(const wind_state *s, const wind_cfg *c, float t);   /* step 1b */
float wind_shape_bend(float x, const wind_cfg *c);         /* step 5: incoming -1..1 to semitones */
int32_t wind_bend_value(float semis, float range_semis);   /* semitones to 14-bit bend */
float wind_exp2(float x);                                  /* (its own maths: no library) */
float wind_log2(float x);

#endif
