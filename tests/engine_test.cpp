// Checks for FlueEngine (Source/FlueEngine.h): the C core on MIDI blocks.
//
//   1. Block size does not change the output: the same played input, cut into blocks of 1 to 4096 samples (and
//      uneven ones), gives the same messages in the same order, each within a sample of the same time.
//   2. Order: output times never go backwards, and no note-off ever reaches the synth before its own note-on, with
//      the key delay holding notes back, flubs, A-B-A, and notes landing on block edges.
//   3. Moving the time origin (long sessions) changes nothing.
//   4. Reset and panic leave no note sounding.
//
// Built and run by `cmake --build build --target flue_check` (or by hand: see CMakeLists.txt).
#include "../Source/FlueEngine.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <map>

namespace
{

struct Msg { long long at; uint8_t b[3]; int size; };   // at: absolute sample
struct In { long long at; uint8_t b[3]; int size; };

struct VecSink : flue::Sink
{
    std::vector<Msg>* out = nullptr;
    long long blockStart = 0;
    int frames = 0;
    void midi (int pos, const uint8_t* d, int size) override
    {
        Msg m { blockStart + pos, { d[0], size > 1 ? d[1] : (uint8_t) 0, size > 2 ? d[2] : (uint8_t) 0 }, size };
        out->push_back (m);
    }
    void frame (double, float, float) override { frames++; }
};

// A played phrase at 48 kHz on channel 5, the way a Diosynth sends it: breath on CC2 in bursts of steps, held
// 70–80 ms; the duplicate on CC11; legato notes 30 ms to 300 ms long, some changes passing through a neighbour for a
// few ms (flubs), some going A-B-A; bend from the bite; all of it for `seconds`.
std::vector<In> phrase (double seconds, double sr, unsigned seed)
{
    std::vector<In> v;
    auto at = [&] (double ms) { return (long long) std::llround (ms * sr / 1000.0); };
    auto add = [&] (double ms, uint8_t a, uint8_t b, uint8_t c, int size = 3) { v.push_back ({ at (ms), { a, b, c }, size }); };
    srand (seed);
    const uint8_t ch = 4;   // channel 5
    double t = 10.0;
    int breath = 0, note = -1;
    while (t < seconds * 1000.0)
    {
        // breath: a burst of 2–3 steps every 70–80 ms, toward a swell
        const int goal = (int) (64 + 50 * std::sin (t / 700.0));
        for (int k = 0; k < 2 + rand() % 2; k++)
        {
            breath += (goal > breath ? 1 : -1) * (1 + rand() % 2);
            breath = breath < 0 ? 0 : breath > 127 ? 127 : breath;
            add (t + k * 1.3, (uint8_t) (0xB0 | ch), 2, (uint8_t) breath);
            add (t + k * 1.3 + 0.2, (uint8_t) (0xB0 | ch), 11, (uint8_t) breath);
        }
        // a note change now and then
        if (rand() % 3 == 0)
        {
            const int next = 60 + rand() % 12;
            const int kind = rand() % 4;
            if (next == note || next + 1 == note)
                ;   // (keep the input well-formed: no note-on for a note already down)
            else if (note >= 0 && kind == 0)
            {   // flub: through a neighbour for 4–12 ms
                const int flub = next + 1;
                const double d = 4 + rand() % 9;
                add (t, (uint8_t) (0x90 | ch), (uint8_t) flub, 90);
                add (t + 0.5, (uint8_t) (0x80 | ch), (uint8_t) note, 0);
                add (t + d, (uint8_t) (0x90 | ch), (uint8_t) next, 90);
                add (t + d + 0.4, (uint8_t) (0x80 | ch), (uint8_t) flub, 0);
                note = next;
            }
            else if (note >= 0 && kind == 1 && note != next)
            {   // A-B-A within 8 ms: back to the note still sounding
                add (t, (uint8_t) (0x90 | ch), (uint8_t) next, 90);
                add (t + 0.5, (uint8_t) (0x80 | ch), (uint8_t) note, 0);
                add (t + 8, (uint8_t) (0x90 | ch), (uint8_t) note, 90);
                add (t + 8.4, (uint8_t) (0x80 | ch), (uint8_t) next, 0);
            }
            else if (note >= 0 && kind == 2)
            {   // a breath: note off, rest, new phrase
                add (t, (uint8_t) (0x80 | ch), (uint8_t) note, 0);
                add (t + 40, (uint8_t) (0x90 | ch), (uint8_t) next, 90);
                note = next;
            }
            else
            {
                add (t, (uint8_t) (0x90 | ch), (uint8_t) next, 90);
                if (note >= 0 && note != next)
                    add (t + 0.5, (uint8_t) (0x80 | ch), (uint8_t) note, 0);
                note = next;
            }
        }
        // bite
        const int bend = 8192 + (int) (1500 * std::sin (t / 230.0));
        add (t + 2, (uint8_t) (0xE0 | ch), (uint8_t) (bend & 0x7F), (uint8_t) (bend >> 7));
        // a program change now and then (2-byte), and a clock (system)
        if (rand() % 40 == 0)
            add (t + 3, (uint8_t) (0xC0 | ch), 5, 0, 2);
        if (rand() % 20 == 0)
            add (t + 3.5, 0xF8, 0, 0, 1);
        t += 70 + rand() % 11;
    }
    if (note >= 0)
        add (t, (uint8_t) (0x80 | ch), (uint8_t) note, 0);
    std::stable_sort (v.begin(), v.end(), [] (const In& a, const In& b) { return a.at < b.at; });
    return v;
}

wind_cfg playConfig()
{
    wind_cfg c;
    wind_default (&c);
    wind_preset_diosynth (&c);
    c.key_delay_ms = 20.0f;
    c.bend_on = 1;
    c.bend_up_semis = 0.5f;
    c.bend_down_semis = 1.0f;
    c.dest[1] = wind_dest { WIND_CC7, 1, 11, 0.0f, 1.0f };
    c.n_dest = 2;
    return c;
}

// Run the input through an engine in blocks; `blocks` gives the sizes in turn (cycled).
std::vector<Msg> run (const std::vector<In>& in, const wind_cfg& c, double sr, std::vector<int> blocks, long long total,
                      bool rebase = true)
{
    flue::Engine e;
    e.setSampleRate (sr);
    e.rebaseEnabled = rebase;
    e.applyConfig (c);
    std::vector<Msg> out;
    VecSink k;
    k.out = &out;
    size_t i = 0, b = 0;
    for (long long start = 0; start < total; )
    {
        const int n = blocks[b++ % blocks.size()];
        k.blockStart = start;
        e.beginBlock (n, k);
        for (; i < in.size() && in[i].at < start + n; i++)
            e.input ((int) (in[i].at - start), in[i].b, in[i].size);
        e.endBlock();
        start += n;
    }
    return out;
}

int failures = 0;
#define CHECK(cond, ...) do { if (! (cond)) { std::printf ("FAIL %s:%d: ", __FILE__, __LINE__); std::printf (__VA_ARGS__); std::printf ("\n"); failures++; } } while (0)

bool sameMessages (const std::vector<Msg>& a, const std::vector<Msg>& b, long long tolerance, const char* what)
{
    if (a.size() != b.size())
    {
        std::printf ("FAIL %s: %zu messages vs %zu\n", what, a.size(), b.size());
        failures++;
        return false;
    }
    for (size_t i = 0; i < a.size(); i++)
    {
        const bool bytes = a[i].size == b[i].size && std::memcmp (a[i].b, b[i].b, (size_t) a[i].size) == 0;
        const long long d = a[i].at > b[i].at ? a[i].at - b[i].at : b[i].at - a[i].at;
        if (! bytes || d > tolerance)
        {
            std::printf ("FAIL %s: message %zu differs: %02X %02X %02X at %lld vs %02X %02X %02X at %lld\n", what, i,
                         a[i].b[0], a[i].b[1], a[i].b[2], a[i].at, b[i].b[0], b[i].b[1], b[i].b[2], b[i].at);
            failures++;
            return false;
        }
    }
    return true;
}

bool isBreath (const Msg& m) { return m.b[0] == 0xB0 && (m.b[1] == 2 || m.b[1] == 34 || m.b[1] == 11); }

// Everything but the breath (channel 1 CC2/CC34, CC11) the same; the breath (14-bit CC2/34) within 3 at every ms.
void sameBreath (const std::vector<Msg>& a, const std::vector<Msg>& b, double sr, const char* what)
{
    std::vector<Msg> ra, rb;
    for (const auto& m : a) if (! isBreath (m)) ra.push_back (m);
    for (const auto& m : b) if (! isBreath (m)) rb.push_back (m);
    sameMessages (ra, rb, 1, what);
    std::vector<Msg> ba, bb;
    for (const auto& m : a) if (isBreath (m)) ba.push_back (m);
    for (const auto& m : b) if (isBreath (m)) bb.push_back (m);
    const long long end = std::max (ba.empty() ? 0 : ba.back().at, bb.empty() ? 0 : bb.back().at);
    int worst = 0;
    size_t ia = 0, ib = 0;
    int msbA = 0, valA = 0, msbB = 0, valB = 0;
    for (long long at = 0; at <= end; at += (long long) (sr / 1000.0))
    {   // the 14-bit value in force at each ms, in both
        for (; ia < ba.size() && ba[ia].at <= at; ia++)
        {
            if (ba[ia].b[1] == 2) msbA = ba[ia].b[2];
            if (ba[ia].b[1] == 34) valA = msbA << 7 | ba[ia].b[2];
        }
        for (; ib < bb.size() && bb[ib].at <= at; ib++)
        {
            if (bb[ib].b[1] == 2) msbB = bb[ib].b[2];
            if (bb[ib].b[1] == 34) valB = msbB << 7 | bb[ib].b[2];
        }
        worst = std::max (worst, std::abs (valA - valB));
    }
    CHECK (worst <= 3, "%s: the breath differs by %d of 16383", what, worst);
}

// Times never go backwards, and no note is left sounding: an off never overtook its own on. A note-off for a note
// that never sounded (a flub the key delay swallowed: its on was held back and dropped, its off passes) is harmless
// and counted apart; `strayAllowed` false says there must be none (no key delay: every off follows its own on).
void checkOrder (const std::vector<Msg>& out, const char* what, bool strayAllowed = true)
{
    std::map<int, int> on;   // (channel << 7 | note) → how many note-ons outstanding
    long long last = -1;
    int strays = 0;
    for (size_t i = 0; i < out.size(); i++)
    {
        const auto& m = out[i];
        CHECK (m.at >= last, "%s: message %zu goes back in time (%lld after %lld)", what, i, m.at, last);
        last = m.at;
        const int type = m.b[0] & 0xF0, key = (m.b[0] & 0x0F) << 7 | m.b[1];
        if (type == 0x90 && m.b[2] > 0)
        {
            CHECK (on[key] == 0, "%s: note %d on again at %lld while still sounding", what, m.b[1], m.at);
            on[key]++;
        }
        else if (type == 0x80 || (type == 0x90 && m.b[2] == 0))
        {
            if (on[key] > 0)
                on[key]--;
            else
                strays++;
        }
        else if (type == 0xB0 && (m.b[1] == 123 || m.b[1] == 120))
        {
            for (auto it = on.begin(); it != on.end(); )
                it = (it->first >> 7) == (m.b[0] & 0x0F) ? on.erase (it) : std::next (it);
        }
    }
    for (const auto& [key, count] : on)
        CHECK (count == 0, "%s: note %d on channel %d left sounding", what, key & 127, (key >> 7) + 1);
    CHECK (strayAllowed || strays == 0, "%s: %d note-offs with no note sounding", what, strays);
}

} // namespace

