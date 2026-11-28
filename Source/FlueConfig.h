#pragma once
// The panel's config (the page's RouterConfig, as JSON) → the core's wind_cfg. Message thread only.
// Keys the core has no use for (flubMs: the panel's analysis) stay in the saved JSON and are ignored here.
#include <juce_core/juce_core.h>
#include "FlueEngine.h"

namespace flue
{

inline wind_cfg toWind (const juce::var& v)
{
    wind_cfg c;
    wind_default (&c);
    if (! v.isObject())
    {
        wind_preset_diosynth (&c);
        return c;
    }
    auto num = [&] (const char* key, float fallback)
    {
        const auto x = v.getProperty (key, juce::var());
        return x.isDouble() || x.isInt() || x.isInt64() || x.isBool() ? (float) (double) x : fallback;
    };
    auto flag = [&] (const char* key, uint8_t fallback)
    {
        const auto x = v.getProperty (key, juce::var());
        return x.isVoid() || x.isUndefined() ? fallback : (uint8_t) ((bool) x ? 1 : 0);
    };
    auto byte = [] (float x, int lo, int hi) { return (uint8_t) juce::jlimit (lo, hi, juce::roundToInt (x)); };

    c.source_channel = byte (num ("sourceChannel", c.source_channel), 0, 16);
    const auto src = v.getProperty ("source", juce::var());
    if (src.isString())
        c.source = WIND_SRC_PRESSURE;            // "pressure"
    else if (! src.isVoid())
        c.source = byte ((float) (double) src, 0, 127);
    c.source14 = flag ("source14", c.source14);
    const auto gate = v.getProperty ("gateCc", juce::var());
    c.gate_cc = gate.isVoid() || gate.isUndefined() ? (uint8_t) WIND_NO_GATE : byte ((float) (double) gate, 0, 127);
    if (auto* drop = v.getProperty ("dropCcs", juce::var()).getArray())
    {
        c.n_drop = 0;
        for (const auto& d : *drop)
            if (c.n_drop < WIND_MAX_DROP)
                c.drop_cc[c.n_drop++] = byte ((float) (double) d, 0, 127);
    }
    c.dequantize = flag ("dequantize", c.dequantize);
    c.dropout_ms = num ("dropoutMs", c.dropout_ms);
    c.dropout_from = num ("dropoutFrom", c.dropout_from);
    c.deadzone = num ("deadzone", c.deadzone);
    c.curve = num ("curve", c.curve);
    c.ceiling = num ("ceiling", c.ceiling);
    c.attack_ms = num ("attackMs", c.attack_ms);
    c.release_ms = num ("releaseMs", c.release_ms);
    c.smooth_order = num ("smoothOrder", c.smooth_order) >= 2.0f ? 2 : 1;
    c.frame_ms = juce::jlimit (0.5f, 50.0f, num ("frameMs", c.frame_ms));
    if (auto* dests = v.getProperty ("destinations", juce::var()).getArray())
    {
        c.n_dest = 0;
        for (const auto& d : *dests)
        {
            if (c.n_dest >= WIND_MAX_DEST)
                break;
            const auto kind = d.getProperty ("kind", "cc14").toString();
            wind_dest w {};
            w.kind = kind == "cc7" ? (uint8_t) WIND_CC7 : kind == "pressure" ? (uint8_t) WIND_PRESSURE : (uint8_t) WIND_CC14;
            w.channel = byte ((float) (double) d.getProperty ("channel", 1), 1, 16);
            w.cc = byte ((float) (double) d.getProperty ("cc", 2), 0, w.kind == WIND_CC14 ? 31 : 127);
            w.min = (float) (double) d.getProperty ("min", 0.0);
            w.max = (float) (double) d.getProperty ("max", 1.0);
            c.dest[c.n_dest++] = w;
        }
    }
    c.pass_through = flag ("passThrough", c.pass_through);
    c.key_delay_ms = juce::jmax (0.0f, num ("keyDelayMs", c.key_delay_ms));
    c.bend_on = flag ("bendOn", c.bend_on);
    c.bend_block = flag ("bendBlock", c.bend_block);
    c.bend_invert = flag ("bendInvert", c.bend_invert);
    c.bend_zero = num ("bendZero", c.bend_zero);
    c.bend_deadzone = num ("bendDeadzone", c.bend_deadzone);
    c.bend_in_up = num ("bendInUp", c.bend_in_up);
    c.bend_in_down = num ("bendInDown", c.bend_in_down);
    c.bend_up_semis = num ("bendUpSemis", c.bend_up_semis);
    c.bend_down_semis = num ("bendDownSemis", c.bend_down_semis);
    c.bend_curve = num ("bendCurve", c.bend_curve);
    c.bend_range_semis = num ("bendRangeSemis", c.bend_range_semis);
    c.bend_smooth_ms = num ("bendSmoothMs", c.bend_smooth_ms);
    return c;
}

} // namespace flue
