# Full Web-UI Firmware

A complete roller-shutter controller for ESP32 + CC1101. Everything is served
from the ESP itself — open its IP (or `http://rolladen.fritz.box`) in a browser.

## Features

- **Per-room control**: up / stop / down / *tilt* ("Luke" — down for N seconds then stop)
- **Schedules**: per-room up/down times, with optional daily random offset (±minutes)
- **Tilt mode**: evenings can close to a tilt position instead of fully down
- **Holiday mode**: presence simulation — random up (08–11h) and down (19–22h) times, re-rolled daily
- **Heat protection**: pulls sunny-side shutters to tilt when the forecast high
  exceeds a threshold *and* the sun is currently on that façade; raises them again
  when the sun moves on. Uses [Open-Meteo](https://open-meteo.com) (no API key).
  Sun direction is derived from configurable time windows per compass direction.
- **Position tracking**: never re-sends "tilt" to an already-tilted shutter (which
  would drive it fully down)
- **Manual override**: a manual command pauses heat protection for that room until
  the sun leaves its façade
- **History log**: last 30 actions with colour-coded source (manual / automatic / heat)
- **Non-blocking**: tilt uses a timer, not `delay()`, so the web UI stays responsive
- **File manager** (`/files`) and **web OTA** (`/ota`) — update HTML or firmware from
  the browser, no USB needed after the first flash
- Config lives in `data/rooms.json` — edit and re-upload, no recompile

## First flash

1. Set your WiFi SSID/password at the top of `CC1101.ino`
2. Set the CC1101 pins for your board (both ESP32-S3-Zero and classic 38-pin ESP32
   pin sets are included — comment/uncomment)
3. Flash `CC1101.ino`
4. Open the ESP's IP in a browser — a bootstrap upload page appears
5. Upload `index.html`, then the rest (`files.html`, `ota.html`, `rooms.json`) via `/files`

Copy `data/rooms.example.json` to `data/rooms.json` and fill in your own remote IDs
(from the sniffer). `rooms.json` is git-ignored so you don't commit your IDs.

## Libraries

- [SmartRC-CC1101-Driver-Lib](https://github.com/LSatan/SmartRC-CC1101-Driver-Lib)
- [ArduinoJson](https://arduinojson.org/)
- ESP32 board package (WiFi, WebServer, LittleFS, Update, HTTPClient — all included)

## Note

This is the author's personal, German-language UI firmware, shared as a real-world
reference. The protocol itself and minimal examples are in the repo root — start
there if you just want to control your shutters.