int main()
{
    const double sr = 48000.0;
    const auto in = phrase (20.0, sr, 7);
    const long long total = (long long) (21.0 * sr);
    const auto c = playConfig();

    // 1. Block size: every size against one-sample blocks (where nothing can be clamped to a block's edge).
    const auto ref = run (in, c, sr, { 1 }, total);
    int notes = 0, offs = 0;
    for (const auto& m : ref)
        notes += (m.b[0] & 0xF0) == 0x90, offs += (m.b[0] & 0xF0) == 0x80;
    CHECK (notes > 50 && offs > 50, "the phrase should play notes (%d on, %d off)", notes, offs);
    CHECK (ref.size() > 2000, "the phrase should make plenty of output (%zu)", ref.size());
    for (const std::vector<int>& blocks : std::vector<std::vector<int>> { { 16 }, { 64 }, { 128 }, { 512 }, { 1024 }, { 4096 }, { 37, 500, 1, 4096, 63 } })
    {
        char what[64];
        std::snprintf (what, sizeof what, "blocks of %d%s", blocks[0], blocks.size() > 1 ? " (uneven)" : "");
        sameMessages (ref, run (in, c, sr, blocks, total), 1, what);
    }
    // 2. Order, in all of them, and in plain pass-through without the key delay
    checkOrder (ref, "one-sample blocks");
    checkOrder (run (in, c, sr, { 512 }, total), "blocks of 512");
    checkOrder (run (in, c, sr, { 37, 500, 1, 4096, 63 }, total), "uneven blocks");
    auto plain = c;
    plain.key_delay_ms = 0.0f;
    checkOrder (run (in, plain, sr, { 256 }, total), "no key delay", false);
    // the key delay did hold flubs back: fewer note-ons out than in
    int inOns = 0;
    for (const auto& m : in)
        inOns += (m.b[0] & 0xF0) == 0x90 && m.b[2] > 0;
    CHECK (notes < inOns, "the key delay should keep flubs from sounding (%d of %d note-ons out)", notes, inOns);

    // The duplicate breath (CC11 on channel 5) is gone; the breath comes out as a 14-bit pair on channel 1.
    bool cc11in5 = false, cc2 = false, cc34 = false;
    for (const auto& m : ref)
    {
        cc11in5 |= m.b[0] == 0xB4 && m.b[1] == 11;
        cc2 |= m.b[0] == 0xB0 && m.b[1] == 2;
        cc34 |= m.b[0] == 0xB0 && m.b[1] == 34;
    }
    CHECK (! cc11in5 && cc2 && cc34, "breath routing (CC11 dropped %d, CC2 %d, CC34 %d)", ! cc11in5, cc2, cc34);

    // 3. The origin moves every 8.192 s: a 60 s run with it and without it are the same.
    {
        const auto longIn = phrase (60.0, sr, 11);
        const long long longTotal = (long long) (61.0 * sr);
        // Without the move a float holds up to 60 000 ms (0.004 ms steps), so the breath can differ in its last
        // 14-bit digit; everything else must be the same, and the breath within 3 of 16383 at every ms.
        sameBreath (run (longIn, c, sr, { 512 }, longTotal, false), run (longIn, c, sr, { 512 }, longTotal, true),
                    sr, "origin moved");
    }

    // 4. Reset and panic while a key-delayed note is pending leave nothing sounding.
    {
        flue::Engine e;
        e.setSampleRate (sr);
        auto kc = c;
        e.applyConfig (kc);
        std::vector<Msg> out;
        VecSink k;
        k.out = &out;
        const uint8_t a[3] = { 0x94, 60, 90 }, aOff[3] = { 0x84, 60, 0 }, b[3] = { 0x94, 62, 90 };
        k.blockStart = 0;
        e.beginBlock (512, k);
        e.input (0, a, 3);          // A sounds at once (a phrase's first note)
        e.input (100, b, 3);        // B held back 20 ms
        e.input (110, aOff, 3);     // A's release waits for B
        e.endBlock();
        k.blockStart = 512;
        e.beginBlock (512, k);
        e.reset (k);                // before B's delay is up: A's release must still go out
        e.endBlock();
        checkOrder (out, "reset while pending");
        out.clear();
        k.blockStart = 1024;
        e.beginBlock (512, k);
        e.input (0, a, 3);
        e.input (10, b, 3);
        e.panic (k);
        e.endBlock();
        for (int blk = 0; blk < 4; blk++)
        {   // B must not come out after the panic
            k.blockStart = 1536 + blk * 512;
            e.beginBlock (512, k);
            e.endBlock();
        }
        bool bAfter = false;
        for (const auto& m : out)
            bAfter |= m.b[0] == 0x94 && m.b[1] == 62;
        CHECK (! bAfter, "a held-back note must not sound after a panic");
    }

    std::printf ("%s (%zu messages in the reference run)\n", failures ? "engine_test: FAILED" : "engine_test: ok", ref.size());
    return failures ? 1 : 0;
}
