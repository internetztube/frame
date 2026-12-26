// Web UI + JSON API on port 80. The UI itself is built from ui/src/web by `npm run build`
// and embedded gzipped in ui.h. Build with -D DEV_CORS to use the UI from `npm run dev`.
//
//   GET  /             the UI
//   GET  /api/status   name, ip, battery, ...
//   GET  /api/config   config.json, without flights.fr24Key (fr24KeySet instead)
//   PUT  /api/config   merged into config.json, restarts the app
//   PUT  /api/bg?app=&meta=  base64 1-bit frame   background layer for an app, meta = how it was made
//   GET  /api/oebb?q=  station search at OeBB (they have no CORS)
//   GET  /api/battery  battery log, "unix time,mV" every 15 min
//   GET  /api/screen   raw framebuffer (48000 bytes, 1 = white), X-Rotation: 90 / 270 = 480 px wide rows
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <WebServer.h>
#include <WiFi.h>
#include <mbedtls/base64.h>
#include "frame.h"
extern int32_t clockFixMs; // main.cpp
#include "ui.h"

static WebServer server(80);
int fr24CreditsToday(); // flights.cpp
extern int motion;      // main.cpp
extern uint32_t motionEdges;
extern int motionMv, sleepMvMin, sleepMvMax;
extern const char *awakeWhy;
extern uint32_t awakeUntil, sleptMs;
extern bool usbPowered;
bool motionStuck();
String oebbStations(const String &q); // transit.cpp
const char *resetWhy(); // debug.cpp

static void json(int code, const JsonDocument &doc) {
  String s;
  serializeJson(doc, s);
  server.send(code, "application/json", s);
}

// config without secrets: the Flightradar24 key stays on the board, the UI only learns that one is set
static void sendConfig() {
  JsonDocument out(config);
  const char *key = config["flights"]["fr24Key"] | "";
  if (out["flights"].is<JsonObject>()) {
    out["flights"].remove("fr24Key");
    out["flights"]["fr24KeySet"] = *key != 0;
  }
  json(200, out);
}

static void error(int code, const char *msg) {
  JsonDocument doc;
  doc["error"] = msg;
  json(code, doc);
}

// Every request has to be addressed to the frame itself (its IP or eink-frame-xxxx.local). A website that
// points its own name at the frame's address (DNS rebinding) would otherwise read and change everything here
// from a visitor's browser. Other websites can't write either way: a PUT from another origin needs a CORS
// preflight, and only a DEV_CORS build answers that.
static bool ours() {
  String host = server.hostHeader();
  if (host == WiFi.localIP().toString() || host.equalsIgnoreCase(apName + ".local")) return true;
  error(403, "not addressed to this frame");
  return false;
}

