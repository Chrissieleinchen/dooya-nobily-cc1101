#include <ELECHOUSE_CC1101_SRC_DRV.h>
#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Update.h>
#include <ArduinoJson.h>
#include <time.h>

const char* ssid     = "YOUR_WIFI_SSID";
const char* password = "YOUR_WIFI_PASSWORD";

// Stolberg-Breinig
#define WETTER_LAT 50.73
#define WETTER_LON 6.23

// === Pin-Belegung: passende Variante einkommentieren ===

// --- ESP32-S3-Zero (Waveshare) ---
#define GDO0_PIN 6
#define SCK_PIN  5
#define MISO_PIN 9
#define MOSI_PIN 7
#define CSN_PIN  8

// --- ESP32 DevKit 38-Pin (klassisch) ---
// #define GDO0_PIN 27
// #define SCK_PIN  14
// #define MISO_PIN 12
// #define MOSI_PIN 13
// #define CSN_PIN  15

#define MAX_ROOMS 16

WebServer server(80);

// === Raumdaten ===

struct Room {
  String   name;
  String   icon;
  uint32_t remoteID;
  uint8_t  channel;
  uint8_t  btnHoch;
  uint8_t  btnRunter;
  bool     hasCode;
  uint32_t lukeZeit;
  bool     autoEnabled;
  uint8_t  hochHour, hochMin;
  uint8_t  runterHour, runterMin;
  String   runterModus;
  bool     zufall;
  uint8_t  zufallMin;
  String   richtung;
  bool     hitzeBlockiert;
  bool     hochZurueckgehalten;
  int      offsetHoch;    // fester Zufallsversatz fuer heute (Minuten)
  int      offsetRunter;
  String   position;   // "oben","unten","luke","unbekannt" - letzter bekannter Stand
  bool     hitzeUebersteuert;  // manueller Eingriff: Hitzeschutz pausiert bis Sonne weg
  bool     lukeAktiv;          // laufende Luke-Fahrt (nicht-blockierend)
  unsigned long lukeStoppAt;   // millis() wann der Stop gesendet wird
};

Room rooms[MAX_ROOMS];
int numRooms = 0;

String getTimeStr(); // forward declaration

// === Urlaubsmodus ===
bool urlaubAktiv = false;
struct UrlaubZeit { int hochMin; int abendMin; bool abendLuke; };
UrlaubZeit urlaubZeiten[MAX_ROOMS];
int urlaubTag = -1;

// === Log ===
#define LOG_SIZE 30
struct LogEntry { String time; String room; String action; String quelle; };
LogEntry logBuf[LOG_SIZE];
int logCount = 0;
int logHead = 0;

void addLog(const String& room, const String& action, const String& quelle) {
  logBuf[logHead].time   = getTimeStr();
  logBuf[logHead].room   = room;
  logBuf[logHead].action = action;
  logBuf[logHead].quelle = quelle;
  logHead = (logHead + 1) % LOG_SIZE;
  if (logCount < LOG_SIZE) logCount++;
} // letzter Tag an dem gewürfelt wurde

void wuerfleUrlaubZeiten() {
  for (int i = 0; i < numRooms; i++) {
    urlaubZeiten[i].hochMin   = random(8*60, 11*60 + 1);      // 8:00 - 11:00
    urlaubZeiten[i].abendMin  = random(19*60, 22*60 + 1);     // 19:00 - 22:00
    urlaubZeiten[i].abendLuke = random(0, 2) == 1;            // 50/50
  }
  Serial.println("Urlaubszeiten neu gewuerfelt");
}

// === Hitzeschutz ===
bool  hitzeschutzAktiv = false;   // global
float hitzeSchwelle = 25.0;
float aktuelleTemp = 0;
float tagesMaxTemp = 0;
bool  wetterOk = false;
unsigned long lastWetterCheck = 0;

// Sonnenzeitfenster pro Richtung - aus rooms.json ladbar, hier Defaults
struct SonnenZeit { String richtung; int von; int bis; };
SonnenZeit sonnenZeiten[] = {
  {"ost",      6, 11},
  {"suedost",  8, 13},
  {"sued",    11, 16},
  {"suedwest",13, 18},
  {"west",    16, 21},
  {"nordwest",18, 21},
  {"nord",    99, 99},
};
const int NUM_SONNENZEITEN = 7;

