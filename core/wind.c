/* SPDX-License-Identifier: GPL-3.0-only */
/* Wind: the Breath Router's core in C (see wind.h; router.ts is the original, step for step). */
#include "wind.h"
#include "port.h"

static float clamp01(float x) { return x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; }
static float maxf(float a, float b) { return a > b ? a : b; }
static float minf(float a, float b) { return a < b ? a : b; }
static float absf(float x) { return x < 0.0f ? -x : x; }
static int32_t roundi(float x) { return (int32_t)(x < 0.0f ? x - 0.5f : x + 0.5f); }

/* 2^x (Taylor to the 7th power on 0..1, within 1e-6) and log2 x: enough for curves and time constants */
float wind_exp2(float x)
{
    union { float f; uint32_t u; } r;
    int32_t i;
    float f, p;
    if (x < -126.0f) return 0.0f;
    if (x > 127.0f) x = 127.0f;
    i = (int32_t)x;
    if ((float)i > x) i--;                /* floor */
    f = x - (float)i;
    p = 1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * (0.0096181f + f * (0.0013334f + f * (1.5403e-4f + f * 1.5253e-5f))))));
    r.u = (uint32_t)(i + 127) << 23;
    return r.f * p;
}

float wind_log2(float x)
{
    union { float f; uint32_t u; } v;
    int32_t e;
    float m, t, t2, ln;
    if (x <= 0.0f) return -127.0f;
    v.f = x;
    e = (int32_t)((v.u >> 23) & 0xFFu) - 127;
    v.u = (v.u & 0x7FFFFFu) | 0x3F800000u;   /* the mantissa, 1..2 */
    m = v.f;
    t = (m - 1.0f) / (m + 1.0f), t2 = t * t;  /* ln m = 2 atanh t, |t| <= 1/3 */
    ln = 2.0f * t * (1.0f + t2 * (1.0f / 3.0f + t2 * (1.0f / 5.0f + t2 * (1.0f / 7.0f + t2 * (1.0f / 9.0f + t2 / 11.0f)))));
    return (float)e + ln * 1.4426950f;
}

static float powf_(float a, float b) { return a <= 0.0f ? 0.0f : wind_exp2(b * wind_log2(a)); }
static float smooth_k(float dt, float tau) { return tau <= 0.0f ? 1.0f : 1.0f - wind_exp2(-dt / tau * 1.4426950f); }

void wind_default(wind_cfg *c)
{
    mvane_zero(c, sizeof *c);
    c->source = 2, c->source14 = 1, c->gate_cc = WIND_NO_GATE, c->dequantize = 1;
    c->dropout_ms = 12.0f, c->dropout_from = 0.15f;
    c->deadzone = 0.02f, c->curve = 1.4f, c->ceiling = 1.0f;
    c->attack_ms = 1.5f, c->release_ms = 4.0f, c->smooth_order = 1, c->frame_ms = 3.0f;
    c->dest[0] = (wind_dest){WIND_CC14, 1, 2, 0.0f, 1.0f}, c->n_dest = 1;
    c->pass_through = 1;
    c->bend_deadzone = 0.05f, c->bend_in_up = 1.0f, c->bend_in_down = 1.0f;
    c->bend_up_semis = 2.0f, c->bend_down_semis = 2.0f, c->bend_curve = 1.0f;
    c->bend_range_semis = 2.0f, c->bend_smooth_ms = 6.0f;
}

void wind_preset_zefiro(wind_cfg *c)
{
    c->source_channel = 1, c->source = 2, c->source14 = 0, c->gate_cc = 1, c->drop_cc[0] = 1, c->n_drop = 1;
    c->dropout_ms = 12.0f, c->curve = 1.5f, c->dequantize = 1, c->attack_ms = 2.0f, c->release_ms = 6.0f;
}

void wind_preset_diosynth(wind_cfg *c)
{
    c->source_channel = 5, c->source = 2, c->source14 = 0, c->gate_cc = WIND_NO_GATE, c->drop_cc[0] = 11, c->n_drop = 1;
    c->dropout_ms = 0.0f, c->curve = 1.2f, c->dequantize = 1, c->attack_ms = 3.0f, c->release_ms = 5.0f;
    c->smooth_order = 2;                 /* two stages (Alex, 2026-11-28) */
}

