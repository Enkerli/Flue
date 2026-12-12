#pragma once
// Flue — the suite's Breath Router as a MIDI effect: a breath controller's MIDI, cleaned up before the
// instrument hears it. The audio thread runs the router's C core (core/wind.c, via FlueEngine) on the host's MIDI,
// sample-accurately; the panel is the Breath Router page (music-suite examples/breath-router) in a WebView.
//
// Threads:
//   audio    processBlock: commands in (config, reset, panic) → engine → MIDI out; readouts out (what came
//            in, every frame's value, counters). Never locks, never allocates, never touches the WebView.
//   message  the editor: page events → commands; a 30 Hz timer drains the readouts to the page.
//   any      get/setStateInformation (the page's config, as JSON). setState pushes a command like the page does.
#include <juce_audio_processors/juce_audio_processors.h>
#include <array>
#include <atomic>
#include "FlueEngine.h"
#include "FlueConfig.h"

class FlueProcessor : public juce::AudioProcessor
{
public:
    FlueProcessor() : juce::AudioProcessor (BusesProperties()) {}   // MIDI effect: no audio buses

    // ── Audio thread ─────────────────────────────────────────────────────
    void prepareToPlay (double sr, int maxBlock) override
    {
        engine.setSampleRate (sr);
        out.ensureSize ((size_t) juce::jmax (8192, maxBlock * 16));
    }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& audio, juce::MidiBuffer& midi) override { run (audio, midi); }
    void processBlock (juce::AudioBuffer<double>& audio, juce::MidiBuffer& midi) override { run (audio, midi); }

    // ── Commands (any non-audio thread) ──────────────────────────────────
    enum class Cmd : uint8_t { config, reset, panic, resetFlubs };

    void push (Cmd kind, const wind_cfg* c = nullptr)
    {
        if (kind == Cmd::config)
        {
            // Only the newest config matters, so it never queues: it replaces whatever is waiting.
            // Through the queue, a 65th edit while the audio thread was stopped (a host that loads
            // state before it plays, a bypassed track) was dropped while configJson -- what the panel
            // shows and the project saves -- already had it, so engine and panel disagreed.
            if (c != nullptr)
            {
                const juce::SpinLock::ScopedLockType sl (configLock);
                pendingConfig = *c;
                configReady.store (true, std::memory_order_release);
            }
            return;
        }

        const juce::SpinLock::ScopedLockType sl (pushLock);   // producers: message thread, state restore
        int s1, n1, s2, n2;
        commands.prepareToWrite (1, s1, n1, s2, n2);
        if (n1 + n2 == 0)
            return;                              // (64 queued: the audio thread has stopped; a reset or panic
                                                 //  from then has nothing to act on, so dropping it is safe)
        commandSlots[(size_t) (n1 > 0 ? s1 : s2)].kind = kind;
        commands.finishedWrite (1);
    }

    /**
     * The page's config (JSON), from the panel. Saved as the plugin's state. A change from the panel
     * tells the host (message thread), so it marks the project changed and saves it; a host restoring
     * state (notifyHost false) doesn't, and neither does the panel resending what is already there.
     */
    void setConfigJson (const juce::var& config, bool notifyHost = true)
    {
        const auto c = flue::toWind (config);
        const auto json = juce::JSON::toString (config, true);
        bool changed;
        {
            const juce::ScopedLock sl (stateLock);
            changed = json != configJson;
            configJson = json;
        }
        push (Cmd::config, &c);
        if (changed && notifyHost)
            updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));
    }

    juce::String getConfigJson() const
    {
        const juce::ScopedLock sl (stateLock);
        return configJson;
    }

    // ── State: {"flue": 1, "config": <the page's RouterConfig>} ──────────
    void getStateInformation (juce::MemoryBlock& dest) override
    {
        const auto json = getConfigJson();
        const auto text = "{\"flue\":1,\"config\":" + (json.isEmpty() ? juce::String ("null") : json) + "}";
        dest.replaceAll (text.toRawUTF8(), text.getNumBytesAsUTF8());
    }

    void setStateInformation (const void* data, int size) override
    {
        const auto state = juce::JSON::parse (juce::String::fromUTF8 (static_cast<const char*> (data), size));
        const auto config = state.getProperty ("config", juce::var());
        if (! config.isObject())
            return;
        setConfigJson (config, false);
        stateVersion.fetch_add (1);              // an open panel shows it
    }

    std::atomic<int> stateVersion { 0 };

    // ── Readouts (audio → message) ───────────────────────────────────────
    struct InEvent { double t; uint8_t b[3]; uint8_t size; };
    struct FrameOut { double t; float breath, bendSemis; };
    static constexpr int ringSize = 4096;

    std::atomic<bool> uiListening { false };    // the panel is open and reading (else nothing is queued)
    std::atomic<double> nowMs { 0.0 };
    std::atomic<float> rawIn { 0 }, breathOut { 0 }, bendIn { 0 }, bendSemis { 0 };
    std::atomic<bool> gateOpen { true };
    std::atomic<uint32_t> dropouts { 0 }, suppressed { 0 }, sent { 0 };

    template <typename F> void drainInputs (F&& f) { drain (inFifo, inRing, f); }
    template <typename F> void drainFrames (F&& f) { drain (frameFifo, frameRing, f); }

    // ── The rest of AudioProcessor ───────────────────────────────────────
    bool isMidiEffect() const override { return true; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Flue"; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

private:
    template <typename Sample>
    void run (juce::AudioBuffer<Sample>& audio, juce::MidiBuffer& midi)
    {
        audio.clear();
        const int n = audio.getNumSamples() > 0 ? (lastBlockSize = audio.getNumSamples()) : lastBlockSize;
        Sink sink { *this };
        out.clear();
        engine.beginBlock (n, sink);
        applyCommands (sink);
        for (const auto meta : midi)
            engine.input (meta.samplePosition, meta.data, meta.numBytes);
        engine.endBlock();
        midi.swapWith (out);

        const auto& st = engine.state();
        nowMs.store (engine.nowMs());
        rawIn.store (st.raw_in);
        breathOut.store (st.value);
        bendIn.store (st.bend_in);
        bendSemis.store (st.bend_semis);
        gateOpen.store (st.gate_open != 0);
        dropouts.store (st.dropouts_ignored);
        suppressed.store (st.suppressed);
        sent.store (engine.sentCount());
    }

    void applyCommands (flue::Sink& sink)
    {
        // The newest config first, so a reset queued after an edit acts on the edited engine.
        // Never wait for the lock: if a producer holds it, the config lands next block.
        if (configReady.load (std::memory_order_acquire))
        {
            wind_cfg cfg;
            bool have = false;
            {
                const juce::SpinLock::ScopedTryLockType tl (configLock);
                if (tl.isLocked() && configReady.load (std::memory_order_relaxed))
                {
                    cfg = pendingConfig;
                    configReady.store (false, std::memory_order_relaxed);
                    have = true;
                }
            }
            if (have)
                engine.applyConfig (cfg);
        }

        int s1, n1, s2, n2;
        commands.prepareToRead (commands.getNumReady(), s1, n1, s2, n2);
        auto apply = [&] (int start, int count)
        {
            for (int i = start; i < start + count; i++)
            {
                const auto& c = commandSlots[(size_t) i];
                switch (c.kind)
                {
                    case Cmd::config: break;     // never queued: see push()
                    case Cmd::reset: engine.reset (sink); break;
                    case Cmd::panic: engine.panic (sink); break;
                    case Cmd::resetFlubs: engine.resetFlubs(); break;
                }
            }
        };
        apply (s1, n1);
        apply (s2, n2);
        commands.finishedRead (n1 + n2);
    }

    struct Sink : flue::Sink
    {
        FlueProcessor& p;
        explicit Sink (FlueProcessor& proc) : p (proc) {}
        void midi (int pos, const uint8_t* d, int size) override { p.out.addEvent (d, size, pos); }
        void frame (double t, float breath, float semis) override
        {
            if (p.uiListening.load (std::memory_order_relaxed))
                p.put (p.frameFifo, p.frameRing, FrameOut { t, breath, semis });
        }
        void input (double t, const uint8_t* d, int size) override
        {
            if (size > 3 || d[0] >= 0xF0 || ! p.uiListening.load (std::memory_order_relaxed))
                return;                          // the panel wants channel messages only
            InEvent e { t, { d[0], size > 1 ? d[1] : (uint8_t) 0, size > 2 ? d[2] : (uint8_t) 0 }, (uint8_t) size };
            p.put (p.inFifo, p.inRing, e);
        }
    };

    template <typename T, size_t N>
    static void put (juce::AbstractFifo& fifo, std::array<T, N>& ring, const T& v)
    {
        int s1, n1, s2, n2;
        fifo.prepareToWrite (1, s1, n1, s2, n2);
        if (n1 + n2 == 0)
            return;                              // full: the panel is behind; drop the newest
        ring[(size_t) (n1 > 0 ? s1 : s2)] = v;
        fifo.finishedWrite (1);
    }

    template <typename T, size_t N, typename F>
    static void drain (juce::AbstractFifo& fifo, std::array<T, N>& ring, F& f)
    {
        int s1, n1, s2, n2;
        fifo.prepareToRead (fifo.getNumReady(), s1, n1, s2, n2);
        for (int i = 0; i < n1; i++) f (ring[(size_t) (s1 + i)]);
        for (int i = 0; i < n2; i++) f (ring[(size_t) (s2 + i)]);
        fifo.finishedRead (n1 + n2);
    }

    flue::Engine engine;
    juce::MidiBuffer out;
    int lastBlockSize = 512;

    struct Command { Cmd kind = Cmd::reset; };
    std::array<Command, 64> commandSlots {};
    juce::AbstractFifo commands { 64 };
    juce::SpinLock pushLock;

    // The latest config, waiting for the audio thread (see push and applyCommands).
    wind_cfg pendingConfig {};
    std::atomic<bool> configReady { false };
    juce::SpinLock configLock;

    std::array<InEvent, ringSize> inRing {};
    juce::AbstractFifo inFifo { ringSize };
    std::array<FrameOut, ringSize> frameRing {};
    juce::AbstractFifo frameFifo { ringSize };

    juce::String configJson;
    juce::CriticalSection stateLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FlueProcessor)
};
