// A virtual MIDI source, "Flue test phrase", playing a Diosynth-like phrase in a loop on channel 5: bursty breath on
// CC2 with its CC11 duplicate, legato notes with a flub now and then, bite bend. For trying Flue in a host with no
// controller at hand.
//
//   swift tests/midi-phrase-source.swift [seconds]      (default 600)
import CoreMIDI
import Foundation

let seconds = CommandLine.arguments.count > 1 ? Double(CommandLine.arguments[1])! : 600
var client = MIDIClientRef(), src = MIDIEndpointRef()
MIDIClientCreate("Flue test" as CFString, nil, nil, &client)
MIDISourceCreate(client, "Flue test phrase" as CFString, &src)
print("virtual source 'Flue test phrase' up for \(Int(seconds)) s")

func send(_ b: [UInt8]) {
    var list = MIDIPacketList()
    let p = MIDIPacketListInit(&list)
    _ = MIDIPacketListAdd(&list, 1024, p, 0, b.count, b)
    MIDIReceived(src, &list)
}

// one loop: 2.4 s, as (ms, bytes)
var loop: [(Double, [UInt8])] = []
for k in 0..<30 {
    let t = 10 + Double(k) * 75, v = UInt8(min(127, max(0, 110 * sin(Double(k) / 29 * .pi))))
    loop.append((t, [0xB4, 2, v])); loop.append((t + 0.3, [0xB4, 11, v]))
    loop.append((t + 1.3, [0xB4, 2, min(127, v + 1)])); loop.append((t + 1.6, [0xB4, 11, min(127, v + 1)]))
    loop.append((t + 2, [0xE4, 0, UInt8(64 + Int(10 * sin(Double(k) / 4)))]))
}
let line: [UInt8] = [62, 65, 67, 69, 67, 64, 62]
for (k, n) in line.enumerated() {
    let t = 20 + Double(k) * 300
    if k % 3 == 2 {
        loop.append((t, [0x94, n + 1, 90])); loop.append((t + 0.5, [0x84, line[k - 1], 0]))
        loop.append((t + 8, [0x94, n, 90])); loop.append((t + 8.4, [0x84, n + 1, 0]))
    } else {
        loop.append((t, [0x94, n, 90])); if k > 0 { loop.append((t + 0.5, [0x84, line[k - 1], 0])) }
    }
}
loop.append((2200, [0x84, 62, 0]))
loop.sort { $0.0 < $1.0 }

let start = Date()
var cycle = 0.0
while Date().timeIntervalSince(start) < seconds {
    for (t, b) in loop {
        let due = start.addingTimeInterval((cycle + t) / 1000)
        let wait = due.timeIntervalSinceNow
        if wait > 0 { Thread.sleep(forTimeInterval: wait) }
        send(b)
    }
    cycle += 2400
}
for ch in 0..<16 { send([0xB0 | UInt8(ch), 123, 0]) }
