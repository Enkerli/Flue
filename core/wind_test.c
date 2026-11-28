/* SPDX-License-Identifier: GPL-3.0-only */
/* Desktop checks for wind (core/wind.c), the Breath Router's tests (router.test.ts) in C: shape, the dropout filter,
 * smoothing, the gate, pass-through, a 14-bit source, destinations, dequantize, key delay, two smoothing stages,
 * bend. Plus its own maths against the library's. */
#include "wind.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>

#define NEAR(a, b, e) (fabs((double)(a) - (double)(b)) <= (e))

typedef struct { float t; uint8_t st, d1, d2; } ev;
typedef struct { ev e[4096]; unsigned n; } sink;
static void put(void *ctx, float t, uint8_t st, uint8_t d1, uint8_t d2)
{
    sink *k = (sink *)ctx;
    if (k->n < 4096u) k->e[k->n++] = (ev){t, st, d1, d2};
}

/* the tests' config: dequantize off (older checks are exact), one 7-bit CC2 on channel 1 */
static wind_cfg cfg(void)
{
    wind_cfg c;
    wind_default(&c);
    c.dequantize = 0;
    c.dest[0] = (wind_dest){WIND_CC7, 1, 2, 0.0f, 1.0f}, c.n_dest = 1;
    return c;
}

/* feed (t, CC2 value) on channel 1, rendering as it goes; the last 7-bit breath output per frame after the start */
static unsigned run(const wind_cfg *c, const float (*evs)[2], unsigned n, float until, float *tt, int *vv)
{
    static sink k;
    wind_state s;
    unsigned i, m = 0;
    wind_init(&s);
    k.n = 0;
    for (i = 0; i < n; i++) {
        wind_render(&s, c, evs[i][0], put, &k);
        wind_input(&s, c, evs[i][0], 0xB0, 2, (uint8_t)evs[i][1], put, &k);
    }
    wind_render(&s, c, until, put, &k);
    for (i = 0; i < k.n; i++)
        if (k.e[i].st == 0xB0 && k.e[i].d1 == 2 && k.e[i].t > evs[0][0]) tt[m] = k.e[i].t, vv[m++] = k.e[i].d2;
    return m;
}

static int cc14_at(const sink *k, unsigned i) { return k->e[i].d2 << 7 | k->e[i + 1].d2; }   /* MSB, then LSB */