bool sonneTrifftRichtung(const String& richtung) {
  struct tm t;
  if (!getLocalTime(&t)) return false;
  int h = t.tm_hour;
  for (int i = 0; i < NUM_SONNENZEITEN; i++) {
    if (richtung == sonnenZeiten[i].richtung)
      return h >= sonnenZeiten[i].von && h < sonnenZeiten[i].bis;
  }
  return false;
}

void holeWetter() {
  if (WiFi.status() != WL_CONNECTED) return;
  HTTPClient http;
  String url = "http://api.open-meteo.com/v1/forecast?latitude=" + String(WETTER_LAT, 4) +
               "&longitude=" + String(WETTER_LON, 4) +
               "&current=temperature_2m&daily=temperature_2m_max&timezone=auto";
  http.begin(url);
  int code = http.GET();
  if (code == 200) {
    String payload = http.getString();
    StaticJsonDocument<1024> doc;
    DeserializationError err = deserializeJson(doc, payload);
    if (!err) {
      aktuelleTemp = doc["current"]["temperature_2m"] | 0.0;
      tagesMaxTemp = doc["daily"]["temperature_2m_max"][0] | 0.0;
      wetterOk = true;
      Serial.printf("Wetter: aktuell=%.1f Tagesmax=%.1f\n", aktuelleTemp, tagesMaxTemp);
    } else {
      Serial.println("Wetter JSON Fehler");
    }
  } else {
    Serial.printf("Wetter HTTP Fehler: %d\n", code);
  }
  http.end();
}

// === JSON laden / speichern ===

bool loadRooms() {
  File f = LittleFS.open("/rooms.json", "r");
  if (!f) { Serial.println("rooms.json fehlt"); return false; }
  StaticJsonDocument<4096> doc;
  DeserializationError err = deserializeJson(doc, f);
  f.close();
  if (err) { Serial.print("JSON Fehler: "); Serial.println(err.c_str()); return false; }

  urlaubAktiv = doc["urlaubAktiv"] | false;
  hitzeschutzAktiv = doc["hitzeschutzAktiv"] | false;
  hitzeSchwelle = doc["hitzeSchwelle"] | 25.0;

  // Sonnenzeiten aus JSON laden (optional, sonst Defaults)
  if (doc.containsKey("sonnenzeiten")) {
    JsonObject sz = doc["sonnenzeiten"];
    for (int i = 0; i < NUM_SONNENZEITEN; i++) {
      if (sz.containsKey(sonnenZeiten[i].richtung)) {
        JsonArray pair = sz[sonnenZeiten[i].richtung];
        if (pair.size() == 2) {
          sonnenZeiten[i].von = pair[0];
          sonnenZeiten[i].bis = pair[1];
        }
      }
    }
    Serial.println("Sonnenzeiten aus JSON geladen");
  }

  JsonArray arr = doc["rooms"];
  numRooms = 0;
  for (JsonObject o : arr) {
    if (numRooms >= MAX_ROOMS) break;
    Room& r = rooms[numRooms];
    r.name          = o["name"]          | "?";
    r.icon          = o["icon"]          | "ti-window";
    r.remoteID      = strtoul((o["remoteID"] | "0x0"), nullptr, 16);
    r.channel       = o["channel"]       | 0;
    r.btnHoch       = o["btnHoch"]       | 1;
    r.btnRunter     = o["btnRunter"]     | 3;
    r.hasCode       = o["hasCode"]       | false;
    r.lukeZeit      = o["lukeZeit"]      | 8000;
    r.autoEnabled   = o["autoEnabled"]   | false;
    r.hochHour      = o["hochHour"]      | 9;
    r.hochMin       = o["hochMin"]       | 0;
    r.runterHour    = o["runterHour"]    | 22;
    r.runterMin     = o["runterMin"]     | 0;
    r.runterModus   = o["runterModus"]   | "runter";
    r.zufall        = o["zufall"]        | false;
    r.zufallMin     = o["zufallMin"]     | 15;
    r.richtung      = o["richtung"]      | "nord";
    r.hitzeBlockiert = false;
    r.hochZurueckgehalten = false;
    r.offsetHoch    = 0;
    r.offsetRunter  = 0;
    r.position      = "unbekannt";
    r.hitzeUebersteuert = false;
    r.lukeAktiv     = false;
    r.lukeStoppAt   = 0;
    numRooms++;
  }
  Serial.printf("%d Raeume geladen\n", numRooms);
  return true;
}

