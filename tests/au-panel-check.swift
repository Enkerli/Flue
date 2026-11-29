// Open Flue's own panel (the AU's view: the Breath Router page in its WKWebView), play into it in real time, and
// check from inside the page: the handshake gave it a config, live breath and bend readouts move, the flub analysis
// counts, a change on the page lands in the plugin's saved state, and a state the host restores shows on the page.
// Saves a snapshot of the panel to build/panel.png.
//
//   swift tests/au-panel-check.swift
import AppKit
import AudioToolbox
import AVFoundation
import CoreAudioKit
import WebKit

let sr = 48000.0, block: AUAudioFrameCount = 480   // 10 ms
let desc = AudioComponentDescription(componentType: kAudioUnitType_MIDIProcessor, componentSubType: 0x466C7565,
                                     componentManufacturer: 0x456E6B65, componentFlags: 0, componentFlagsMask: 0)
let app = NSApplication.shared
app.setActivationPolicy(.regular)
var au: AUAudioUnit!
var fails = 0
func fail(_ s: String) { print("FAIL:", s); fails += 1 }

AUAudioUnit.instantiate(with: desc, options: []) { u, e in
    guard let u else { print("instantiate failed", e as Any); exit(1) }
    au = u
    let fmt = AVAudioFormat(standardFormatWithSampleRate: sr, channels: 2)!
    try? au.outputBusses[0].setFormat(fmt)
    try! au.allocateRenderResources()
    au.midiOutputEventBlock = { _, _, _, _ in noErr }
    au.requestViewController { vc in
        guard let vc else { print("no view"); exit(1) }
        let w = NSWindow(contentRect: NSRect(x: 80, y: 80, width: 1100, height: 800), styleMask: [.titled, .closable, .resizable], backing: .buffered, defer: false)
        w.title = "Flue panel check"
        w.contentViewController = vc
        w.setContentSize(NSSize(width: 1100, height: 800))
        w.makeKeyAndOrderFront(nil)
        app.activate(ignoringOtherApps: true)
        start(fmt)
    }
}

func findWeb(_ v: NSView) -> WKWebView? {
    if let w = v as? WKWebView { return w }
    for s in v.subviews { if let w = findWeb(s) { return w } }
    return nil
}

// A Diosynth-like phrase, looping every 2.4 s: bursty breath (2–3 steps every 75 ms), legato notes with a flub now
// and then, bend from the bite.
var pos: Int64 = 0
func events(from a: Int64, to b: Int64) -> [(Int64, [UInt8])] {
    var e: [(Int64, [UInt8])] = []
    let ms = { (t: Double) in Int64(t * sr / 1000) }
    let loop = 2400.0
    var t0 = floor(Double(a) / sr * 1000 / loop) * loop
    while ms(t0) < b {
        for k in 0..<30 {   // breath swell
            let t = t0 + 10 + Double(k) * 75, v = UInt8(min(127, max(0, 110 * sin(Double(k) / 29 * .pi))))
            e.append((ms(t), [0xB4, 2, v])); e.append((ms(t + 1.3), [0xB4, 2, v &+ (v < 126 ? 1 : 0)]))
            e.append((ms(t + 2), [0xE4, 0, UInt8(64 + Int(10 * sin(Double(k) / 4)))]))
        }
        let line: [UInt8] = [62, 65, 67, 69, 67, 64, 62]
        for (k, n) in line.enumerated() {
            let t = t0 + 20 + Double(k) * 300
            if k % 3 == 2 {   // a flub: through n+1 for 8 ms
                e.append((ms(t), [0x94, n + 1, 90])); e.append((ms(t + 0.5), [0x84, line[k - 1], 0]))
                e.append((ms(t + 8), [0x94, n, 90])); e.append((ms(t + 8.4), [0x84, n + 1, 0]))
            } else {
                e.append((ms(t), [0x94, n, 90])); if k > 0 { e.append((ms(t + 0.5), [0x84, line[k - 1], 0])) }
            }
        }
        e.append((ms(t0 + 2200), [0x84, 62, 0]))
        t0 += loop
    }
    return e.filter { $0.0 >= a && $0.0 < b }.sorted { $0.0 < $1.0 }
}

