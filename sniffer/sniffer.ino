/*
 * Dooya / Nobily RF433 sniffer
 * ----------------------------
 * Captures 433.9205 MHz OOK frames from a Dooya-based remote (e.g. Nobily PR5)
 * using a CC1101 module, decodes the 40-bit payload, and prints:
 *
 *   Remote ID (24 bit) | Channel (8 bit) | Button (4 bit) | Check (4 bit)
 *
 * Press each button on your remote and note the values — you'll need the
 * Remote ID + Channel to send commands back.
 *
 * Wiring (ESP32-S3-Zero example, SPI pins are freely assignable):
 *   CC1101  ->  ESP32
 *   GND     ->  GND
 *   VCC     ->  3V3
 *   SCK     ->  GPIO5
 *   MISO    ->  GPIO9
 *   MOSI    ->  GPIO7
 *   CSN     ->  GPIO8
 *   GDO0    ->  GPIO6
 *
 * Library: https://github.com/LSatan/SmartRC-CC1101-Driver-Lib
 */

#include <ELECHOUSE_CC1101_SRC_DRV.h>

#define GDO0_PIN 6
#define SCK_PIN  5
#define MISO_PIN 9
#define MOSI_PIN 7
#define CSN_PIN  8

void setup() {
  Serial.begin(115200);
  delay(1000);

  ELECHOUSE_cc1101.setSpiPin(SCK_PIN, MISO_PIN, MOSI_PIN, CSN_PIN);
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(433.9205);     // exact frequency matters
  ELECHOUSE_cc1101.setModulation(2);     // OOK/ASK
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);

  Serial.println("Ready - press a button on your remote!");
}

void loop() {
  static unsigned long timings[200];
  static int count = 0;
  static unsigned long lastChange = 0;
  static bool lastVal = LOW;

  bool val = digitalRead(GDO0_PIN);
  unsigned long now = micros();

  if (val != lastVal) {
    unsigned long dur = now - lastChange;
    lastChange = now;
    lastVal = val;
    if (count < 200) timings[count++] = dur;
  }

  // No edge for 10 ms -> frame finished, try to decode
  if (count > 10 && (now - lastChange) > 10000) {
    for (int si = 0; si < count; si++) {
      // find the sync pulse (~5000 µs HIGH)
      if (timings[si] > 4000 && timings[si] < 11000) {
        int s = si + 1;
        while (s < count && timings[s] > 1000) s++;   // skip to first data edge

        // decode bits: SHORT+LONG = 0, LONG+SHORT = 1  (threshold ~550 µs)
        String bits = "";
        int j = s;
        while (j + 1 < count && bits.length() < 40) {
          unsigned long a = timings[j], b = timings[j + 1];
          if      (a < 550 && b >= 550) bits += "0";
          else if (a >= 550 && b < 550) bits += "1";
          else break;
          j += 2;
        }

        if (bits.length() >= 36) {
          while (bits.length() < 40) bits += "0";   // last bit has no trailing edge

          uint64_t payload = 0;
          for (int k = 0; k < 40; k++) payload = (payload << 1) | (bits[k] - '0');

          uint32_t remoteID = (payload >> 16) & 0xFFFFFF;
          uint8_t  channel  = (payload >> 8)  & 0xFF;
          uint8_t  button   = (payload >> 4)  & 0xF;
          uint8_t  check    =  payload        & 0xF;

          Serial.println("--------------------------");
          Serial.print("BITS:      "); Serial.println(bits);
          Serial.print("Remote ID: 0x"); Serial.println(remoteID, HEX);
          Serial.print("Channel:   "); Serial.println(channel);
          Serial.print("Button:    0x"); Serial.println(button, HEX);
          Serial.print("Check:     0x"); Serial.println(check, HEX);
        }
        break;
      }
    }
    count = 0;
  }
}