bool saveRooms() {
  StaticJsonDocument<4096> doc;
  doc["urlaubAktiv"] = urlaubAktiv;
  doc["hitzeschutzAktiv"] = hitzeschutzAktiv;
  doc["hitzeSchwelle"] = hitzeSchwelle;
  JsonObject sz = doc.createNestedObject("sonnenzeiten");
  for (int i = 0; i < NUM_SONNENZEITEN; i++) {
    JsonArray pair = sz.createNestedArray(sonnenZeiten[i].richtung);
    pair.add(sonnenZeiten[i].von);
    pair.add(sonnenZeiten[i].bis);
  }
  JsonArray arr = doc.createNestedArray("rooms");
  for (int i = 0; i < numRooms; i++) {
    Room& r = rooms[i];
    JsonObject o = arr.createNestedObject();
    char idbuf[12];
    snprintf(idbuf, sizeof(idbuf), "0x%06X", r.remoteID);
    o["name"]          = r.name;
    o["icon"]          = r.icon;
    o["remoteID"]      = idbuf;
    o["channel"]       = r.channel;
    o["btnHoch"]       = r.btnHoch;
    o["btnRunter"]     = r.btnRunter;
    o["hasCode"]       = r.hasCode;
    o["lukeZeit"]      = r.lukeZeit;
    o["autoEnabled"]   = r.autoEnabled;
    o["hochHour"]      = r.hochHour;
    o["hochMin"]       = r.hochMin;
    o["runterHour"]    = r.runterHour;
    o["runterMin"]     = r.runterMin;
    o["runterModus"]   = r.runterModus;
    o["zufall"]        = r.zufall;
    o["zufallMin"]     = r.zufallMin;
    o["richtung"]      = r.richtung;
  }
  File f = LittleFS.open("/rooms.json", "w");
  if (!f) { Serial.println("rooms.json schreiben fehlgeschlagen"); return false; }
  serializeJson(doc, f);
  f.close();
  return true;
}

// === Senden ===

void sendBit(bool one) {
  if (one) {
    digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(750);
    digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(350);
  } else {
    digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(350);
    digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(750);
  }
}

void sendDooya(uint32_t id, uint8_t ch, uint8_t btn) {
  uint8_t check = btn & 0xF;
  uint64_t payload = ((uint64_t)id  << 16) |
                     ((uint64_t)ch  <<  8) |
                     ((uint64_t)btn <<  4) |
                     check;
  ELECHOUSE_cc1101.SetTx();
  pinMode(GDO0_PIN, OUTPUT);
  digitalWrite(GDO0_PIN, HIGH); delayMicroseconds(5000);
  digitalWrite(GDO0_PIN, LOW);  delayMicroseconds(1500);
  for (int i = 39; i >= 0; i--) sendBit((payload >> i) & 1);
  digitalWrite(GDO0_PIN, LOW);
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);
}

void sendRaw(int idx, uint8_t btn, const String& quelle, const String& actionOverride = "") {
  Room& r = rooms[idx];
  if (!r.hasCode) return;
  for (int i = 0; i < 5; i++) { sendDooya(r.remoteID, r.channel, btn); delay(50); }
  Serial.printf("%s btn=0x%X\n", r.name.c_str(), btn);
  String action = actionOverride.length() ? actionOverride :
                   (btn == rooms[idx].btnHoch) ? "Hoch" :
                   (btn == 0x5) ? "Stop" :
                   (btn == rooms[idx].btnRunter) ? "Runter" : "?";
  addLog(r.name, action, quelle);
}