void wind_init(wind_state *s)
{
    uint32_t i;
    mvane_zero(s, sizeof *s);
    s->gate_open = 1, s->sounding = -1, s->bend_ch = -1, s->bend_sent = -1;
    s->dq_quantum = 1.0f / 127.0f;
    for (i = 0; i < WIND_MAX_DEST; i++) s->last_sent[i] = -1;
}

float wind_shape(float x, const wind_cfg *c)
{
    float d = clamp01(c->deadzone), n;
    if (x <= d) return 0.0f;
    n = clamp01((x - d) / (1.0f - d > 0.0f ? 1.0f - d : 1.0f));
    return clamp01(powf_(n, maxf(0.05f, c->curve)) * clamp01(c->ceiling));
}

float wind_shape_bend(float x, const wind_cfg *c)
{
    float d = x - c->bend_zero, n, dz;
    uint8_t up;
    if (d == 0.0f) return 0.0f;
    n = clamp01(absf(d) / maxf(1e-3f, d > 0.0f ? c->bend_in_up : c->bend_in_down));
    dz = minf(0.9f, maxf(0.0f, c->bend_deadzone));
    n = n <= dz ? 0.0f : (n - dz) / (1.0f - dz);
    n = powf_(n, maxf(0.1f, c->bend_curve));
    up = (uint8_t)((d > 0.0f) != (c->bend_invert != 0));
    return up ? n * maxf(0.0f, c->bend_up_semis) : -n * maxf(0.0f, c->bend_down_semis);
}

int32_t wind_bend_value(float semis, float range_semis)
{
    float v = semis / maxf(0.01f, range_semis);
    int32_t n = roundi(8192.0f + (v < 0.0f ? v * 8192.0f : v * 8191.0f));
    return n < 0 ? 0 : n > 16383 ? 16383 : n;
}

static void retarget(wind_state *s, const wind_cfg *c) { s->target = s->gate_open ? wind_shape(s->raw, c) : 0.0f; }

static void dequant_step(wind_state *s, float t, float x)
{
    float base = s->lsb_seen ? 1.0f / 16383.0f : 1.0f / 127.0f, delta, q, dir;
    if (!s->dq_init) {
        s->dq_init = 1, s->dq_prev = s->dq_edge = s->dq_lo = s->dq_hi = x, s->dq_rate = 0.0f, s->dq_t = t;
        s->dq_quantum = base;
        return;
    }
    delta = x - s->dq_prev;
    if (delta == 0.0f) return;
    /* the controller's own step: 1/127 for most, about 1.5/127 for the Diosynth (+1, +2, ...); small steps only */
    if (absf(delta) <= 3.0f * base + 1e-7f) s->dq_quantum = 0.7f * s->dq_quantum + 0.3f * absf(delta);
    q = maxf(base, s->dq_quantum);
    dir = delta > 0.0f ? 1.0f : -1.0f;
    s->dq_edge = x - dir * q * 0.5f;
    s->dq_rate = delta / maxf(1.0f, t - s->dq_t);
    s->dq_lo = x - q * 0.5f, s->dq_hi = x + q * 0.5f;
    s->dq_t = t, s->dq_prev = x;
}

float wind_estimate(const wind_state *s, const wind_cfg *c, float t)
{
    if (!c->dequantize || !s->dq_init) return s->raw;
    return clamp01(minf(s->dq_hi, maxf(s->dq_lo, s->dq_edge + s->dq_rate * (t - s->dq_t))));
}

static void accept_breath(wind_state *s, const wind_cfg *c, float t, float x)
{
    s->raw_in = x;
    if (c->dropout_ms > 0.0f && x <= 0.02f && s->raw >= c->dropout_from) {   /* hold the last value for now */
        if (!s->drop_pending) s->drop_pending = 1, s->drop_at = t;
        return;
    }
    if (s->drop_pending) s->dropouts_ignored++;   /* it came back in time: a glitch */
    s->drop_pending = 0;
    s->raw = x;
    dequant_step(s, t, x);
    retarget(s, c);
}

