/*
 * Dooya / Nobily RF433 sender
 * ---------------------------
 * Sends UP / STOP / DOWN commands to a Dooya-based roller shutter motor
 * (e.g. Nobily PR5) at 433.9205 MHz using a CC1101 module.
 *
 * Fill in YOUR remote ID and channel (get them with the sniffer sketch),
 * then call sendCommand(id, channel, BTN_UP / BTN_STOP / BTN_DOWN).
 *
 * Protocol summary:
 *   Frequency : 433.9205 MHz, OOK/ASK
 *   Frame     : 5000us sync HIGH + 1500us LOW, then 40 data bits, sent 5x
 *   Bit 0     : 350us HIGH + 750us LOW
 *   Bit 1     : 750us HIGH + 350us LOW
 *   Payload   : [24b Remote ID][8b Channel][4b Button][4b Check]
 *   Buttons   : UP=0x1  STOP=0x5  DOWN=0x3
 *   Check     : check = button   (NOT an XOR!)
 *
 * Wiring (ESP32-S3-Zero example, SPI pins freely assignable):
 *   CC1101 GDO0->GPIO6  SCK->GPIO5  MISO->GPIO9  MOSI->GPIO7  CSN->GPIO8
 *   VCC->3V3  GND->GND
 *
 * Library: https://github.com/LSatan/SmartRC-CC1101-Driver-Lib
 */

#include <ELECHOUSE_CC1101_SRC_DRV.h>

#define GDO0_PIN 6
#define SCK_PIN  5
#define MISO_PIN 9
#define MOSI_PIN 7
#define CSN_PIN  8

#define BTN_UP   0x1
#define BTN_STOP 0x5
#define BTN_DOWN 0x3

// ---- CHANGE THESE to your own values (from the sniffer) ----
uint32_t MY_REMOTE_ID = 0xAABBCC;
uint8_t  MY_CHANNEL   = 1;
// ------------------------------------------------------------

void sendBit(bool one) {
  if (one) {                                     // bit 1: LONG HIGH + SHORT LOW
    digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(750);
    digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(350);
  } else {                                       // bit 0: SHORT HIGH + LONG LOW
    digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(350);
    digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(750);
  }
}

void sendDooya(uint32_t remoteID, uint8_t channel, uint8_t button) {
  uint8_t check = button & 0xF;                  // check = button

  uint64_t payload = ((uint64_t)remoteID << 16) |
                     ((uint64_t)channel  <<  8) |
                     ((uint64_t)button   <<  4) |
                     check;

  ELECHOUSE_cc1101.SetTx();
  pinMode(GDO0_PIN, OUTPUT);
  digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(5000);   // sync HIGH
  digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(1500);   // sync LOW
  for (int i = 39; i >= 0; i--) sendBit((payload >> i) & 1);
  digitalWrite(GDO0_PIN, LOW);
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);
}

// Repeat 5x so the motor reliably picks it up
void sendCommand(uint32_t id, uint8_t ch, uint8_t btn) {
  for (int i = 0; i < 5; i++) { sendDooya(id, ch, btn); delay(50); }
}

void setup() {
  Serial.begin(115200);

  ELECHOUSE_cc1101.setSpiPin(SCK_PIN, MISO_PIN, MOSI_PIN, CSN_PIN);
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(433.9205);
  ELECHOUSE_cc1101.setModulation(2);
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);

  Serial.println("Sending UP...");
  sendCommand(MY_REMOTE_ID, MY_CHANNEL, BTN_UP);
  delay(5000);

  Serial.println("Sending STOP...");
  sendCommand(MY_REMOTE_ID, MY_CHANNEL, BTN_STOP);
  delay(5000);

  Serial.println("Sending DOWN...");
  sendCommand(MY_REMOTE_ID, MY_CHANNEL, BTN_DOWN);

  Serial.println("Done.");
}

void loop() {}