void doHoch(int idx, const String& q)   { rooms[idx].lukeAktiv = false; sendRaw(idx, rooms[idx].btnHoch, q);   rooms[idx].position = "oben"; }
void doRunter(int idx, const String& q) { rooms[idx].lukeAktiv = false; sendRaw(idx, rooms[idx].btnRunter, q); rooms[idx].position = "unten"; }
void doStop(int idx, const String& q)   { rooms[idx].lukeAktiv = false; sendRaw(idx, 0x5, q); }

void doHochAls(int idx, const String& q, const String& action) {
  rooms[idx].lukeAktiv = false;
  sendRaw(idx, rooms[idx].btnHoch, q, action);
  rooms[idx].position = "oben";
}

// Luke nicht-blockierend: Runter senden, Stop-Zeitpunkt merken,
// checkLukeTimer() im loop() sendet dann den Stop.
void doLuke(int idx, const String& quelle) {
  Room& r = rooms[idx];
  if (!r.hasCode) return;
  if (r.lukeAktiv) return;               // laeuft schon
  for (int i = 0; i < 5; i++) { sendDooya(r.remoteID, r.channel, r.btnRunter); delay(50); }
  r.lukeAktiv    = true;
  r.lukeStoppAt  = millis() + r.lukeZeit;
  addLog(r.name, "Luke", quelle);
  r.position = "luke";
  Serial.printf("%s Luke gestartet (%lums)\n", r.name.c_str(), r.lukeZeit);
}

// Muss regelmaessig im loop() aufgerufen werden
void checkLukeTimer() {
  unsigned long now = millis();
  for (int i = 0; i < numRooms; i++) {
    Room& r = rooms[i];
    if (r.lukeAktiv && (long)(now - r.lukeStoppAt) >= 0) {
      for (int k = 0; k < 5; k++) { sendDooya(r.remoteID, r.channel, 0x5); delay(50); }
      r.lukeAktiv = false;
      Serial.printf("%s Luke gestoppt\n", r.name.c_str());
    }
  }
}

// === NTP ===

void setupNTP() {
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org");
  struct tm t; int tries = 0;
  Serial.print("NTP");
  while (!getLocalTime(&t) && tries++ < 20) { delay(500); Serial.print("."); }
  Serial.println(getLocalTime(&t) ? " OK" : " FEHLER");
}

String getTimeStr() {
  struct tm t;
  if (!getLocalTime(&t)) return "--:--";
  char buf[6]; snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
  return String(buf);
}

// === Automatik ===

unsigned long lastAutoCheck = 0;
uint8_t lastAutoMinute = 255;

