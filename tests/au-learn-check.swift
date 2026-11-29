// Learn bite in Flue's own panel (the AU's WKWebView), with bite bend played into the plugin in real time:
//   1. pressed twice, 4.5 s apart (the overlap that once crashed the page and "learned" a rest with no travel):
//      no page error, and the second run learns the rest point and the range;
//   2. pressed with the bite held still: refused, nothing changed.
//
//   swift tests/au-learn-check.swift
import AppKit
import AudioToolbox
import AVFoundation
import CoreAudioKit
import WebKit

let sr = 48000.0, block: AUAudioFrameCount = 480
let desc = AudioComponentDescription(componentType: kAudioUnitType_MIDIProcessor, componentSubType: 0x466C7565,
                                     componentManufacturer: 0x456E6B65, componentFlags: 0, componentFlagsMask: 0)
let app = NSApplication.shared
app.setActivationPolicy(.regular)
var au: AUAudioUnit!
var fails = 0
func fail(_ s: String) { print("FAIL:", s); fails += 1 }
var sweeping = false      // the bite: still (rest -0.5, a little jitter), or sweeping 0.4 each way
var pos: Int64 = 0

AUAudioUnit.instantiate(with: desc, options: []) { u, e in
    guard let u else { print("instantiate failed", e as Any); exit(1) }
    au = u
    let fmt = AVAudioFormat(standardFormatWithSampleRate: sr, channels: 2)!
    try? au.outputBusses[0].setFormat(fmt)
    try! au.allocateRenderResources()
    au.midiOutputEventBlock = { _, _, _, _ in noErr }
    au.requestViewController { vc in
        let w = NSWindow(contentRect: NSRect(x: 80, y: 80, width: 1100, height: 800), styleMask: [.titled, .closable], backing: .buffered, defer: false)
        w.contentViewController = vc!
        w.makeKeyAndOrderFront(nil)
        start(fmt)
    }
}

func findWeb(_ v: NSView) -> WKWebView? {
    if let w = v as? WKWebView { return w }
    for s in v.subviews { if let w = findWeb(s) { return w } }
    return nil
}

func start(_ fmt: AVAudioFormat) {
    let render = au.renderBlock, schedule = au.scheduleMIDIEventBlock!
    let buf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: 4096)!
    var k = 0
    Timer.scheduledTimer(withTimeInterval: 0.01, repeats: true) { _ in
        // a bend message every 10 ms on channel 5
        let t = Double(pos) / sr
        let v = -0.5 + (sweeping ? 0.4 * sin(t * 2 * .pi / 1.5) : 0.004 * sin(Double(k) * 1.7))
        k += 1
        let n = max(0, min(16383, Int(8192 + v * 8192)))
        var bytes: [UInt8] = [0xE4, UInt8(n & 0x7F), UInt8(n >> 7)]
        schedule(AUEventSampleTimeImmediate, 0, 3, &bytes)
        var ts = AudioTimeStamp(); ts.mFlags = .sampleTimeValid; ts.mSampleTime = Double(pos)
        buf.frameLength = block
        var flags = AudioUnitRenderActionFlags()
        _ = render(&flags, &ts, block, 0, buf.mutableAudioBufferList, nil)
        pos += Int64(block)
    }
    let at = { (s: Double, f: @escaping () -> Void) in DispatchQueue.main.asyncAfter(deadline: .now() + s, execute: f) }
    at(1.0) { press() }                      // run 1
    at(5.5) { press() }                      // run 2, while run 1 is in its range phase
    at(7.6) { sweeping = true }              // run 2's range phase: 7.5 to 11.5
    at(11.4) { sweeping = false }
    at(12.5) { read { s in
        print("after two overlapping runs:", s)
        if s.contains("UI error") { fail("the page hit an error") }
        if !s.contains("Bite learned") { fail("the second run should have learned the bite") }
        if !s.contains("\"zero\":\"-0.5") { fail("rest point should be about -0.5") }
    } }
    at(13.0) { press() }                     // 3: the bite held still all along
    at(19.5) { read { s in
        print("after a run with no movement:", s)
        if s.contains("UI error") { fail("the page hit an error") }
        if !s.contains("Nothing changed") { fail("a run with no range should be refused") }
        print(fails == 0 ? "au-learn-check: ok" : "au-learn-check: FAILED")
        exit(fails == 0 ? 0 : 1)
    } }
}

func press() {
    findWeb(app.windows.first!.contentView!)?.evaluateJavaScript("document.getElementById('bend-learn').click(); 1") { _, e in
        if let e { fail("click: \(e)") }
    }
}

func read(_ done: @escaping (String) -> Void) {
    findWeb(app.windows.first!.contentView!)!.evaluateJavaScript("""
      JSON.stringify({ status: document.getElementById('status').textContent,
        error: [...document.querySelectorAll('pre')].map(p => p.textContent).join(' | '),
        zero: document.getElementById('s-bendZero').value, up: document.getElementById('s-bendInUp').value,
        down: document.getElementById('s-bendInDown').value, dz: document.getElementById('s-bendDeadzone').value })
      """) { v, e in done((v as? String ?? "") + (e.map { " js error \($0)" } ?? "")) }
}

app.run()
