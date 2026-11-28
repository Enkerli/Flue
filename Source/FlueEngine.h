#pragma once
// FlueEngine: the Breath Router's C core (core/wind.c) on a plugin's MIDI blocks. No JUCE here, so
// tests/engine_test.cpp can check it on its own.
//
// Time: the core counts in float milliseconds. The engine keeps the plugin's clock in double milliseconds
// (samples processed, from 0) and gives the core times relative to an origin it moves on every 8.192 s, shifting
// the core's stored times to match, so a float never has to hold more than ~25 s (0.002 ms precision) however
// long the session runs.
//
// Order: inside a block every input event is handled at its own time. The core's frames up to that time are
// rendered first, then the event goes in; what the core sends (frames on the frame grid, pass-through at the
// event's time, a key-delayed note on the frame where its delay runs out, with the releases it held back) goes
// out at the sample its time falls on, never earlier than what was already sent. So output stays in the order the
// core made it: an off never overtakes its own on, within a block or across blocks.

#include <cstdint>
#include <cstring>
#include <cmath>

extern "C" {
#include "../core/wind.h"
}

namespace flue
{

/** Where the engine's output goes. midi(): in sample order. frame(), input(): readouts, for the panel. */
struct Sink
{
    virtual ~Sink() = default;
    virtual void midi (int samplePos, const uint8_t* data, int size) = 0;
    virtual void frame (double tMs, float breath, float bendSemis) { (void) tMs; (void) breath; (void) bendSemis; }
    virtual void input (double tMs, const uint8_t* data, int size) { (void) tMs; (void) data; (void) size; }
};

class Engine
{
public:
    static constexpr double rebaseMs = 8192.0;   // a power of two: subtracting it from the core's times is exact

    Engine()
    {
        wind_default (&cfg);
        wind_preset_diosynth (&cfg);   // where the panel starts too (Alex plays a Diosynth)
        wind_init (&st);
    }

    void setSampleRate (double sr) { sampleRate = sr > 0.0 ? sr : 48000.0; }

    const wind_cfg& config() const { return cfg; }
    const wind_state& state() const { return st; }
    double nowMs() const { return blockStartMs; }
    uint32_t sentCount() const { return sent; }

    /** A new config, from the panel or saved state. Takes effect at the next block's start. */
    void applyConfig (const wind_cfg& next)
    {
        const bool gateChanged = next.gate_cc != cfg.gate_cc;
        const bool destChanged = next.n_dest != cfg.n_dest
            || std::memcmp (next.dest, cfg.dest, sizeof cfg.dest) != 0;
        cfg = next;
        if (gateChanged)
            st.gate_open = 1;                    // a removed or moved gate must not leave the breath shut
        if (destChanged)
            for (auto& v : st.last_sent)
                v = -1;                          // send the new destinations their value at once
    }

    /** Start over (the panel's presets and Learn do). Releases held back for a pending note go out first. */
    void reset (Sink& out)
    {
        sink = &out;
        if (st.has_pending)
            for (unsigned i = 0; i < st.n_deferred; i++)
                send (lastPos, st.deferred[i].st, st.deferred[i].d1, st.deferred[i].d2);
        wind_init (&st);
        renderTo (coreTime (lastPos));
    }

    /** All notes off and sound off on every channel, bend centred; forget the key delay's notes. */
    void panic (Sink& out)
    {
        sink = &out;
        for (uint8_t ch = 0; ch < 16; ch++)
        {
            send (lastPos, (uint8_t) (0xB0 | ch), 123, 0);
            send (lastPos, (uint8_t) (0xB0 | ch), 120, 0);
            send (lastPos, (uint8_t) (0xE0 | ch), 0, 64);
        }
        st.sounding = -1;
        st.has_pending = 0;
        st.n_deferred = 0;
        st.bend_sent = -1;
    }

    void resetFlubs() { st.suppressed = 0; }

