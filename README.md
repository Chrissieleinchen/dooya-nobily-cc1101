# Controlling Dooya / Nobily RF433 Roller Shutters with an ESP32 + CC1101

Reverse-engineering the 433 MHz protocol used by **Nobily PR5** remotes (and other
Dooya-based motors), and a full ESP32 firmware to control and automate your shutters
from a web interface — no bridge, no hub, no cloud.

This document focuses on the part that took the longest: **figuring out the exact
protocol**. If you own Dooya/Nobily shutters and a CC1101, this should save you days.

---

## TL;DR — The Protocol

- **Frequency:** 433.9205 MHz (not 433.92 — the extra precision matters, see below)
- **Modulation:** OOK / ASK (`setModulation(2)` in the ELECHOUSE library), no data-rate setting
- **Frame:** a sync header + **40 data bits**, transmitted 5× per key press

```
Sync:  5000 µs HIGH  +  1500 µs LOW
Bit 0: SHORT HIGH (350 µs) + LONG  LOW (750 µs)
Bit 1: LONG  HIGH (750 µs) + SHORT LOW (350 µs)
```

**40-bit payload layout:**

```
[ 24 bit Remote ID ][ 8 bit Channel ][ 4 bit Button ][ 4 bit Check ]
 └─────────────── 32-bit device address ──────────────┘
```

- **Button codes:** `UP = 0x1`, `STOP = 0x5`, `DOWN = 0x3`
- **Checksum:** `check = button`  ← simply the button value repeated. **Not** an XOR.

That last line is the whole ballgame. Read on for why.

---

## The Odyssey

### Starting point

The goal: control seven roller shutters (Nobily PR5 tubular motors) from an ESP32,
so they could be automated on a schedule. The plan was to sniff the remote with a
CC1101 transceiver, decode the frames, and replay them.

Hardware used:
- **ESP32-S3-Zero** (Waveshare) — a second classic 38-pin ESP32 was used as a
  dedicated sniffer while the S3 became the sender