void checkAutomatik() {
  if (millis() - lastAutoCheck < 30000) return;
  lastAutoCheck = millis();
  struct tm t; if (!getLocalTime(&t)) return;

  // Wetter alle 15 Minuten aktualisieren
  if (millis() - lastWetterCheck > 15UL*60*1000 || lastWetterCheck == 0) {
    holeWetter();
    lastWetterCheck = millis();
  }

  // Urlaubszeiten einmal pro Tag neu würfeln
  if (urlaubAktiv && t.tm_mday != urlaubTag) {
    wuerfleUrlaubZeiten();
    urlaubTag = t.tm_mday;
  }

  // Zufallsversatz pro Raum einmal taeglich neu wuerfeln
  static int offsetTag = -1;
  if (t.tm_mday != offsetTag) {
    for (int i = 0; i < numRooms; i++) {
      rooms[i].offsetHoch   = rooms[i].zufall ? (random(0, rooms[i].zufallMin*2+1) - rooms[i].zufallMin) : 0;
      rooms[i].offsetRunter = rooms[i].zufall ? (random(0, rooms[i].zufallMin*2+1) - rooms[i].zufallMin) : 0;
    }
    offsetTag = t.tm_mday;
    Serial.println("Tages-Offsets neu gewuerfelt");
  }

  if (t.tm_min == lastAutoMinute) return;
  lastAutoMinute = t.tm_min;
  int now = t.tm_hour*60 + t.tm_min;

  for (int i = 0; i < numRooms; i++) {
    Room& r = rooms[i];
    if (!r.hasCode) continue;

    // Hitzeschutz hat Vorrang: global aktiv + heiss + Sonne kritisch fuer diesen Raum?
    bool sonneDa = hitzeschutzAktiv && wetterOk &&
                   tagesMaxTemp > hitzeSchwelle &&
                   sonneTrifftRichtung(r.richtung);

    // Manuelle Uebersteuerung endet wenn die Sonne aus der Richtung weg ist
    if (r.hitzeUebersteuert && !sonneDa) {
      r.hitzeUebersteuert = false;
      Serial.printf("Manuelle Uebersteuerung aufgehoben: %s\n", r.name.c_str());
    }

    // Hitzeschutz greift nicht solange manuell uebersteuert
    bool hitzeKritisch = sonneDa && !r.hitzeUebersteuert;

    // Sonne kommt in kritische Richtung -> auf Luke fahren (nur wenn nicht eh schon unten/luke)
    if (hitzeKritisch && !r.hitzeBlockiert) {
      r.hitzeBlockiert = true;
      if (r.position == "oben" || r.position == "unbekannt") {
        doLuke(i, "Hitzeschutz");
        Serial.printf("Hitzeschutz LUKE: %s\n", r.name.c_str());
      } else {
        addLog(r.name, "Hitze (schon unten)", "Hitzeschutz");
        Serial.printf("Hitzeschutz: %s schon unten/luke, kein Befehl\n", r.name.c_str());
      }
    }

    // Sonne weg -> wieder hoch
    if (r.hitzeBlockiert && !hitzeKritisch) {
      r.hitzeBlockiert = false;
      int runterZeit = r.runterHour*60 + r.runterMin;
      bool sollHoch = (r.position == "luke") || r.hochZurueckgehalten;
      r.hochZurueckgehalten = false;
      if (now < runterZeit && sollHoch) {
        doHochAls(i, "Hitzeschutz", "Hitzeschutz beendet (hoch)");
        Serial.printf("Hitzeschutz beendet, HOCH: %s\n", r.name.c_str());
      } else {
        Serial.printf("Hitzeschutz Ende, bleibt: %s\n", r.name.c_str());
      }
    }

    if (urlaubAktiv) {
      if (now == urlaubZeiten[i].hochMin) {
        if (hitzeKritisch) { r.hochZurueckgehalten = true; addLog(r.name, "Hoch blockiert", "Hitzeschutz"); Serial.printf("Hitzeschutz haelt Urlaub-Hoch zurueck: %s\n", r.name.c_str()); }
        else { doHoch(i, "Urlaub"); Serial.printf("Urlaub HOCH: %s\n", r.name.c_str()); }
      }
      if (now == urlaubZeiten[i].abendMin) {
        if (urlaubZeiten[i].abendLuke) {
          if (r.position != "luke") { doLuke(i, "Urlaub"); Serial.printf("Urlaub LUKE: %s\n", r.name.c_str()); }
        } else {
          if (r.position != "unten") { doRunter(i, "Urlaub"); Serial.printf("Urlaub RUNTER: %s\n", r.name.c_str()); }
        }
      }
      continue;
    }

    if (!r.autoEnabled) continue;
    if (now == r.hochHour*60 + r.hochMin + r.offsetHoch) {
      if (hitzeKritisch) { r.hochZurueckgehalten = true; addLog(r.name, "Hoch blockiert", "Hitzeschutz"); Serial.printf("Hitzeschutz haelt Hoch zurueck: %s\n", r.name.c_str()); }
      else { doHoch(i, "Automatik"); Serial.printf("Auto HOCH: %s\n", r.name.c_str()); }
    }
    if (now == r.runterHour*60 + r.runterMin + r.offsetRunter) {
      if (r.runterModus == "luke") {
        if (r.position == "luke") {
          Serial.printf("Auto LUKE uebersprungen (schon luke): %s\n", r.name.c_str());
        } else {
          doLuke(i, "Automatik"); Serial.printf("Auto LUKE: %s\n", r.name.c_str());
        }
      } else {
        if (r.position == "unten") {
          Serial.printf("Auto RUNTER uebersprungen (schon unten): %s\n", r.name.c_str());
        } else {
          doRunter(i, "Automatik"); Serial.printf("Auto RUNTER: %s\n", r.name.c_str());
        }
      }
      r.hitzeBlockiert = false;
      r.hochZurueckgehalten = false;
    }
  }
}

