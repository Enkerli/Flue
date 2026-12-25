# Flue

A breath controller's MIDI, cleaned up before the instrument hears it: the MTILT Suite
**Breath Router** as a MIDI effect plugin (AU MIDI FX, VST3, CLAP, Standalone).

Put Flue in front of a synth (Logic: the track's MIDI FX slot; Bitwig: a note FX before the
instrument) and play a wind controller into the track. Flue

- **smooths the breath**: dropout filter, deadzone/curve/ceiling, dequantize, one or two
  smoothing stages, sent as 14-bit CC (or 7-bit CC, or channel pressure) to up to four
  destinations;
- **drops duplicates** (the Diosynth repeats its breath on CC11) and can gate on a lip sensor;
- **holds back fingering flubs** (key delay: a note replaced within N ms never sounds, and legato
  stays legato);
- **reshapes bite or lip bend**: rest point, deadzone, travel each way, curve, up/down in
  cents or semitones, smoothing, or bend off;
- passes everything else through.

The panel is the Breath Router page itself: the scope, Learn (blow for 2 s), Learn bite, the
flub analysis with a suggested key delay, and captures (JSON, CSV, MIDI, through the save
dialog). The plugin starts on the Diosynth preset. Its state is the page's whole config, so a
host session restores it.

## How it is built

| Part | Where | What |
|---|---|---|
| Core | `core/wind.c`, `wind.h`, `port.h`, `wind_test.c` | The router's C port, copied from [mvane-yard](https://github.com/Enkerli/mvane-yard) `core/` (866cb92). The same stages and tests as the page's `router.ts`, so page, firmware and plugin behave alike. Portable C99, no allocation. |
| Engine | `Source/FlueEngine.h` | The core on MIDI blocks, no JUCE: every event at its own sample time, frames rendered up to it first, output at the sample its time falls on and never before what already went out (an off can't overtake its own on). The frame grid starts on the clock, so where the host cuts blocks changes nothing. |
| Plugin | `Source/FlueProcessor.h`, `FlueEditor.h`, `FlueConfig.h` | [enkerli-juce](https://github.com/Enkerli/enkerli-juce) MIDI-effect archetype. Lock-free queues both ways: config/reset/panic in, readouts out (what came in, every frame's value, counters) at 30 Hz to the page. |
| Panel | `WebUI/index.html` from `WebUI/build.mjs` | mtilt-suite `examples/breath-router` (its `src/plugin.ts` is the page's half of the bridge), bundled as a classic script and smoke-tested in a real WKWebView. Committed, so the plugin builds without node. |
| Icon | `Assets/icon.svg`, `Assets/icon_1024.png` | The suite family's tile: ragged breath through a narrow channel, out as one smooth line. The source is mtilt-suite `packages/ui/tools/make-icons.mjs` (`flue`); the PNG comes from its `render-icon.py`. |

The bridge, page side and plugin side:

| Page → plugin | Plugin → page |
|---|---|
| `uiReady`, `setConfig` (RouterConfig JSON, also the saved state), `reset`, `panic`, `resetFlubs`, `enkerliSaveFile` | `config` (saved state, or null), `tick` (`{now, ev, fr, s, rate}`, about 30 a second) |

## Build

```sh
git clone --recurse-submodules https://github.com/Enkerli/Flue && cd Flue
export CLAP_JUCE_PATH=~/Documents/Coding/clap-juce-extensions   # optional: shared checkout
cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 10
cmake --build build --target flue_check      # core tests + engine block/order checks
node WebUI/build.mjs ../mtilt-suite          # after the page changes (needs a checkout with src/plugin.ts)
```

A desktop build installs into `~/Library/Audio/Plug-Ins/` (`-DENKERLI_INSTALL_PLUGINS=OFF` for
branch builds). Validation ladder:

1. `cmake --build build --target flue_check`: the core's tests and the engine's (block sizes 1 to
   4096 and uneven give the same output within a sample; no note-off before its note-on; long
   sessions; reset and panic leave nothing sounding).
2. `auval -v aumi Flue Enke`.
3. `swift tests/au-host-check.swift 512`: the installed AU, driven like a host (output on the
   input's exact sample, breath on the 3 ms grid, CC11 dropped, notes in order).
4. `swift tests/au-panel-check.swift`: the AU's own panel in its WKWebView, played in real time
   (handshake, live readouts, flub analysis, page change → saved state, restored state → page;
   snapshot in `build/panel.png`).
5. `swift tests/au-learn-check.swift`: Learn bite in the panel, with bite bend played in: two
   overlapping runs (which once crashed the page and learned a rest with no travel) and a run
   with no movement (refused, nothing changed).
6. Logic (MIDI FX slot) and Bitwig (note FX), playing the controller.
   `swift tests/midi-phrase-source.swift` makes a virtual source, "Flue test phrase", that plays a
   Diosynth-like phrase, for a host check with no controller at hand. In Logic, the strip needs an
   instrument after Flue (an empty strip isn't processed).

## Later

The core is plain C with no dependencies, so a DPF build (LV2 and CLAP on Linux, no WebView)
can reuse `core/` and `Source/FlueEngine.h` as they are.

## Licence

GPL-3.0 ([LICENSE](LICENSE)). The core in `core/` is GPL-3.0-only because it
was copied from [mvane yard](https://github.com/Enkerli/mvane-yard), whose code is
GPL-3.0; the rest of this repository follows it.

The suite's installers now carry Flue's DPF build, from mtilt-suite's
`plugins/flue-dpf`, which contains no JUCE. This repository's plugin and app
are built with JUCE 9, which is offered under the AGPLv3 or the JUCE licence
(JUCE 9 has no GPL option); the suite uses JUCE under the AGPLv3. A GPL-3.0 work can be combined
with AGPLv3 code (section 13 of each licence), while the JUCE licence (its
section 2.3) forbids combining JUCE with code under a licence that requires
the combined work to be shared as source. So as long as Flue is GPL-3.0 and
built with JUCE, its builds can only use JUCE under the AGPLv3.
They also contain other people's code under its own licences (the CLAP and
VST3 SDKs, and what JUCE bundles); the suite's installers carry the notices in
a `LICENCES.txt`, and the suite-wide overview is at
<https://mtilt.ca/doc.html?p=licences>.