- **Ebyte E07-M1101D-SMA** CC1101 module (433 MHz)
- The [ELECHOUSE CC1101 library](https://github.com/LSatan/SmartRC-CC1101-Driver-Lib)

### Step 1 — Capturing raw timings

With the CC1101 in receive mode and GDO0 wired to a GPIO, we logged the microsecond
durations between every edge while pressing remote buttons. A clear pattern emerged:
a long initial pulse (the sync), followed by ~40 pairs of short/long pulses.

Decoding `SHORT+LONG → 0` and `LONG+SHORT → 1` produced a stable 40-bit string per
button, e.g. for one room's UP:

```
1010101010111011110011000000000100010000
└──── Remote ID ────┘└Chan─┘└Btn┘└Chk┘
    0xAABBCC          0x01   0x1  0x0
```

So far so good — Remote ID, channel and button all fell out cleanly.

### Step 2 — UP and DOWN worked… STOP never did

Replaying UP and DOWN moved the shutters. But **STOP did nothing**, no matter what we
sent. We assumed our checksum was wrong.

The natural guess for a 4-bit check nibble is an XOR of all the other nibbles. We
tried that. It *seemed* to work for UP and DOWN — but only by luck, as it turned out.
STOP stubbornly refused.

We captured the same button many times and noticed the **check nibble wasn't even
constant** for a given button. For UP (`0x1`) we saw check values of both `0x0` and
`0xE`. For DOWN (`0x3`) we saw `0x2` and `0xC`.

That's not how an XOR checksum behaves.

### Step 3 — Two clues that cracked it

A community thread on the Home Assistant forum about driving Dooya blinds with an
ESP32 + CC1101 via ESPHome held two crucial details we'd missed:

1. **The frequency is 433.9205 MHz, not 433.92.** Close, but the shutters were
   noticeably more reliable at the exact value — especially STOP.

2. **The checksum is just the button value repeated** (`check = button`), not an XOR.

Looking back at our own captures, the second clue clicked into place: the check nibble
we saw was *always either the button value or its bitwise complement* — the motor
accepts both (the alternate value is effectively a toggle/rolling bit we can ignore).
Sending `check = button` is always one of the two valid forms, so it always works.

Changing two lines:

```cpp
ELECHOUSE_cc1101.setMHZ(433.9205);   // was 433.92
uint8_t check = btn & 0xF;           // was: XOR of all nibbles
```

…and **every button worked, STOP included.** Odyssey over.

### Step 4 — Capturing all the remotes

With a reliable sniffer, decoding the remaining remotes was quick. Each shutter has a
unique 24-bit Remote ID + 8-bit channel; the button and checksum scheme is identical
across all of them.

---

## Minimal Working Example

### Wiring (ESP32-S3-Zero ↔ E07-M1101D)

| CC1101 | ESP32-S3-Zero |
|--------|---------------|
| GND    | GND           |
| VCC    | 3V3           |
| SCK    | GPIO5         |
| MISO   | GPIO9         |
| MOSI   | GPIO7         |
| CSN    | GPIO8         |
| GDO0   | GPIO6         |
| GDO2   | not connected |

(SPI pins on the ESP32 are freely assignable via `setSpiPin()`, so any free GPIOs work.)

### Sender

```cpp
#include <ELECHOUSE_CC1101_SRC_DRV.h>

#define GDO0_PIN 6
#define SCK_PIN  5
#define MISO_PIN 9
#define MOSI_PIN 7
#define CSN_PIN  8

void sendBit(bool one) {
  if (one) {                                   // LONG HIGH + SHORT LOW
    digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(750);
    digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(350);
  } else {                                     // SHORT HIGH + LONG LOW
    digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(350);
    digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(750);
  }
}

void sendDooya(uint32_t remoteID, uint8_t channel, uint8_t button) {
  uint8_t check = button & 0xF;                // check = button  ← the key insight
  uint64_t payload = ((uint64_t)remoteID << 16) |
                     ((uint64_t)channel  <<  8) |
                     ((uint64_t)button   <<  4) |
                     check;

  ELECHOUSE_cc1101.SetTx();
  pinMode(GDO0_PIN, OUTPUT);
  digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(5000);   // sync
  digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(1500);
  for (int i = 39; i >= 0; i--) sendBit((payload >> i) & 1);
  digitalWrite(GDO0_PIN, LOW);
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);
}

void sendCommand(uint32_t id, uint8_t ch, uint8_t btn) {
  for (int i = 0; i < 5; i++) { sendDooya(id, ch, btn); delay(50); }  // repeat 5×
}

void setup() {
  ELECHOUSE_cc1101.setSpiPin(SCK_PIN, MISO_PIN, MOSI_PIN, CSN_PIN);
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(433.9205);           // exact frequency
  ELECHOUSE_cc1101.setModulation(2);           // OOK/ASK
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);

  // Example: raise the shutter with remote ID 0xAABBCC on channel 1
  sendCommand(0xAABBCC, 1, 0x1);   // UP
  // sendCommand(0xAABBCC, 1, 0x5); // STOP
  // sendCommand(0xAABBCC, 1, 0x3); // DOWN
}

void loop() {}
```

### Sniffer (to find *your* remote IDs)

Put the CC1101 in RX, capture edge timings on GDO0, find the ~5000 µs sync, then read
40 bits using the SHORT/LONG rule. Print Remote ID / Channel / Button / Check. Press
each button on your own remotes to harvest their codes. (A full sniffer sketch is in
this repo.)

---

## Notes & Gotchas

- **433.9205 MHz matters.** At 433.92 the motors were flaky, STOP worst of all.
- **`check = button`, never XOR.** The captured check nibble alternates between the
  button value and its complement; both are accepted, so sending the plain button
  value always works.
- **Repeat each frame ~5×** with a short gap. Motors ignore lone frames.
- **Channel is just part of the address.** A physical remote can drive several motors
  on different channels with the same Remote ID; the motor only reacts to its exact
  24-bit ID + 8-bit channel combination. All motors share 433.9205 MHz.
- **The last of the 40 bits** has no trailing LOW edge, so a naive decoder may report
  39 bits — pad the final bit.

---

## Is GitHub the right place?

Yes. This is exactly the kind of hard-won, hard-to-Google knowledge that belongs in a
public repo: a specific protocol, a specific frequency quirk, a specific checksum
gotcha, plus a working reference implementation. People searching *"Dooya CC1101 STOP
not working"* or *"Nobily PR5 433 protocol"* will thank you.

Suggested repo structure:

```
├── README.md            ← this file
├── sender/              ← minimal sender sketch
├── sniffer/             ← decoder sketch to capture your own IDs
└── firmware/            ← (optional) the full web-UI automation firmware
```

Suggested topics/tags: `esp32`, `cc1101`, `dooya`, `nobily`, `rf433`, `roller-shutter`,
`home-automation`, `reverse-engineering`.

---

## Credits

The protocol was cracked through raw-timing capture and a lot of trial and error, with
two key hints from the Home Assistant community thread on Dooya + ESP32 + CC1101. The
checksum and exact-frequency findings were verified across seven Nobily PR5 remotes.

An honest note on how this was made: the hardware work — sniffing every remote, wiring
the CC1101, testing each change on real shutters and hunting down the bugs that only
show up in daily use — was done by the repo owner. The code and firmware were written
largely by **Claude (Anthropic)** in a long back-and-forth, and the protocol was
reverse-engineered collaboratively. It's shared in that spirit: as a working reference
others can learn from and build on, not as a solo feat of coding.

## License

MIT — do whatever you like, no warranty. RF transmission is regulated; make sure
operating a 433 MHz transmitter is legal in your country and stay within duty-cycle
limits.