// === LittleFS serve mit Fallback ===

void serveFile(const char* path, const char* mime) {
  File f = LittleFS.open(path, "r");
  if (!f) {
    String html =
      "<!DOCTYPE html><html><head>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>Setup</title><style>"
      "body{font-family:sans-serif;background:#fff;color:#222;"
      "display:flex;flex-direction:column;align-items:center;"
      "justify-content:center;min-height:100vh;gap:14px;padding:20px}"
      "h2{color:#555;font-size:1rem}p{color:#999;font-size:.85rem;text-align:center}"
      ".missing{font-family:monospace;color:#c0392b;background:#f0f0f0;"
      "padding:6px 12px;border-radius:6px;font-size:.85rem}"
      "input[type=file]{background:#f0f0f0;color:#222;border:.5px solid #ddd;"
      "border-radius:8px;padding:8px;width:100%;max-width:300px}"
      "button{padding:12px 24px;background:#378ADD;color:#fff;border:none;"
      "border-radius:12px;cursor:pointer;font-size:1rem;font-weight:600}"
      "#msg{color:#999;font-size:.85rem}"
      "progress{width:100%;max-width:300px;accent-color:#378ADD}"
      "</style></head><body>"
      "<h2>Ersteinrichtung</h2><p>Datei nicht gefunden:</p>"
      "<div class='missing'>" + String(path) + "</div>"
      "<p>Lade die Datei hoch um fortzufahren:</p>"
      "<input type='file' id='f'><button onclick='upload()'>Hochladen</button>"
      "<div id='msg'>-</div>"
      "<progress id='p' value='0' max='100' style='display:none'></progress>"
      "<script>function upload(){"
      "var f=document.getElementById('f').files[0];"
      "if(!f){document.getElementById('msg').innerText='Keine Datei!';return;}"
      "var fd=new FormData();fd.append('file',f,f.name);"
      "var xhr=new XMLHttpRequest();xhr.open('POST','/api/upload');"
      "xhr.upload.onprogress=function(e){if(e.lengthComputable){"
      "var p=Math.round(e.loaded/e.total*100);"
      "document.getElementById('p').style.display='block';"
      "document.getElementById('p').value=p;"
      "document.getElementById('msg').innerText='Upload: '+p+'%';}};"
      "xhr.onload=function(){document.getElementById('msg').innerText='Fertig!';location.reload();};"
      "xhr.send(fd);}</script></body></html>";
    server.send(200, "text/html", html);
    return;
  }
  server.streamFile(f, mime);
  f.close();
}

// === Filemanager ===

void handleFileList() {
  String json = "[";
  File root = LittleFS.open("/");
  File file = root.openNextFile();
  bool first = true;
  while (file) {
    if (!first) json += ",";
    json += "{\"name\":\"" + String(file.name()) + "\",\"size\":" + String(file.size()) + "}";
    first = false;
    file = root.openNextFile();
  }
  json += "]";
  server.send(200, "application/json", json);
}

File uploadFile;
void handleFileUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) {
    String path = "/" + upload.filename;
    uploadFile = LittleFS.open(path, "w");
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (uploadFile) uploadFile.write(upload.buf, upload.currentSize);
  } else if (upload.status == UPLOAD_FILE_END) {
    if (uploadFile) uploadFile.close();
  }
}

void handleFileDelete() {
  String path = "/" + server.arg("name");
  server.send(LittleFS.remove(path) ? 200 : 404, "text/plain", "OK");
}

void handleFileDownload() {
  String path = "/" + server.arg("name");
  File f = LittleFS.open(path, "r");
  if (!f) { server.send(404, "text/plain", "Nicht gefunden"); return; }
  server.sendHeader("Content-Disposition", "attachment; filename=\"" + server.arg("name") + "\"");
  server.streamFile(f, "application/octet-stream");
  f.close();
}

