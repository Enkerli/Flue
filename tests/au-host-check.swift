// Drive the installed Flue AU (aumi Flue Enke) the way a host does: schedule MIDI at sample times, render blocks,
// collect its MIDI output with sample times. Checks: breath comes out as smooth 14-bit CC2/CC34 on channel 1, CC11
// from channel 5 is dropped, notes pass in order (no note-off before its note-on), output times never go back.
//
//   swift tests/au-host-check.swift [blockSize]
import AVFoundation
import AudioToolbox

let blockSize = AUAudioFrameCount(CommandLine.arguments.count > 1 ? Int(CommandLine.arguments[1])! : 512)
let sr = 48000.0
let desc = AudioComponentDescription(componentType: kAudioUnitType_MIDIProcessor,
                                     componentSubType: 0x466C7565 /* Flue */, componentManufacturer: 0x456E6B65 /* Enke */,
                                     componentFlags: 0, componentFlagsMask: 0)
var unit: AUAudioUnit?
let sem = DispatchSemaphore(value: 0)
AUAudioUnit.instantiate(with: desc, options: []) { u, err in
    if let err { print("instantiate failed:", err) }
    unit = u; sem.signal()
}
sem.wait()
guard let au = unit else { exit(1) }
print("loaded:", au.audioUnitName ?? "?", "outputs:", au.outputBusses.count, "midi out:", au.midiOutputNames)

let fmt = AVAudioFormat(standardFormatWithSampleRate: sr, channels: 2)!
if au.outputBusses.count > 0 { try? au.outputBusses[0].setFormat(fmt) }
au.maximumFramesToRender = 4096
try au.allocateRenderResources()

struct Out { let t: Int64; let b: [UInt8] }
var out: [Out] = []
au.midiOutputEventBlock = { t, _, n, bytes in
    // (JUCE's AU wrapper packs the messages that share a sample into one callback: split them)
    let all = Array(UnsafeBufferPointer(start: bytes, count: n))
    var k = 0
    while k < all.count {
        let type = all[k] & 0xF0
        let len = all[k] >= 0xF0 ? all.count - k : (type == 0xC0 || type == 0xD0 ? 2 : 3)
        out.append(Out(t: Int64(t), b: Array(all[k..<min(all.count, k + len)])))
        k += len
    }
    return noErr
}

// The phrase: 3 s on channel 5, breath bursts on CC2 (+ the CC11 duplicate) every 75 ms, a note every 300 ms.
var ins: [(Int64, [UInt8])] = []
var breath = 0
for k in 0..<40 {
    let t = 10.0 + Double(k) * 75.0
    breath = min(127, breath + 3)
    ins.append((Int64(t * sr / 1000), [0xB4, 2, UInt8(breath)]))
    ins.append((Int64((t + 0.2) * sr / 1000), [0xB4, 11, UInt8(breath)]))
}
for k in 0..<10 {
    let t = 20.0 + Double(k) * 300.0
    ins.append((Int64(t * sr / 1000), [0x94, UInt8(60 + k), 90]))
    if k > 0 { ins.append((Int64((t + 0.5) * sr / 1000), [0x84, UInt8(59 + k), 0])) }
}
ins.append((Int64(3020.0 * sr / 1000), [0x84, 69, 0]))
ins.sort { $0.0 < $1.0 }

let render = au.renderBlock
let schedule = au.scheduleMIDIEventBlock!
let buf = AVAudioPCMBuffer(pcmFormat: fmt, frameCapacity: 4096)!
var ts = AudioTimeStamp()
ts.mFlags = .sampleTimeValid
var i = 0
var pos: Int64 = 0
while pos < Int64(3.2 * sr) {
    while i < ins.count && ins[i].0 < pos + Int64(blockSize) {
        var bytes = ins[i].1
        // AU timestamps: AUEventSampleTimeImmediate + offset within this block
        schedule(AUEventSampleTimeImmediate + (ins[i].0 - pos), 0, bytes.count, &bytes)
        i += 1
    }
    ts.mSampleTime = Double(pos)
    buf.frameLength = blockSize
    var flags = AudioUnitRenderActionFlags()
    let st = render(&flags, &ts, blockSize, 0, buf.mutableAudioBufferList, nil)
    if st != noErr { print("render error", st); exit(1) }
    pos += Int64(blockSize)
}

var fails = 0
var last: Int64 = -1
var sounding = Set<Int>()
var cc2 = 0, cc34 = 0, cc11 = 0, ons = 0, offs = 0
for o in out {
    if o.t < last { print("FAIL: time goes back", o.t, "after", last); fails += 1 }
    last = o.t
    let type = o.b[0] & 0xF0
    if o.b[0] == 0xB0 && o.b[1] == 2 { cc2 += 1 }
    if o.b[0] == 0xB0 && o.b[1] == 34 { cc34 += 1 }
    if o.b[0] == 0xB4 && o.b[1] == 11 { cc11 += 1 }
    if type == 0x90 && o.b[2] > 0 { ons += 1; sounding.insert(Int(o.b[1])) }
    if type == 0x80 { offs += 1; if sounding.remove(Int(o.b[1])) == nil { print("FAIL: off", o.b[1], "at", o.t, "with no note on"); fails += 1 } }
}
if !sounding.isEmpty { print("FAIL: left sounding", sounding); fails += 1 }
if cc11 > 0 { print("FAIL: CC11 duplicate passed"); fails += 1 }
if cc34 < 100 { print("FAIL: too few 14-bit breath frames", cc34); fails += 1 }
let firstNote = out.first { ($0.b[0] & 0xF0) == 0x90 }
print("block \(blockSize): \(out.count) messages; breath CC2 \(cc2), CC34 \(cc34); notes on \(ons) off \(offs); CC11 \(cc11); first note-on at sample \(firstNote?.t ?? -1) (input at \(Int64(20.0 * sr / 1000)))")
let frameGaps = Set(zip(out.filter { $0.b[0] == 0xB0 && $0.b[1] == 34 }, out.filter { $0.b[0] == 0xB0 && $0.b[1] == 34 }.dropFirst()).map { ($1.t - $0.t) % 144 })
if frameGaps != [0] { print("FAIL: breath frames off the 3 ms grid (144 samples):", frameGaps); fails += 1 }
if firstNote?.t != Int64(20.0 * sr / 1000) { print("FAIL: the first note moved"); fails += 1 }
print(fails == 0 ? "au-host-check: ok" : "au-host-check: FAILED")
exit(fails == 0 ? 0 : 1)