int main(void)
{
    static float tt[4096];
    static int vv[4096];
    unsigned i, n;

    {   /* its own maths */
        float x;
        for (x = -20.0f; x < 20.0f; x += 0.37f) assert(NEAR(wind_exp2(x), exp2(x), 3e-6 * exp2(x)));
        for (x = 1e-4f; x < 1e4f; x *= 1.7f) assert(NEAR(wind_log2(x), log2(x), 2e-5));
    }
    {   /* shape: deadzone, curve, ceiling; monotonic */
        wind_cfg c = cfg();
        float prev = -1.0f, y;
        c.deadzone = 0.1f, c.curve = 2.0f, c.ceiling = 1.0f;
        assert(wind_shape(0.05f, &c) == 0.0f);
        assert(NEAR(wind_shape(1.0f, &c), 1.0, 1e-5));
        assert(NEAR(wind_shape(0.55f, &c), 0.25, 1e-5));
        c.ceiling = 0.8f;
        assert(NEAR(wind_shape(1.0f, &c), 0.8, 1e-5));
        c.deadzone = 0.02f, c.curve = 1.4f, c.ceiling = 1.0f;
        for (i = 0; i <= 100; i++) assert((y = wind_shape((float)i / 100.0f, &c)) >= prev), prev = y;
    }
    {   /* dropout filter: ignores 127 -> 0 -> 70 within 10 ms; a real release after the window; can be off */
        wind_cfg c = cfg();
        static const float a[3][2] = {{0, 127}, {100, 0}, {110, 70}}, b[2][2] = {{0, 100}, {50, 0}};
        c.curve = 1, c.deadzone = 0, c.attack_ms = 0, c.release_ms = 0, c.frame_ms = 1, c.dropout_ms = 12;
        n = run(&c, a, 3, 140, tt, vv);
        for (i = 0; i < n; i++) assert(vv[i] != 0);
        assert(vv[n - 1] == 70);
        n = run(&c, b, 2, 100, tt, vv);
        for (i = 0; i < n && vv[i] != 0; i++) {}
        assert(i < n && tt[i] >= 62 && tt[i] <= 63);
        c.dropout_ms = 0;
        n = run(&c, b, 2, 60, tt, vv);
        for (i = 0; i < n && vv[i] != 0; i++) {}
        assert(i < n && tt[i] <= 51);
    }
    {   /* smoothing: a 7-bit step becomes many 14-bit values, rising; only changes are sent */
        static sink k;
        wind_cfg c = cfg();
        wind_state s;
        int prev = -1;
        c.curve = 1, c.deadzone = 0, c.attack_ms = 4, c.dest[0].kind = WIND_CC14;
        wind_init(&s), k.n = 0;
        wind_render(&s, &c, 0, put, &k);
        k.n = 0;
        wind_input(&s, &c, 0, 0xB0, 2, 64, put, &k);
        wind_render(&s, &c, 30, put, &k);
        assert(k.n / 2 > 5 && k.e[0].d1 == 2 && k.e[1].d1 == 34);
        for (i = 0; i + 1 < k.n; i += 2) assert(cc14_at(&k, i) > prev), prev = cc14_at(&k, i);
        assert(prev > 8000);
        c = cfg(), c.attack_ms = 0, c.release_ms = 0;
        wind_init(&s), k.n = 0;
        wind_input(&s, &c, 0, 0xB0, 2, 90, put, &k);
        wind_render(&s, &c, 0, put, &k);
        assert(k.n == 1);
        wind_render(&s, &c, 50, put, &k);
        assert(k.n == 1);
    }
    {   /* gate: closes and reopens the breath */
        static sink k;
        wind_cfg c = cfg();
        wind_state s;
        c.gate_cc = 1, c.attack_ms = 0, c.release_ms = 0, c.curve = 1, c.deadzone = 0;
        wind_init(&s), k.n = 0;
        wind_input(&s, &c, 0, 0xB0, 2, 100, put, &k);
        wind_render(&s, &c, 0, put, &k);
        assert(k.e[k.n - 1].d2 == 100);
        wind_input(&s, &c, 5, 0xB0, 1, 0, put, &k);
        wind_render(&s, &c, 10, put, &k);
        assert(k.e[k.n - 1].d1 == 2 && k.e[k.n - 1].d2 == 0);
        wind_input(&s, &c, 15, 0xB0, 1, 127, put, &k);
        wind_render(&s, &c, 20, put, &k);
        assert(k.e[k.n - 1].d2 == 100);
    }
    {   /* pass-through (the Diosynth preset): breath and CC11 consumed, the rest passes; a 14-bit source */
        static sink k;
        wind_cfg c = cfg();
        wind_state s;
        wind_preset_diosynth(&c);
        wind_init(&s), k.n = 0;
        wind_input(&s, &c, 0, 0xB4, 2, 50, put, &k), assert(k.n == 0);
        wind_input(&s, &c, 0, 0xB4, 11, 50, put, &k), assert(k.n == 0);
        wind_input(&s, &c, 0, 0x94, 62, 99, put, &k), assert(k.n == 1 && k.e[0].st == 0x94);
        wind_input(&s, &c, 0, 0xE4, 0, 70, put, &k), assert(k.n == 2 && k.e[1].st == 0xE4);   /* bend off: passes */
        wind_input(&s, &c, 0, 0xB0, 2, 50, put, &k), assert(k.n == 3);                     /* another channel */
        c = cfg(), c.source14 = 1, c.curve = 1, c.deadzone = 0, c.attack_ms = 0, c.release_ms = 0, c.dest[0].kind = WIND_CC14;
        wind_init(&s), k.n = 0;
        wind_input(&s, &c, 0, 0xB0, 2, 64, put, &k);
        wind_input(&s, &c, 0.5f, 0xB0, 34, 100, put, &k);
        wind_render(&s, &c, 1, put, &k);
        assert(cc14_at(&k, k.n - 2) == (64 << 7 | 100));
    }
    {   /* destinations: one breath, several targets with their own ranges */
        static sink k;
        wind_cfg c = cfg();
        wind_state s;
        c.attack_ms = 0, c.release_ms = 0, c.curve = 1, c.deadzone = 0;
        c.dest[1] = (wind_dest){WIND_CC7, 2, 52, 0.25f, 0.75f}, c.dest[2] = (wind_dest){WIND_PRESSURE, 1, 0, 0, 1}, c.n_dest = 3;
        wind_init(&s), k.n = 0;
        wind_input(&s, &c, 0, 0xB0, 2, 127, put, &k);
        wind_render(&s, &c, 0, put, &k);
        assert(k.n == 3 && k.e[0].st == 0xB0 && k.e[0].d2 == 127 && k.e[1].st == 0xB1 && k.e[1].d1 == 52 &&
               k.e[1].d2 == 95 && k.e[2].st == 0xD0 && k.e[2].d1 == 127);
    }
    {   /* dequantize: 40 ms steps become a ramp; no lag; never leaves the step */
        static sink k;
        wind_cfg c = cfg();
        wind_state s;
        float t, worst_on = 0, worst_off = 0, last;
        unsigned on_n = 0, off_n = 0, pass;
        c.curve = 1, c.deadzone = 0, c.attack_ms = 0, c.release_ms = 0, c.frame_ms = 3, c.dropout_ms = 0;
        c.dest[0].kind = WIND_CC14;
        for (pass = 0; pass < 2; pass++) {
            int v, prev = -1;
            c.dequantize = (uint8_t)(pass == 0);
            wind_init(&s), k.n = 0;
            for (i = 0, v = 20; v <= 40; i++, v++) wind_render(&s, &c, (float)(i * 40), put, &k), wind_input(&s, &c, (float)(i * 40), 0xB0, 2, (uint8_t)v, put, &k);
            wind_render(&s, &c, 21 * 40, put, &k);
            last = -1;
            for (i = 0; i + 1 < k.n; i += 2) {
                if (k.e[i].t <= 60 || k.e[i].t >= 780) continue;
                if (last >= 0) {
                    if (pass == 0) worst_on = fmaxf(worst_on, k.e[i].t - last), on_n++;
                    else worst_off = fmaxf(worst_off, k.e[i].t - last), off_n++;
                }
                if (pass == 0) assert(cc14_at(&k, i) >= prev), prev = cc14_at(&k, i);
                last = k.e[i].t;
            }
        }
        assert(worst_off >= 36 && worst_on <= 6 && on_n > off_n * 8);
        c.dequantize = 1;
        wind_init(&s);
        wind_input(&s, &c, 0, 0xB0, 2, 60, put, &k), wind_input(&s, &c, 40, 0xB0, 2, 61, put, &k);
        assert(NEAR(wind_estimate(&s, &c, 40) * 127.0f, 60.5, 0.05));
        wind_init(&s);
        wind_input(&s, &c, 0, 0xB0, 2, 50, put, &k), wind_input(&s, &c, 40, 0xB0, 2, 51, put, &k);
        wind_input(&s, &c, 80, 0xB0, 2, 50, put, &k);
        for (t = 80; t < 400; t += 7) {
            float v = wind_estimate(&s, &c, t) * 127.0f;
            assert(v >= 49.5f - 1e-3f && v <= 50.5f + 1e-3f);
        }
    }
    {   /* key delay: off passes; the first note is never delayed; a flub is swallowed and legato kept; exact delay */
        static sink k;
        wind_cfg c = cfg();
        wind_state s;
        float t, t_off60 = -1, t_on64 = -1;
        unsigned j, on62 = 0;
        static const struct { float t; uint8_t note, vel; } flub[] = {{0, 60, 90}, {100, 62, 90}, {104, 60, 0}, {105, 64, 90}, {109, 62, 0}};
        c.key_delay_ms = 8, c.source_channel = 5, c.frame_ms = 1, c.n_dest = 0;
        wind_init(&s), k.n = 0;
        for (t = 0, j = 0; t <= 140; t++) {
            while (j < 5 && flub[j].t <= t) wind_input(&s, &c, flub[j].t, 0x94, flub[j].note, flub[j].vel, put, &k), j++;
            wind_render(&s, &c, t, put, &k);
        }
        for (i = 0; i < k.n; i++) {
            if (k.e[i].d1 == 62 && k.e[i].d2) on62++;
            if (k.e[i].d1 == 64 && k.e[i].d2) t_on64 = k.e[i].t;
            if (k.e[i].d1 == 60 && !k.e[i].d2) t_off60 = k.e[i].t;
        }
        assert(on62 == 0 && NEAR(t_on64, 113, 0.01) && t_off60 >= 113 && s.suppressed == 1);
        {   /* A -> B -> A: A keeps sounding, B never does, A is neither struck again nor cut */
            static const struct { float t; uint8_t note, vel; } aba[] = {{0, 60, 90}, {100, 62, 90}, {104, 60, 0}, {106, 60, 90}, {108, 62, 0}, {300, 60, 0}};
            unsigned ons = 0, offs60 = 0, j2;
            float t_off = -1;
            wind_init(&s), k.n = 0;
            for (t = 0, j2 = 0; t <= 320; t++) {
                while (j2 < 6 && aba[j2].t <= t) wind_input(&s, &c, aba[j2].t, 0x94, aba[j2].note, aba[j2].vel, put, &k), j2++;
                wind_render(&s, &c, t, put, &k);
            }
            for (i = 0; i < k.n; i++) {
                if (k.e[i].d2 && (k.e[i].st & 0xF0) == 0x90) ons++;
                if (k.e[i].d1 == 60 && !k.e[i].d2) offs60++, t_off = k.e[i].t;
            }
            assert(ons == 1 && offs60 == 1 && NEAR(t_off, 300, 0.01) && s.suppressed == 1);
        }
        c.key_delay_ms = 7;
        wind_init(&s), k.n = 0;
        for (t = 0; t <= 230; t++) {
            if (t == 0) wind_input(&s, &c, 0, 0x94, 60, 90, put, &k);
            if (t == 200) wind_input(&s, &c, 200, 0x94, 62, 90, put, &k);
            if (t == 205) wind_input(&s, &c, 205, 0x94, 60, 0, put, &k);
            wind_render(&s, &c, t, put, &k);
        }
        for (i = 0; i < k.n; i++)
            if (k.e[i].d1 == 62 && k.e[i].d2) assert(NEAR(k.e[i].t, 207, 0.01));
        c.key_delay_ms = 8;
        wind_init(&s), k.n = 0;
        wind_render(&s, &c, 0, put, &k);
        wind_input(&s, &c, 10, 0x94, 60, 90, put, &k);
        assert(k.n == 1 && NEAR(k.e[0].t, 10, 0.01));
    }
    {   /* two smoothing stages: gentler start, no overshoot, the same destination */
        wind_cfg c = cfg();
        static const float jump[2][2] = {{0, 0}, {10, 127}};
        static float t2[4096];
        static int v2[4096];
        unsigned n2, a = 0, b = 0;
        int mx = 0;
        c.attack_ms = 4, c.release_ms = 4, c.frame_ms = 1, c.curve = 1, c.deadzone = 0;
        n = run(&c, jump, 2, 80, tt, vv);
        c.smooth_order = 2;
        n2 = run(&c, jump, 2, 80, t2, v2);
        for (i = 0; i < n && tt[i] <= 12; i++) a = (unsigned)vv[i];
        for (i = 0; i < n2 && t2[i] <= 12; i++) b = (unsigned)v2[i];
        for (i = 0; i < n2; i++) mx = v2[i] > mx ? v2[i] : mx;
        assert(b < a && mx == 127 && v2[n2 - 1] == 127);
    }
    {   /* bend: rest point, deadzone, travel and semitones each way; lip zero; invert; 14-bit; consumed and smoothed */
        static sink k;
        wind_cfg c;
        wind_state s;
        int32_t v;
        wind_default(&c);
        c.bend_on = 1, c.bend_zero = 0.1f, c.bend_deadzone = 0.2f, c.bend_in_up = 0.5f, c.bend_in_down = 0.4f;
        c.bend_up_semis = 2, c.bend_down_semis = 1;
        assert(wind_shape_bend(0.1f, &c) == 0.0f && wind_shape_bend(0.15f, &c) == 0.0f);
        assert(NEAR(wind_shape_bend(0.6f, &c), 2, 1e-4) && NEAR(wind_shape_bend(0.9f, &c), 2, 1e-4));
        assert(NEAR(wind_shape_bend(-0.3f, &c), -1, 1e-4) && NEAR(wind_shape_bend(0.4f, &c), 1, 1e-4));
        wind_default(&c);
        c.bend_on = 1, c.bend_down_semis = 0, c.bend_deadzone = 0;
        assert(NEAR(wind_shape_bend(-1, &c), 0, 1e-6) && NEAR(wind_shape_bend(1, &c), 2, 1e-4));
        c.bend_invert = 1;
        assert(NEAR(wind_shape_bend(-1, &c), 2, 1e-4));
        assert(wind_bend_value(0, 2) == 8192 && wind_bend_value(2, 2) == 16383 && wind_bend_value(-2, 2) == 0);
        assert(wind_bend_value(1, 2) == 8192 + 4096 && wind_bend_value(1, 48) == 8192 + 171);
        wind_default(&c);
        c.bend_on = 1, c.bend_deadzone = 0, c.bend_smooth_ms = 2, c.frame_ms = 1, c.n_dest = 0;
        wind_init(&s), k.n = 0;
        wind_render(&s, &c, 0, put, &k);
        wind_input(&s, &c, 0, 0xE4, 0, 0x60, put, &k);
        assert(k.n == 0);
        wind_render(&s, &c, 40, put, &k);
        v = (int32_t)(k.e[k.n - 1].d2 << 7 | k.e[k.n - 1].d1) - 8192;
        assert(k.e[k.n - 1].st == 0xE4 && v == 4096 && k.n > 3);
        c.bend_block = 1;                                  /* bend off: dropped, the synth held at the centre */
        wind_init(&s), k.n = 0;
        wind_render(&s, &c, 0, put, &k);
        wind_input(&s, &c, 0, 0xE4, 0, 0x7F, put, &k);
        wind_render(&s, &c, 20, put, &k);
        assert(k.n == 1 && k.e[0].st == 0xE4 && k.e[0].d1 == 0 && k.e[0].d2 == 64);
    }
    printf("wind_test: all checks passed\n");
    return 0;
}