func start(_ fmt: AVAudioFormat) {
    let render = au.renderBlock, schedule = au.scheduleMIDIEventBlock!
    let buf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: 4096)!
    Timer.scheduledTimer(withTimeInterval: 0.01, repeats: true) { _ in
        for (t, var bytes) in events(from: pos, to: pos + Int64(block)) {
            schedule(AUEventSampleTimeImmediate + (t - pos), 0, bytes.count, &bytes)
        }
        var ts = AudioTimeStamp(); ts.mFlags = .sampleTimeValid; ts.mSampleTime = Double(pos)
        buf.frameLength = block
        var flags = AudioUnitRenderActionFlags()
        _ = render(&flags, &ts, block, 0, buf.mutableAudioBufferList, nil)
        pos += Int64(block)
    }
    DispatchQueue.main.asyncAfter(deadline: .now() + 7) { phase1() }
}

func js(_ code: String, _ done: @escaping (Any?) -> Void) {
    guard let web = findWeb(app.windows.first!.contentView!) else { fail("no WKWebView in the panel"); finish(); return }
    web.callAsyncJavaScript(code, arguments: [:], in: nil, in: .page) { r in
        switch r { case .success(let v): done(v); case .failure(let e): fail("js: \(e)"); done(nil) }
    }
}

func state() -> [String: Any] {
    guard let d = au.fullState?["jucePluginState"] as? Data,
          let o = try? JSONSerialization.jsonObject(with: d) as? [String: Any] else { return [:] }
    return o
}
func config() -> [String: Any] { state()["config"] as? [String: Any] ?? [:] }

let readPage = """
return JSON.stringify({ stats: document.getElementById('stats').textContent, flubs: document.getElementById('flub-stats').textContent,
  bend: document.getElementById('bend-read').textContent, status: document.getElementById('status').textContent,
  ch: document.getElementById('src-ch').value, curve: document.getElementById('s-curve').value,
  keyDelay: document.getElementById('s-keyDelayMs').value, ui: window.__UI_BUILD_TAG__, cpp: window.__CPP_BUILD_TAG__ });
"""

func phase1() {
    js(readPage) { v in
        let s = v as? String ?? ""
        print("page after 7 s of play:", s)
        if !s.contains("\"ch\":\"5\"") { fail("the page should show the Diosynth preset (channel 5)") }
        // (not the breath value itself: at any one moment the phrase may be in its silent gap between swells)
        if s.contains(" 0 msg/s") || !s.contains("msg/s out") { fail("no live readout from the plugin") }
        if !s.contains("legato changes") { fail("no flub analysis") }
        let c = config()
        print("saved state: flue \(state()["flue"] ?? "?"), \(c.count) config keys, sourceChannel \(c["sourceChannel"] ?? "?")")
        if (c["sourceChannel"] as? Int) != 5 { fail("the page's config did not reach the plugin's state") }
        if let web = findWeb(app.windows.first!.contentView!) {
            web.takeSnapshot(with: nil) { img, _ in
                if let img, let tiff = img.tiffRepresentation, let rep = NSBitmapImageRep(data: tiff),
                   let png = rep.representation(using: .png, properties: [:]) {
                    try? png.write(to: URL(fileURLWithPath: "build/panel.png")); print("snapshot: build/panel.png")
                }
                phase2()
            }
        } else { phase2() }
    }
}

func phase2() {
    // A change on the page: the key delay to 15 ms (as the slider does), then the plugin's state must have it.
    js("const s = document.getElementById('s-keyDelayMs'); s.value = '15'; s.dispatchEvent(new Event('input')); return 1;") { _ in
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
            var c = config()
            if (c["keyDelayMs"] as? Double) != 15 { fail("a page change did not reach the plugin's state") } else { print("page → state: keyDelayMs 15 ok") }
            // The host restores a state (curve 2.25): the open panel must show it.
            var full = au.fullState ?? [:]
            c["curve"] = 2.25
            full["jucePluginState"] = try! JSONSerialization.data(withJSONObject: ["flue": 1, "config": c])
            au.fullState = full
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) {
                js(readPage) { v in
                    let s = v as? String ?? ""
                    if !s.contains("\"curve\":\"2.25\"") { fail("a restored state did not show on the panel: \(s)") } else { print("state → page: curve 2.25 ok") }
                    // and after a few seconds more, the flub analysis has seen flubs and the key delay holds them
                    DispatchQueue.main.asyncAfter(deadline: .now() + 5) {
                        js(readPage) { v in print("page at the end:", v as? String ?? ""); finish() }
                    }
                }
            }
        }
    }
}

func finish() {
    print(fails == 0 ? "au-panel-check: ok" : "au-panel-check: FAILED")
    exit(fails == 0 ? 0 : 1)
}

app.run()