static int dropped(const wind_cfg *c, uint8_t cc)
{
    uint32_t i;
    for (i = 0; i < c->n_drop && i < WIND_MAX_DROP; i++)
        if (c->drop_cc[i] == cc) return 1;
    return 0;
}

static void note_in(wind_state *s, const wind_cfg *c, float t, wind_msg m, int on, wind_emit out, void *ctx)
{
    uint8_t note = m.d1;
    uint32_t i;
    if (!(c->key_delay_ms > 0.0f)) {
        s->sounding = on ? (int16_t)note : s->sounding == note ? -1 : s->sounding;
        if (c->pass_through) out(ctx, t, m.st, m.d1, m.d2);
        return;
    }
    if (on) {
        if (s->sounding < 0 && !s->has_pending) {          /* the first note of a phrase: no delay */
            s->sounding = note;
            if (c->pass_through) out(ctx, t, m.st, m.d1, m.d2);
            return;
        }
        if (s->has_pending) s->suppressed++;               /* replaced before it ever sounded: a flub */
        if (note == s->sounding) {                         /* back to the note still sounding (A, B, A): keep A, */
            uint32_t k = 0;                                /* drop B and forget A's held-back release */
            s->has_pending = 0;
            for (i = 0; i < s->n_deferred; i++)
                if (s->deferred[i].d1 != note) s->deferred[k++] = s->deferred[i];
            s->n_deferred = (uint8_t)k;
            return;
        }
        s->has_pending = 1, s->pending = m, s->pending_at = t + c->key_delay_ms;
        return;
    }
    if (s->has_pending && s->pending.d1 == note) {         /* let go before it sounded */
        s->has_pending = 0, s->suppressed++;
        if (s->n_deferred) s->sounding = -1;
        for (i = 0; i < s->n_deferred; i++)
            if (c->pass_through) out(ctx, t, s->deferred[i].st, s->deferred[i].d1, s->deferred[i].d2);
        s->n_deferred = 0;
        return;
    }
    if (note == s->sounding) {
        if (s->has_pending) {                              /* keep it legato: its release after the new note */
            if (s->n_deferred < WIND_MAX_DEFER) s->deferred[s->n_deferred++] = m;
            return;
        }
        s->sounding = -1;
    }
    if (c->pass_through) out(ctx, t, m.st, m.d1, m.d2);
}

void wind_input(wind_state *s, const wind_cfg *c, float t, uint8_t st, uint8_t d1, uint8_t d2, wind_emit out, void *ctx)
{
    uint8_t type = st & 0xF0u, ch = (uint8_t)((st & 0x0Fu) + 1u);
    if (st < 0x80u || st >= 0xF0u) return;
    if (!c->source_channel || c->source_channel == ch) {
        if (type == 0x90u || type == 0x80u) {
            wind_msg m = {st, d1, d2};
            note_in(s, c, t, m, type == 0x90u && d2 > 0u, out, ctx);
            return;
        }
        if (type == 0xE0u && c->bend_on) {
            int32_t v = (int32_t)((uint32_t)d2 << 7 | d1) - 8192;
            s->bend_in = v < 0 ? (float)v / 8192.0f : (float)v / 8191.0f;
            s->bend_ch = ch;
            return;
        }
        if (c->source == WIND_SRC_PRESSURE && type == 0xD0u) {
            accept_breath(s, c, t, (float)d1 / 127.0f);
            return;
        }
        if (type == 0xB0u && c->source != WIND_SRC_PRESSURE) {
            if (d1 == c->source) {
                if (c->source14 && c->source < 32u) s->msb[ch - 1u] = d2;
                accept_breath(s, c, t, (float)d2 / 127.0f);
                return;
            }
            if (c->source14 && c->source < 32u && d1 == c->source + 32u) {
                s->lsb_seen = 1;
                accept_breath(s, c, t, (float)((uint32_t)s->msb[ch - 1u] << 7 | d2) / 16383.0f);
                return;
            }
            if (c->gate_cc != WIND_NO_GATE && d1 == c->gate_cc) {
                s->gate_open = (uint8_t)(d2 >= 64u);
                retarget(s, c);
                if (!dropped(c, d1) && c->pass_through) out(ctx, t, st, d1, d2);
                return;
            }
            if (dropped(c, d1)) return;
        }
    }
    if (c->pass_through) out(ctx, t, st, d1, d2);
}