    // ── One block ────────────────────────────────────────────────────────
    void beginBlock (int numSamples, Sink& out)
    {
        sink = &out;
        n = numSamples > 0 ? numSamples : 0;
        lastPos = 0;
        if (! st.have_frame)
            renderTo (coreTime (0));             // the first frame on the first block's first sample
    }

    /** One incoming message at samplePos (events must come in sample order, as a host's MIDI buffer has them). */
    void input (int samplePos, const uint8_t* data, int size)
    {
        if (size <= 0)
            return;
        const int pos = samplePos < 0 ? 0 : (n > 0 && samplePos >= n ? n - 1 : samplePos);
        const float t = coreTime (pos);
        renderTo (t);
        sink->input (absTime (pos), data, size);
        if (data[0] < 0x80 || data[0] >= 0xF0)
        {
            // System messages and SysEx: the core leaves them to the caller; they pass as they are.
            if (cfg.pass_through)
                emit (pos, data, size);
            return;
        }
        wind_input (&st, &cfg, t, data[0], size > 1 ? data[1] : 0, size > 2 ? data[2] : 0, &Engine::fromCore, this);
    }

    void endBlock()
    {
        if (n > 0)
            renderTo (coreTime (n - 1));         // a frame due later in the last sample goes out next block, at 0
        blockStartMs += (double) n * 1000.0 / sampleRate;
        if (rebaseEnabled && blockStartMs - originMs >= 2.0 * rebaseMs)
            rebase();
    }

    bool rebaseEnabled = true;                   // (tests compare against a run without it)

private:
    float coreTime (int pos) const { return (float) (absTime (pos) - originMs); }
    double absTime (int pos) const { return blockStartMs + (double) pos * 1000.0 / sampleRate; }

    /** Frames up to `until`, one at a time, so the panel sees each frame's value. */
    void renderTo (float until)
    {
        const float step = cfg.frame_ms > 0.5f ? cfg.frame_ms : 0.5f;
        if (! st.have_frame)
        {
            // Start the frame grid on the clock (multiples of the frame from the origin), not on whichever event
            // happens to come first, so where the host cuts its blocks never moves a frame.
            const float first = std::floor (until / step) * step;
            st.have_frame = 1;
            st.last_frame_t = first - step;
        }
        while (st.last_frame_t + step <= until + 1e-4f)
        {
            const float before = st.last_frame_t;
            wind_render (&st, &cfg, st.last_frame_t + step, &Engine::fromCore, this);
            if (! (st.last_frame_t > before))
                break;                           // (cannot happen; never spin)
            sink->frame (originMs + st.last_frame_t, st.value, st.bend_semis);
        }
    }

    /** Move the origin on; every time the core keeps is relative to it (wind.h's wind_state). */
    void rebase()
    {
        const auto d = (float) rebaseMs;
        originMs += rebaseMs;
        st.last_frame_t -= d;
        st.drop_at -= d;
        st.dq_t -= d;
        st.pending_at -= d;
    }

    static void fromCore (void* ctx, float t, uint8_t s, uint8_t d1, uint8_t d2)
    {
        auto* self = static_cast<Engine*> (ctx);
        const double at = (self->originMs + (double) t - self->blockStartMs) * self->sampleRate / 1000.0;
        self->send ((int) std::llround (at), s, d1, d2);
    }

    void send (int pos, uint8_t s, uint8_t d1, uint8_t d2)
    {
        const uint8_t type = s & 0xF0;
        const uint8_t bytes[3] = { s, d1, d2 };
        emit (pos, bytes, type == 0xC0 || type == 0xD0 ? 2 : 3);
    }

    void emit (int pos, const uint8_t* data, int size)
    {
        if (pos < lastPos)
            pos = lastPos;                       // never before what already went out
        if (n > 0 && pos > n - 1)
            pos = n - 1;
        lastPos = pos;
        sink->midi (pos, data, size);
        sent++;
    }

    wind_cfg cfg {};
    wind_state st {};
    double sampleRate = 48000.0;
    double blockStartMs = 0.0, originMs = 0.0;
    int n = 0, lastPos = 0;
    uint32_t sent = 0;
    Sink* sink = nullptr;
};

} // namespace flue