// === State / Steuerung ===

void handleState() {
  StaticJsonDocument<4096> doc;
  doc["time"] = getTimeStr();
  doc["urlaubAktiv"] = urlaubAktiv;
  doc["hitzeschutzAktiv"] = hitzeschutzAktiv;
  doc["hitzeSchwelle"] = hitzeSchwelle;
  doc["aktuelleTemp"] = aktuelleTemp;
  doc["tagesMaxTemp"] = tagesMaxTemp;
  doc["wetterOk"] = wetterOk;
  JsonArray arr = doc.createNestedArray("rooms");
  for (int i = 0; i < numRooms; i++) {
    Room& r = rooms[i];
    JsonObject o = arr.createNestedObject();
    o["name"]          = r.name;
    o["icon"]          = r.icon;
    o["hasCode"]       = r.hasCode;
    o["lukeZeit"]      = r.lukeZeit;
    o["autoEnabled"]   = r.autoEnabled;
    o["hochHour"]      = r.hochHour;
    o["hochMin"]       = r.hochMin;
    o["runterHour"]    = r.runterHour;
    o["runterMin"]     = r.runterMin;
    o["runterModus"]   = r.runterModus;
    o["zufall"]        = r.zufall;
    o["zufallMin"]     = r.zufallMin;
    o["richtung"]      = r.richtung;
    o["hitzeBlockiert"] = r.hitzeBlockiert;
    o["position"]      = r.position;
  }
  String out; serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleCmd() {
  int idx = server.arg("room").toInt();
  String action = server.arg("action");
  if (idx < 0 || idx >= numRooms) { server.send(400); return; }
  if      (action == "up")    doHoch(idx, "Manuell");
  else if (action == "stop")  doStop(idx, "Manuell");
  else if (action == "down")  doRunter(idx, "Manuell");
  else if (action == "luke")  doLuke(idx, "Manuell");
  rooms[idx].hitzeUebersteuert = true;   // Hitzeschutz pausiert bis die Sonne weg ist
  rooms[idx].hitzeBlockiert = false;
  rooms[idx].hochZurueckgehalten = false;
  server.send(200, "text/plain", "OK");
}

void handleLog() {
  StaticJsonDocument<2048> doc;
  JsonArray arr = doc.createNestedArray("log");
  for (int i = 0; i < logCount; i++) {
    int idx = (logHead - 1 - i + LOG_SIZE) % LOG_SIZE;
    JsonObject o = arr.createNestedObject();
    o["time"]   = logBuf[idx].time;
    o["room"]   = logBuf[idx].room;
    o["action"] = logBuf[idx].action;
    o["quelle"] = logBuf[idx].quelle;
  }
  String out; serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void handleSetAuto() {
  int idx = server.arg("room").toInt();
  if (idx < 0 || idx >= numRooms) { server.send(400); return; }
  rooms[idx].autoEnabled = server.arg("enabled").toInt() == 1;
  saveRooms();
  server.send(200, "text/plain", "OK");
}

void handleSetUrlaub() {
  urlaubAktiv = server.arg("aktiv").toInt() == 1;
  if (urlaubAktiv) {
    wuerfleUrlaubZeiten();
    struct tm t;
    if (getLocalTime(&t)) urlaubTag = t.tm_mday;
  }
  saveRooms();
  server.send(200, "text/plain", "OK");
}

void handleSetSchedule() {
  int idx = server.arg("room").toInt();
  if (idx < 0 || idx >= numRooms) { server.send(400); return; }
  Room& r = rooms[idx];
  r.hochHour      = server.arg("hh").toInt();
  r.hochMin       = server.arg("hm").toInt();
  r.runterHour    = server.arg("rh").toInt();
  r.runterMin     = server.arg("rm").toInt();
  r.runterModus   = server.arg("modus");
  r.zufall        = server.arg("zufall").toInt() == 1;
  r.zufallMin     = server.arg("zmin").toInt();
  if (server.hasArg("luke")) r.lukeZeit = server.arg("luke").toInt();
  saveRooms();
  server.send(200, "text/plain", "OK");
}

void handleSetHitzeSchutz() {
  hitzeschutzAktiv = server.arg("aktiv").toInt() == 1;
  saveRooms();
  server.send(200, "text/plain", "OK");
}

void handleSetHitzeSchwelle() {
  if (server.hasArg("schwelle")) {
    hitzeSchwelle = server.arg("schwelle").toFloat();
    saveRooms();
  }
  server.send(200, "text/plain", "OK");
}

void handleReload() {
  loadRooms();
  server.send(200, "text/plain", "OK");
}

// === OTA ===

void handleOTAUpload() {
  HTTPUpload& upload = server.upload();
  if (upload.status == UPLOAD_FILE_START) Update.begin(UPDATE_SIZE_UNKNOWN);
  else if (upload.status == UPLOAD_FILE_WRITE) Update.write(upload.buf, upload.currentSize);
  else if (upload.status == UPLOAD_FILE_END) Update.end(true);
}

// === Setup & Loop ===

void setup() {
  Serial.begin(115200);
  ELECHOUSE_cc1101.setSpiPin(SCK_PIN, MISO_PIN, MOSI_PIN, CSN_PIN);
  ELECHOUSE_cc1101.Init();
  ELECHOUSE_cc1101.setMHZ(433.9205);
  ELECHOUSE_cc1101.setModulation(2);
  ELECHOUSE_cc1101.SetRx();
  pinMode(GDO0_PIN, INPUT);

  if (!LittleFS.begin(true)) Serial.println("LittleFS Fehler!");
  else Serial.println("LittleFS OK");

  loadRooms();

  // --- Netzwerk ---
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(100);

  // Feste IP (optional): die folgenden 4 Zeilen einkommentieren.
  // IPAddress local_IP(192, 168, 178, 50);
  // IPAddress gateway(192, 168, 178, 1);
  // IPAddress subnet(255, 255, 255, 0);
  // WiFi.config(local_IP, gateway, subnet, gateway);

  WiFi.setHostname("rolladen");   // erreichbar als http://rolladen.fritz.box
  WiFi.begin(ssid, password);
  Serial.print("WiFi");
  int versuche = 0;
  while (WiFi.status() != WL_CONNECTED && versuche++ < 40) { delay(500); Serial.print("."); }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("\nIP: "); Serial.println(WiFi.localIP());
    Serial.print("Hostname: "); Serial.println(WiFi.getHostname());
  } else {
    Serial.println("\nWiFi nicht verbunden - laufe trotzdem weiter");
  }

  setupNTP();
  randomSeed(analogRead(0));

  server.on("/", []() { serveFile("/index.html", "text/html; charset=utf-8"); });
  server.on("/state",       handleState);
  server.on("/log",         handleLog);
  server.on("/cmd",         handleCmd);
  server.on("/setauto",     handleSetAuto);
  server.on("/seturlaub",   handleSetUrlaub);
  server.on("/setschedule", handleSetSchedule);
  server.on("/sethitze",    handleSetHitzeSchwelle);
  server.on("/sethitzeschutz", handleSetHitzeSchutz);
  server.on("/reload",      handleReload);
  server.on("/files",        HTTP_GET, []() { serveFile("/files.html", "text/html; charset=utf-8"); });
  server.on("/api/files",    HTTP_GET, handleFileList);
  server.on("/api/delete",   HTTP_GET, handleFileDelete);
  server.on("/api/download", HTTP_GET, handleFileDownload);
  server.on("/api/upload",   HTTP_POST, []() { server.send(200, "text/plain", "OK"); }, handleFileUpload);
  server.on("/ota", HTTP_GET, []() { serveFile("/ota.html", "text/html; charset=utf-8"); });
  server.on("/ota", HTTP_POST,
    []() { server.send(200, "text/plain", Update.hasError() ? "FEHLER!" : "OK! Neustart..."); delay(1000); ESP.restart(); },
    handleOTAUpload);

  server.begin();
  Serial.println("Bereit!");
}

void loop() {
  server.handleClient();
  checkLukeTimer();
  checkAutomatik();
}