static float pole(const wind_cfg *c, float from, float to, float dt)
{
    float v = from + (to - from) * smooth_k(dt, to > from ? c->attack_ms : c->release_ms);
    return absf(v - to) < 1e-5f ? to : v;
}

void wind_render(wind_state *s, const wind_cfg *c, float until, wind_emit out, void *ctx)
{
    float step = maxf(0.5f, c->frame_ms), t, dt;
    uint32_t i;
    if (!s->have_frame) s->have_frame = 1, s->last_frame_t = until - step;
    for (t = s->last_frame_t + step; t <= until + 1e-4f; t += step) {
        if (s->drop_pending && t - s->drop_at >= c->dropout_ms) {   /* no recovery in time: a real release */
            s->drop_pending = 0, s->raw = 0.0f;
            dequant_step(s, t, 0.0f);
        }
        s->target = s->gate_open ? wind_shape(wind_estimate(s, c, t), c) : 0.0f;
        dt = t - s->last_frame_t;
        if (c->smooth_order == 2) s->value1 = pole(c, s->value1, s->target, dt), s->value = pole(c, s->value, s->value1, dt);
        else s->value = s->value1 = pole(c, s->value, s->target, dt);
        s->last_frame_t = t;

        if (s->has_pending && t >= s->pending_at) {        /* a held-back note whose delay has run out */
            if (c->pass_through) {
                out(ctx, t, s->pending.st, s->pending.d1, s->pending.d2);
                for (i = 0; i < s->n_deferred; i++) out(ctx, t, s->deferred[i].st, s->deferred[i].d1, s->deferred[i].d2);
            }
            s->sounding = s->pending.d1, s->has_pending = 0, s->n_deferred = 0;
        }
        if (c->bend_on && s->bend_ch > 0) {
            float goal = c->bend_block ? 0.0f : wind_shape_bend(s->bend_in, c), k = smooth_k(dt, c->bend_smooth_ms);
            int32_t n;
            s->bend_semis1 += (goal - s->bend_semis1) * k;
            s->bend_semis += (s->bend_semis1 - s->bend_semis) * k;
            if (absf(s->bend_semis - goal) < 1e-4f) s->bend_semis = s->bend_semis1 = goal;
            n = wind_bend_value(s->bend_semis, c->bend_range_semis);
            if (n != s->bend_sent) {
                s->bend_sent = n;
                out(ctx, t, (uint8_t)(0xE0u | ((uint32_t)(s->bend_ch - 1) & 15u)), (uint8_t)(n & 0x7F), (uint8_t)(n >> 7));
            }
        }
        for (i = 0; i < c->n_dest && i < WIND_MAX_DEST; i++) {
            const wind_dest *d = &c->dest[i];
            float lo = clamp01(d->min), hi = clamp01(d->max), x = lo + (hi - lo) * s->value;
            uint8_t ch = (uint8_t)((d->channel < 1u ? 1u : d->channel > 16u ? 16u : d->channel) - 1u);
            int32_t n = roundi(x * (d->kind == WIND_CC14 ? 16383.0f : 127.0f));
            if (s->last_sent[i] == n) continue;
            s->last_sent[i] = n;
            if (d->kind == WIND_CC7) out(ctx, t, (uint8_t)(0xB0u | ch), d->cc & 0x7Fu, (uint8_t)n);
            else if (d->kind == WIND_CC14) {
                out(ctx, t, (uint8_t)(0xB0u | ch), d->cc & 0x1Fu, (uint8_t)(n >> 7));
                out(ctx, t, (uint8_t)(0xB0u | ch), (uint8_t)((d->cc & 0x1Fu) + 32u), (uint8_t)(n & 0x7F));
            } else out(ctx, t, (uint8_t)(0xD0u | ch), (uint8_t)n, 0);
        }
    }
}
