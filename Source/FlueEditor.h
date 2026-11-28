#pragma once
// Flue's panel: the Breath Router page in the enkerli-juce WebView. The page's side of this is
// music-suite examples/breath-router/src/plugin.ts (event names and payloads are listed there).
#include "FlueProcessor.h"
#include "../enkerli-juce/src/EnkerliWebView.h"
#include "../enkerli-juce/src/FileExport.h"
#include "BinaryDataWebUI.h"

class FlueEditor : public juce::AudioProcessorEditor,
                   private juce::Timer
{
public:
    explicit FlueEditor (FlueProcessor& p)
        : juce::AudioProcessorEditor (p),
          proc (p),
          web (
              { { "/index.html", { BinaryData::index_html, BinaryData::index_htmlSize, "text/html; charset=utf-8" } } },
              {
                  { "uiReady", [this] (const juce::var&) { pageReady(); } },
                  { "setConfig", [this] (const juce::var& v) { proc.setConfigJson (v); seenVersion = proc.stateVersion.load(); } },
                  { "reset", [this] (const juce::var&) { proc.push (FlueProcessor::Cmd::reset); } },
                  { "panic", [this] (const juce::var&) { proc.push (FlueProcessor::Cmd::panic); } },
                  { "resetFlubs", [this] (const juce::var&) { proc.push (FlueProcessor::Cmd::resetFlubs); } },
                  // WKWebView can't download (enkerli-juce TESTING.md): captures go through the native save dialog
                  { "enkerliSaveFile", [this] (const juce::var& v) { saveFile (v); } },
                  { "log", [] (const juce::var& v) { DBG ("page: " << juce::JSON::toString (v, true)); } },
              })
    {
        addAndMakeVisible (web);
        web.start();
        setSize (1100, 800);
        setResizable (true, true);
        setResizeLimits (640, 480, 2400, 2000);
        startTimerHz (30);
    }

    ~FlueEditor() override { proc.uiListening.store (false); }

    void resized() override { web.setBounds (getLocalBounds()); }

private:
    void pageReady()
    {
        // (Again on a reload.) Throw away anything queued from before, then start listening.
        proc.uiListening.store (false);
        auto skip = [] (const auto&) {};
        proc.drainInputs (skip);
        proc.drainFrames (skip);
        ready = true;
        seenVersion = proc.stateVersion.load();
        sendConfig();
        proc.uiListening.store (true);
    }

    void sendConfig()
    {
        const auto json = proc.getConfigJson();
        web.emit ("config", json.isEmpty() ? juce::var() : juce::JSON::parse (json));
    }

    void saveFile (const juce::var& v)
    {
        const auto name = v.getProperty ("name", "flue capture").toString().replaceCharacters ("/\\:", "---");
        juce::MemoryOutputStream decoded;
        if (! juce::Base64::convertFromBase64 (decoded, v.getProperty ("b64", "").toString()))
            return;
        enkerli::exportBytes (*this, name, decoded.getMemoryBlock());
    }

    void timerCallback() override
    {
        if (! ready)
            return;
        if (const int v = proc.stateVersion.load(); v != seenVersion)
        {   // the host restored a state while the panel was open
            seenVersion = v;
            sendConfig();
        }

        juce::Array<juce::var> ev, fr;
        proc.drainInputs ([&] (const FlueProcessor::InEvent& e)
        {
            juce::Array<juce::var> m { e.t, (int) e.b[0] };
            for (int i = 1; i < e.size; i++)
                m.add ((int) e.b[i]);
            ev.add (m);
        });
        proc.drainFrames ([&] (const FlueProcessor::FrameOut& f)
        {
            fr.add (juce::Array<juce::var> { f.t, (double) f.breath, (double) f.bendSemis });
        });

        const auto now = juce::Time::getMillisecondCounterHiRes();
        const auto sent = proc.sent.load();
        if (now - rateAt >= 1000.0)
        {
            rate = (int) (sent - rateFrom);
            rateFrom = sent;
            rateAt = now;
        }

        auto* s = new juce::DynamicObject();
        s->setProperty ("value", (double) proc.breathOut.load());
        s->setProperty ("rawIn", (double) proc.rawIn.load());
        s->setProperty ("bendIn", (double) proc.bendIn.load());
        s->setProperty ("bendSemis", (double) proc.bendSemis.load());
        s->setProperty ("gateOpen", proc.gateOpen.load());
        s->setProperty ("dropouts", (int) proc.dropouts.load());
        s->setProperty ("suppressed", (int) proc.suppressed.load());

        auto* tick = new juce::DynamicObject();
        tick->setProperty ("now", proc.nowMs.load());
        tick->setProperty ("ev", ev);
        tick->setProperty ("fr", fr);
        tick->setProperty ("s", juce::var (s));
        tick->setProperty ("rate", rate);
        web.emit ("tick", juce::var (tick));
    }

    FlueProcessor& proc;
    enkerli::BridgedWebView web;
    bool ready = false;
    int seenVersion = 0;
    double rateAt = 0.0;
    uint32_t rateFrom = 0;
    int rate = 0;
};

inline juce::AudioProcessorEditor* FlueProcessor::createEditor()
{
    return new FlueEditor (*this);
}