void webInit() {
  MDNS.begin(apName.c_str());
  MDNS.addService("http", "tcp", 80);
#ifdef DEV_CORS
  // only for `npm run dev` (UI on localhost talking to the board). Off by default: with CORS open any
  // website a visitor has open could PUT config or images to the frame.
  server.enableCORS(true);
#endif

  server.on("/", HTTP_GET, []() {
    if (!ours()) return;
    server.sendHeader("Content-Encoding", "gzip");
    server.send_P(200, "text/html", (const char *)UI_HTML_GZ, sizeof(UI_HTML_GZ));
  });

  server.on("/api/status", HTTP_GET, []() {
    if (!ours()) return;
    JsonDocument doc;
    doc["name"] = apName;
    doc["ip"] = WiFi.localIP().toString();
    doc["rssi"] = WiFi.RSSI();
    doc["uptime"] = millis() / 1000;
    doc["heap"] = ESP.getFreeHeap();
    doc["heapMax"] = ESP.getMaxAllocHeap(); // TLS needs ~50 kB in one piece
    doc["psram"] = ESP.getFreePsram();
    doc["fr24Credits"] = fr24CreditsToday(); // counted by the board, since 00:00 UTC
    doc["battery"] = batteryPct();           // -1: none
    doc["batteryMv"] = batteryMv();
    doc["tempC"] = (int)temperatureRead(); // the chip, there is no sensor on the cell
    doc["motion"] = motion;                  // 1 motion, 0 rest
    doc["motionMv"] = motionMv;              // KEY1 pin voltage
    // why it is awake right now, and how much of its life it slept
    doc["awake"] = usbPowered ? "computer on usb" : awakeWhy;
    doc["awakeForS"] = max(0, (int)(awakeUntil - millis()) / 1000);
    doc["sleptS"] = sleptMs / 1000;
    doc["clockFixMs"] = clockFixMs; // by how much the clock was off after the last sleep
    doc["lastStart"] = resetWhy(); // "brownout": the supply sagged, "crash" / "watchdog": the firmware
    doc["sleepMv"] = String(sleepMvMin) + "-" + String(sleepMvMax); // what it read while asleep
    doc["motionEdges"] = motionEdges;
    doc["motionStuck"] = motionStuck();      // "motion" for 15 min straight: ignored, see main.cpp
    json(200, doc);
  });

  server.on("/api/config", HTTP_GET, []() { if (ours()) sendConfig(); });
  server.on("/api/oebb", HTTP_GET, []() { // station search, ?q=
    if (!ours()) return;
    String q = server.arg("q");
    if (q.length() < 2 || q.length() > 60) return error(400, "2 to 60 characters");
    String found = oebbStations(q);
    if (!found.length()) return error(502, "OeBB doesn't answer");
    server.send(200, "application/json", found);
  });
  server.on("/api/battery", HTTP_GET, []() { // unix time,mV every 15 min, oldest first
    if (!ours()) return;
    String csv;
    for (const char *name : {"/battery.old.csv", "/battery.csv"}) {
      File f = LittleFS.open(name);
      if (f) csv += f.readString(), f.close();
    }
    server.send(200, "text/csv", csv);
  });
  server.on("/api/config", HTTP_PUT, []() {
    if (!ours()) return;
    stayAwake(300000, "web: settings saved");
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain")) || !doc.is<JsonObject>()) return error(400, "invalid json");
    // merge, don't replace: a stale browser tab only overwrites the keys it actually changed
    String before, after; // the same settings again (a client that repeats its request): nothing to restart
    serializeJson(config, before);
    for (JsonPair kv : doc.as<JsonObject>()) {
      if (kv.value().is<JsonObject>() && config[kv.key()].is<JsonObject>())
        for (JsonPair inner : kv.value().as<JsonObject>()) config[kv.key()][inner.key()] = inner.value();
      else config[kv.key()] = kv.value();
    }
    config["flights"].remove("fr24KeySet"); // read-only, in case a client echoes it back
    serializeJson(config, after);
    sendConfig();
    if (after == before) return;
    saveConfig();
    requestStartApp();
  });

  // Wi-Fi, settings, maps: gone. Only from the frame's own page: any website can send a request into the home
  // network (the other endpoints allow that for `npm run dev`), and erasing must not be one of them. So the
  // browser has to say the request comes from this very address (Origin), and that address has to be ours
  // (no DNS rebinding). Scripts use the serial command or the button.
  server.on("/api/factory", HTTP_PUT, []() {
    if (!ours()) return;
    if (server.header("Origin") != "http://" + server.hostHeader()) return error(403, "only from the frame's own page");
    server.send(204);
    delay(300); // let the answer go out
    factoryReset();
  });

  server.on("/api/bg", HTTP_PUT, []() {
    if (!ours()) return;
    String app = server.arg("app");
    for (char c : app)
      if (!isalnum(c)) return error(400, "bad app name"); // it ends up in a file path
    // how the background was made (e.g. the map's center and radius): the app draws with these,
    // so overlay and map can't drift apart, whatever the config says
    JsonDocument meta;
    if (server.hasArg("meta") && (deserializeJson(meta, server.arg("meta")) || !meta.is<JsonObject>()))
      return error(400, "meta must be a json object");
    const String &b64 = server.arg("plain");
    uint8_t *buf = (uint8_t *)malloc(FRAME_BYTES);
    size_t n = 0;
    bool ok = buf && !mbedtls_base64_decode(buf, FRAME_BYTES, &n, (const uint8_t *)b64.c_str(), b64.length()) &&
              n == FRAME_BYTES;
    if (ok) {
      LittleFS.mkdir("/bg");
      File f = LittleFS.open("/bg/" + app + ".bin", "w");
      ok = f && f.write(buf, FRAME_BYTES) == FRAME_BYTES;
      if (!meta.is<JsonObject>()) meta.to<JsonObject>();
      File m = LittleFS.open("/bg/" + app + ".json", "w");
      ok = ok && m && serializeJson(meta, m) > 0;
    }
    free(buf);
    if (!ok) return error(400, "need base64 of exactly 48000 bytes");
    server.send(204);
    requestStartApp(); // a new map: show it (the config the UI saves right after may be the same as before)
  });

  server.on("/api/screen", HTTP_GET, []() {
    if (!ours()) return;
    stayAwake(300000, "web: control panel open"); // the control panel polls this: open means live
    server.sendHeader("X-Rotation", String(epd.getRotation())); // 90 / 270: the buffer is 480 x 800
    server.send_P(200, "application/octet-stream", (const char *)epd.getBuffer(), FRAME_BYTES);
  });

  server.onNotFound([]() {
#ifdef DEV_CORS
    if (server.method() == HTTP_OPTIONS) { // CORS preflight from the dev server (PUT isn't a simple request)
      server.sendHeader("Access-Control-Allow-Methods", "GET, PUT");
      server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
      return server.send(204);
    }
#endif
    error(404, "not found");
  });
  static const char *keep[] = {"Origin"}; // WebServer only keeps the headers it is asked for
  server.collectHeaders(keep, 1);
  server.begin();
  Serial.printf("web ui: http://%s.local / http://%s\n", apName.c_str(), WiFi.localIP().toString().c_str());
}

void webLoop() { server.handleClient(); }
