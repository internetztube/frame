// Standalone frame: Wi-Fi via captive portal, web UI + API on the board, apps draw live data
// over backgrounds the browser rendered. See ../CLAUDE.md.
//
// Serial commands (115200): "portal", "dump", "restart", "sleep", "app <id>".
// Power: see "power" below (saver: sleeps while nobody is there, motion sensor wakes it).
// After every refresh the framebuffer goes out as "FRAME:<base64>" when a host listens,
// so what the panel shows can be checked without looking at it (ui: npm run screen).
#include <LittleFS.h>
#include <Preferences.h>
#include <WiFiManager.h>
#include <esp_mac.h>
#include <esp_sleep.h>
#include <soc/usb_serial_jtag_struct.h>
#include <esp_sntp.h>
#include "frame.h"
#include "portal.h"
#include "splash.h"

extern bool usbPowered; // display.cpp, for the charging bolt
static bool portalAsked = false; // portal on demand: being on the Wi-Fi meanwhile is normal

#if CONFIG_IDF_TARGET_ESP32C6
#define PIN_BUTTON 9 // BOOT button (press after boot, not during: it's a strapping pin)
#define PIN_MOTION 1 // IO1: the only free LP GPIO, AM312 OUT straight, sensor on 3V3
#define MOTION_MV 400 // measured 27.11.2026: ~0 mV at rest, ~800 mV on motion (why not 3 V: open)
#else
#define PIN_BUTTON 5 // D4 (KEY3); hold at boot to open the setup portal
// D1 (KEY1, 10k pull-up on the board): motion sensor. One rule for one frame: on eink-frame-3fc4 KEY1 is
// broken, its sensor is soldered to KEY2 (D2 = GPIO3, same pull-up). Keyed to the board's own name (from its
// MAC), so it holds after every flash and factory reset, also from the public repo.
#define PIN_MOTION (apName.endsWith("3fc4") ? 3 : 2)
#define MOTION_MV 2700
#endif
extern int motion, motionMv; // below

String apName;
JsonDocument config;
static WiFiManager wm;
static String pass;
static bool restartPending = false;

// The clock from the internet, on boot and after every sleep: asleep the chip counts time with a rough oscillator
// (64 s off after 2.6 h) and the hourly NTP of its own never gets its turn. Waits for the answer up to `wait` ms.
int32_t clockFixMs = 0; // the last correction, for /api/status
static void syncClock(uint32_t wait) {
  struct timeval a, b;
  gettimeofday(&a, nullptr);
  uint32_t t = millis();
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  // ponytail: Vienna hardcoded, make it a setting if the frame ever moves
  configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org");
  while (millis() - t < wait && sntp_get_sync_status() != SNTP_SYNC_STATUS_COMPLETED) delay(10);
  if (!wait) return;
  t = millis() - t;
  gettimeofday(&b, nullptr);
  clockFixMs = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_usec - a.tv_usec) / 1000 - (int32_t)t;
  Serial.printf("clock: %s after %u ms, corrected by %d ms\n", t < wait ? "set" : "no answer", (unsigned)t, (int)clockFixMs);
}
static const App *app = nullptr;
#define PARTS 6 // apps on one screen: config.app (with config.span), then config.below = [{app, share: % of the height, span: columns}]
// A part only at certain hours: {app, hours: [5, 13]} = from 5:00 until 13:00, [15, 2] goes over midnight. The news in
// the morning, the matches in the evening. No clock yet: every part counts as on.
static bool inHours(JsonObjectConst b) {
  struct tm t;
  if (b["hours"].isNull() || !getLocalTime(&t, 0)) return true;
  const int from = b["hours"][0] | 0, to = b["hours"][1] | 24, h = t.tm_hour;
  return from <= to ? h >= from && h < to : h >= from || h < to;
}
static uint32_t hoursMask() { // which parts are on now: another value = lay the screen out again
  uint32_t m = 0, bit = 1;
  for (JsonObjectConst b : config["below"].as<JsonArrayConst>()) m |= inHours(b) ? bit : 0, bit <<= 1;
  return m;
}
static uint32_t shownMask = 0;
static const App *parts[PARTS];
static int partSpan[PARTS], partPct[PARTS], partFrom[PARTS], partCol[PARTS], partRow[PARTS], partUnder[PARTS], nParts = 1, partCols = 2;
static uint32_t nextTick = 0;
static bool appPending = false;
static bool sleepPending = false;
static uint32_t findD9 = 0; // "find d9": since when GPIO8 blinks

// --- apps -------------------------------------------------------------------------------

// home screen: how to reach the web UI
static void onlineStart() {
  String ip = WiFi.localIP().toString();
  showCard(ONLINE_BG, ONLINE_BG_P, "http://" + ip + "/", apName + ".local", ip);
}

void flightsStart();
uint32_t flightsTick();
void transitStart();
uint32_t transitTick();
void newsStart();
uint32_t newsTick();
void localStart();
uint32_t localTick();
void weatherStart();
uint32_t weatherTick();
void stibStart();
uint32_t stibTick();
void footballStart();
uint32_t footballTick();
void councilStart();
void standingsStart();
uint32_t standingsTick();
uint32_t councilTick();
void briefStart();
uint32_t briefTick();
void stocksStart();
uint32_t stocksTick();
void debugStart();
uint32_t debugTick();

const App apps[] = {
    {"online", onlineStart, nullptr, true},
    {"flights", flightsStart, flightsTick, true},
    {"transit", transitStart, transitTick, true},
    {"news", newsStart, newsTick, true},
    {"local", localStart, localTick, true},
    {"weather", weatherStart, weatherTick, true},
    {"stib", stibStart, stibTick, true},
    {"football", footballStart, footballTick, true},
    {"council", councilStart, councilTick, true},
    {"table", standingsStart, standingsTick, true},
    {"stocks", stocksStart, stocksTick, true},
    {"brief", briefStart, briefTick, true},
    {"debug", debugStart, debugTick, true},
    {nullptr, nullptr, nullptr, false},
};

void requestStartApp() { appPending = true; }

// config.rotation: 0 landscape, 90 / 270 portrait, 180 upside down. Apps that can't yet stay landscape
static int rotation(bool rotates) {
  int rot = config["rotation"] | 270; // the frames hang in portrait, this way up with the Seengreat board
  return rotates && (rot == 90 || rot == 180 || rot == 270) ? rot : 0;
}

// start or tick what is on the screen; several apps: each in its part (see partBegin()). Returns the ms until the next tick
const char *partApp = nullptr;
bool partHug = false, partLevel = false;
static uint32_t runApps(bool start) {
  uint32_t ms = UINT32_MAX;
  for (int i = 0; i < nParts; i++) {
    static int used[PARTS]; // an {under: true} part follows the end of the one above it
    partAfter = i && partUnder[i] ? used[i - 1] : 0;
    partNarrow = config[parts[i]->id]["narrow"] | 0; // "mach das Fenster ein bisschen schmäler"
    if (nParts > 1) partBegin(partFrom[i], partPct[i], partCol[i], partSpan[i], partCols, !strcmp(parts[i]->id, "flights"));
    partHug = i + 1 < nParts && partUnder[i + 1]; // the part below sits right under it
    partLevel = false;
    layUsed = 0, partApp = parts[i]->id; // after partBegin(): it puts the part before this one in place and needs its layUsed
    if (start) parts[i]->start();
    else ms = min(ms, parts[i]->tick());
    if (layUsed) used[i] = layUsed;
  }
  if (nParts > 1) partBegin(0, 0, 0, 0, 0);
  return ms;
}

// The parts flow into rows of 2 columns (3 in landscape): `span` columns wide each (0 = all), a part that doesn't fit
// starts a new row, the last one of a row takes what is left. A row is as high as its first part's `share` says (10-70 %),
// the top row gets the rest and keeps 20 % at least
static void layParts() {
  partCols = epd._bbep.width > epd._bbep.height ? 3 : 2;
  if (!(config["manual"] | false)) { // nobody set sizes (web UI: "Advanced"): the frame arranges the parts itself
    auto wide = [](const App *a) { return !strcmp(a->id, "news") || !strcmp(a->id, "flights") || !strcmp(a->id, "football"); }; // headlines, the map and the matches want the whole width
    auto weight = [](const App *a) { return !strcmp(a->id, "transit") || !strcmp(a->id, "flights") || !strcmp(a->id, "football") || !strcmp(a->id, "news") ? 3 : 2; }; // how much of the height
    const bool pair = partCols == 3 || nParts >= 3; // portrait: two parts are better below one another
    int row[PARTS], w[PARTS] = {}, rows = 0, total = 0;
    for (int i = 0, inRow = partCols; i < nParts; i++) {
      if (!i || wide(parts[i]) || !pair || inRow >= partCols) rows++, inRow = wide(parts[i]) ? partCols : 1;
      else inRow++;
      row[i] = rows - 1, w[rows - 1] = max(w[rows - 1], weight(parts[i]));
    }
    for (int r = 0; r < rows; r++) total += w[r];
    for (int i = 0; i < nParts; i++) {
      int k = 0, j = 0;
      for (int q = 0; q < nParts; q++) k += row[q] == row[i], j += q < i && row[q] == row[i];
      partSpan[i] = k == 1 ? 0 : partCols == 3 && k == 2 ? (j ? 1 : 2) : 1;
      partPct[i] = 100 * w[row[i]] / total;
    }
  }
  int f[PARTS], nf = 0; // the parts that flow; one with {under: true} takes the lower part of the cell before it instead
  for (int i = 0; i < nParts; i++)
    if (!i || !partUnder[i]) f[nf++] = i;
  int rows = 0, c = partCols, first[PARTS];
  const bool stretch = config["stretch"] | true; // false: a row's last part keeps its width, the rest of the row stays free
  for (int k = 0; k < nf; k++) {
    const int i = f[k], s = partSpan[i] < 1 || partSpan[i] > partCols ? partCols : partSpan[i];
    if (c + s > partCols) {
      if (k && stretch) partSpan[f[k - 1]] += partCols - c;
      first[rows++] = i, c = 0;
    }
    partRow[i] = rows - 1, partCol[i] = c, partSpan[i] = s, c += s;
  }
  if (stretch) partSpan[f[nf - 1]] += partCols - c;
  int pct[PARTS], sum = 0;
  for (int r = 1; r < rows; r++) sum += pct[r] = min(constrain((int)partPct[first[r]], 10, 70), 80 - sum - 10 * (rows - 1 - r));
  pct[0] = 100 - sum;
  for (int k = 0, from = 0; k < nf; k++) {
    const int i = f[k];
    if (k && partRow[i] != partRow[f[k - 1]]) from += pct[partRow[f[k - 1]]];
    partFrom[i] = from, partPct[i] = pct[partRow[i]];
  }
  for (int i = 1; i < nParts; i++) {
    if (!partUnder[i] || i == f[0]) continue;
    const int h = max(1, partPct[i - 1] * partUnder[i] / 100); // its share of that cell's height
    partRow[i] = partRow[i - 1], partCol[i] = partCol[i - 1], partSpan[i] = partSpan[i - 1];
    partFrom[i] = partFrom[i - 1] + partPct[i - 1] - h, partPct[i] = h; // the one above keeps the whole cell, see partAfter
  }
}

void startApp() {
  const char *id = config["app"] | "online";
  const App *prev = app;
  app = &apps[0];
  for (const App *a = apps; a->id; a++)
    if (!strcmp(a->id, id)) app = a;
  // more apps on the same screen: all must redraw by themselves and share (not the home card), each once
  // config.belowWide (+ config.spanWide): another arrangement of the parts for the frame lying on its side
  // ("eine zweite Version, horizontal, wenn ich den Frame umlegen möchte"); without it landscape uses config.below too
  const bool wide = (int)(config["rotation"] | 270) % 180 == 0 && config["belowWide"].is<JsonArrayConst>();
  nParts = 1, parts[0] = app, partSpan[0] = wide ? config["spanWide"] | 0 : config["span"] | 0, partPct[0] = 0, partUnder[0] = 0;
  String names = app->id;
  for (JsonObjectConst b : (wide ? config["belowWide"] : config["below"]).as<JsonArrayConst>())
    for (const App *a = apps; a->id; a++) {
      bool twice = false;
      for (int i = 0; i < nParts; i++) twice |= parts[i] == a;
      if (b["app"] != a->id || twice || !a->tick || !app->tick || nParts == PARTS || !inHours(b)) continue;
      // {under: true, share: 45} (with config.manual): no cell of its own, the lower 45 % of the part before it ("the fund under the departures")
      partUnder[nParts] = (config["manual"] | false) && (b["under"] | false) ? constrain((int)(b["share"] | 40), 20, 80) : 0;
      parts[nParts] = a, partSpan[nParts] = b["span"] | 0, partPct[nParts++] = b["share"] | 25, names += String(" + ") + a->id;
    }
  shownMask = hoursMask();
  int rot = rotation(app->rotates);
  requestFull(); // also for the same app with new settings: another layout left ghosts with a partial refresh
  epd.setRotation(rot);
  displayTune();
  layParts();
  partReset();
  Serial.printf("app: %s\n", names.c_str());
  runApps(true);
  nextTick = millis();
}

// --- config -----------------------------------------------------------------------------

void saveConfig() {
  File f = LittleFS.open("/config.json", "w");
  serializeJson(config, f);
}

static void loadConfig() {
  File f = LittleFS.open("/config.json");
  if (!f || deserializeJson(config, f)) config.to<JsonObject>();
}

// --- wifi -------------------------------------------------------------------------------

// xxxx-xxxx without look-alikes (0/o, 1/l/i), fresh on every portal start so strangers can't join
static String randomPassword() {
  const char *abc = "abcdefghjkmnpqrstuvwxyz23456789";
  String p;
  for (int i = 0; i < 9; i++) p += i == 4 ? '-' : abc[esp_random() % 31];
  return p;
}

static void setupWifi() {
  uint8_t mac[6];
  esp_read_mac(mac, ESP_MAC_WIFI_STA); // works before WiFi is started, WiFi.macAddress() doesn't
  char name[20];
  snprintf(name, sizeof(name), "eink-frame-%02x%02x", mac[4], mac[5]);
  apName = name;
  pass = randomPassword();

  Preferences prefs;
  prefs.begin("frame");
  bool portal = digitalRead(PIN_BUTTON) == LOW || prefs.getBool("portal", false);
  prefs.putBool("portal", false);

  wm.setSaveConfigCallback([]() { restartPending = true; }); // boot again cleanly with the new Wi-Fi
  wm.setAPCallback([](WiFiManager *) {
    Serial.printf("portal: %s / %s\n", apName.c_str(), pass.c_str());
    epd.setRotation(rotation(true)); // the portal shows before any app
    showCard(SETUP_BG, SETUP_BG_P, "WIFI:T:WPA;S:" + apName + ";P:" + pass + ";;", apName, pass);
  });
  wm.setCustomHeadElement(PORTAL_HEAD);
  wm.setTitle("Hi.");
  wm.setCustomMenuHTML("<form action='/wifi' method='get'><button>Choose your Wi-Fi</button></form><br/>");
  static const char *menu[] = {"custom"}; // no info, update or exit pages: one thing to do here
  wm.setMenu(menu, 1);
  wm.setHostname(apName.c_str());
  wm.setConfigPortalBlocking(false); // loop() keeps running: serial commands, restart after save
  wm.setConfigPortalTimeout(0);
  wm.setConnectTimeout(20); // without it WiFiManager gave up before the C6 had joined: "Connect to new AP Failed"
  // a failed join restarts too: WiFi.status() stays "failed" after one refusal and WiFiManager then fails every
  // further try of that portal within a second, whatever the password (24.12.2026)
  wm.setBreakAfterConfig(true);
  // why a router said no (202 = it refused the login, 15/204 = wrong password, 201 = not found): the only way to tell
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
    Serial.printf("wifi: lost, reason %d (%s), status %d\n", info.wifi_sta_disconnected.reason,
                  WiFi.disconnectReasonName((wifi_err_reason_t)info.wifi_sta_disconnected.reason), WiFi.status());
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  portalAsked = portal;
  // portal on demand (D4 held at boot or "portal" command) or when the saved Wi-Fi doesn't work
  if (portal) wm.startConfigPortal(apName.c_str(), pass.c_str());
  else if (wm.autoConnect(apName.c_str(), pass.c_str())) {
    // modem sleep wakes the radio only every few 100 ms: a 64 KB upload took 12 s with it.
    // ponytail: USB powered, so off; turn it back on together with deep sleep for battery use
    WiFi.setSleep(false);
    syncClock(0);
    Serial.printf("wifi ok, ip=%s\n", WiFi.localIP().toString().c_str());
    if (prefs.getUChar("rounds", 0)) prefs.putUChar("rounds", 0);
    webInit();
    startApp();
  }
}

// --- serial -----------------------------------------------------------------------------

static void showEmpty(uint32_t s);
static void showStop(uint8_t why, uint32_t s);
void factoryReset();
static uint32_t netFailSince;
static void handleSerial() {
  if (!Serial.available()) return;
  String cmd = Serial.readStringUntil('\n');
  cmd.trim();
  if (cmd == "portal") {
    Preferences prefs;
    prefs.begin("frame");
    prefs.putBool("portal", true);
    restartPending = true;
  } else if (cmd == "dump") dumpFrame();
  else if (cmd == "panel") panelTest();
  else if (cmd == "mat") app = nullptr, matGuide(); // stays until the next restart
  else if (cmd == "restart") restartPending = true;
  else if (cmd == "empty") showEmpty(20);  // the "battery empty" screen, back after 20 s
  else if (cmd == "hot") showStop(2, 20);  // the "too hot" screen
  else if (cmd == "factory") factoryReset();
  else if (cmd == "nowifi") showStop(4, 20);   // the "no Wi-Fi" pause screen, back after 20 s
  else if (cmd == "dropwifi") WiFi.disconnect();   // footer says NO WI-FI, the setup opens after NO_WIFI_MS
  else if (cmd == "scan") { // what the frame hears: auth 3 = WPA2, 4 = WPA/WPA2, 6 = WPA3, 7 = WPA2/WPA3
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n; i++)
      Serial.printf("scan: %s %s ch %d %d dBm auth %d\n", WiFi.SSID(i).c_str(), WiFi.BSSIDstr(i).c_str(), (int)WiFi.channel(i), (int)WiFi.RSSI(i), (int)WiFi.encryptionType(i));
    Serial.printf("scan: %d networks\n", n);
  } else if (cmd.startsWith("join ")) { // "join <ssid>|<password>": a join without the portal's form in between
    int bar = cmd.indexOf('|');
    Serial.printf("join: begin = %d\n", (int)WiFi.begin(cmd.substring(5, bar).c_str(), cmd.substring(bar + 1).c_str()));
  }
  else if (cmd == "pins") { // where is the sensor soldered? rest ~2.2 V, motion ~3.2 V; an empty KEY reads ~3.1 V
#if !CONFIG_IDF_TARGET_ESP32C6
    Serial.printf("pins: KEY1/GPIO2 %d mV, KEY2/GPIO3 %d mV, KEY3/GPIO5 %d mV (the firmware reads GPIO%d)\n",
                  (int)analogReadMilliVolts(2), (int)analogReadMilliVolts(3), (int)analogReadMilliVolts(5), PIN_MOTION);
    pinMode(PIN_BUTTON, INPUT_PULLUP); // the reading switched it to analog
#endif
  }
  else if (cmd == "nonet") netResult(false), netFailSince -= 61000; // footer says NO INTERNET until a fetch works again
  else if (cmd == "find d9") findD9 = millis() | 1; // D9 blinks for 10 min: find the pad with a multimeter
  else if (cmd == "sleep") sleepPending = true; // try the power saver on USB (the console drops while it sleeps)
  else if (cmd.startsWith("app ")) {
    config["app"] = cmd.substring(4);
    saveConfig();
    startApp();
  } else Serial.printf("commands: portal | dump | panel | mat | pins | nowifi | dropwifi | restart | empty | hot | nonet | factory | sleep | find d9 | app <id>  (motion: %d, %d mV)\n", motion, motionMv);
}

// --- motion sensor ----------------------------------------------------------------------
// AM312 (HW-740) on KEY1. The board's 10k pull-up there beats the sensor's weak low: ~2.2 V at
// rest, ~3.2 V on motion, both read as HIGH. So the pin is measured (GPIO2 is an ADC pin).
// Calibration knob: config.motionMv (threshold, default 2700). KEY1 pressed reads ~0 = no motion.

int motion = -1;          // 1 motion, 0 rest, -1 before the first read
int motionMv = 0;         // last reading
// debug app: what the sensor pin read, [on USB power][motion] = {lowest, highest}. Does the level shift with the charger on?
int seenMv[2][2][2] = {{{9999, 0}, {9999, 0}}, {{9999, 0}, {9999, 0}}};
int sleepMvMin = -1, sleepMvMax = -1; // range read during the last sleep: is the sensor seen there?
uint32_t motionEdges = 0; // changes since boot

// someone there. A sensor that says "motion" for 15 min without a break is taken as broken (no power, loose
// OUT: the pull-up alone reads like motion), or it would keep the frame awake until the battery is empty
static uint32_t motionSince = 0;
#define STUCK_MS 900000
static bool present() { return motion == 1 && millis() - motionSince < STUCK_MS; }

static void watchMotion() {
  static uint32_t at = 0;
  if (millis() - at < 100) return;
  at = millis();
  motionMv = analogReadMilliVolts(PIN_MOTION);
  int limit = config["motionMv"] | MOTION_MV;
  int m = motionMv > limit + 100 ? 1 : motionMv < limit - 100 ? 0 : motion; // some hysteresis
  if (m >= 0) { // -1: not known yet, right after the start
    int *seen = seenMv[charging() ? 1 : 0][m];
    seen[0] = min(seen[0], motionMv), seen[1] = max(seen[1], motionMv);
  }
  if (m == motion || m < 0) return;
  if (motion >= 0) motionEdges++;
  motion = m, motionSince = millis();
  Serial.printf("motion: %d (%d mV, %u changes)\n", m, motionMv, motionEdges);
}

// --- power ------------------------------------------------------------------------------
// config.power "saver" (default): while nobody is there, Wi-Fi off and light sleep, a look at the
// motion sensor every 250 ms and a redraw every config.idleMin (60) minutes. Asleep, the apps draw a
// view that doesn't go stale (transit: intervals instead of countdowns) and the footer says so.
// Motion: "MOTION - WAKING UP" at once, then live until AWAKE_MS after the last one. The button
// (KEY3, held ~1 s) and the web UI keep it live for BUTTON_MS.
// On a computer's USB it stays live: power is there and the serial console keeps working.
// ponytail: light sleep, not deep sleep: the sensor's ~2.2 V rest level (see above) can't wake a
// deep-sleeping chip. Wire OUT to a pin without pull-up if the battery log says it's not enough.
#define AWAKE_MS 60000
#define BUTTON_MS 300000

uint32_t awakeUntil = BUTTON_MS; // after boot: time for the control panel
static uint32_t lastUpdate = 0;         // last app tick
bool asleep = false;
const char *awakeWhy = "start"; // who asked last, for /api/status: "why doesn't it sleep?"
uint32_t sleptMs = 0;           // time spent asleep since boot
void stayAwake(uint32_t ms, const char *why) {
  awakeWhy = why;
  if ((int32_t)(millis() + ms - awakeUntil) > 0) awakeUntil = millis() + ms;
}

// a computer sends a USB start-of-frame every millisecond, a charger doesn't
static bool usbHost() {
  uint32_t a = USB_SERIAL_JTAG.fram_num.sof_frame_index;
  delay(3);
  return USB_SERIAL_JTAG.fram_num.sof_frame_index != a;
}

static bool sleepy() {
  static uint32_t checked = 0;
  static bool host = false;
  if (millis() - checked > 5000) {
    checked = millis(), host = usbPowered = usbHost();
#if CONFIG_IDF_TARGET_ESP32C6
    digitalWrite(8, host ? LOW : HIGH); // user LED: lit on a computer's USB only (a charger can't be told from the battery)
#endif
  }
  if (strcmp(config["power"] | "saver", "saver") || (int32_t)(millis() - awakeUntil) < 0) return false;
  return !host;
}

// battery voltage every 15 min into /battery.csv (unix time, mV), the last ~month (GET /api/battery)
static void logBattery() {
  static uint32_t at = 0;
  if (at && millis() - at < 15 * 60000UL) return;
  at = millis() | 1;
  if (time(nullptr) < 1700000000) return; // no clock yet
  File f = LittleFS.open("/battery.csv", "a");
  if (f) f.printf("%ld,%d\n", (long)time(nullptr), batteryMv()), f.close();
  f = LittleFS.open("/battery.csv");
  size_t size = f ? f.size() : 0;
  f.close();
  if (size > 48000) LittleFS.rename("/battery.csv", "/battery.old.csv"); // replaces the old one
}

// asleep until there's motion, the button, or the next redraw is due. Returns with Wi-Fi back
static void checkEmpty(); // below
static void idle() {
  Serial.println("power: sleeping");
  Serial.flush();
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  uint32_t every = (config["idleMin"] | 60) * 60000UL;
  // the ADC's settings live in the RTC peripherals: powered down in light sleep they come back at
  // 0 dB (max ~1 V), the sensor never reads as motion. On USB it worked, the USB keeps them up
  esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
  sleepMvMin = 9999, sleepMvMax = 0;
  uint32_t sleptAt = millis();
  // USB plugged in while asleep: no pin says so and the USB port is off
  // in light sleep. But the charger lifts the battery voltage at once (EE04: 3.99 -> 4.16 V), so watch that.
  // Calibration knob: USB_STEP_MV. ponytail: a nearly full cell rises less and may be missed
  #define USB_STEP_MV 40
  int restMv = batteryMv(true);
  bool plugged = false;
  for (uint32_t n = 1;; n++) {
    esp_sleep_enable_timer_wakeup(250000);
    esp_light_sleep_start();
    analogSetPinAttenuation(PIN_MOTION, ADC_11db); // and set again anyway
    watchMotion();
    sleepMvMin = min(sleepMvMin, motionMv), sleepMvMax = max(sleepMvMax, motionMv);
    if (present()) { stayAwake(AWAKE_MS, "motion"); break; }
    if (digitalRead(PIN_BUTTON) == LOW) { stayAwake(BUTTON_MS, "button"); break; }
    if (n % 8 == 0) { // every 2 s
      int mv = batteryMv(true);
      if (mv - restMv >= USB_STEP_MV) { plugged = true; stayAwake(BUTTON_MS, "usb"); break; }
      if (n % 240 == 0) checkEmpty(); // once a minute
      restMv = min(restMv + 5, mv); // follows slowly: charging lifts the cell by 40 mV in minutes, plugging in within seconds
    }
    if (millis() - lastUpdate >= every) break;
  }
  requestFull(); // after an hour of partials: clean the ghosting off (and flash: motion seen)
  sleptMs += millis() - sleptAt;
  if ((int32_t)(millis() - awakeUntil) < 0) { // someone's there: say so right away, Wi-Fi takes a few s
    asleep = false;
    footerOverride = present() ? L("MOTION - WAKING UP ...", "BEWEGUNG - WACHE AUF ...") : plugged ? L("USB - WAKING UP ...", "USB - WACHE AUF ...") : L("WAKING UP ...", "WACHE AUF ...");
    drawFooter();
    show(true);
    footerOverride = nullptr;
  }
  WiFi.mode(WIFI_STA);
  WiFi.begin(); // the saved network
  for (uint32_t t = millis(); WiFi.status() != WL_CONNECTED && millis() - t < 15000;) delay(50);
  lastUpdate = millis(); // apps without a tick: count the wake-up as the redraw
  WiFi.setSleep(false);
  if (WiFi.status() == WL_CONNECTED) syncClock(3000);
  Serial.printf("power: awake (%s), wifi %s, sensor read %d-%d mV asleep\n", present() ? "motion" : plugged ? "usb" : digitalRead(PIN_BUTTON) == LOW ? "button" : "timer",
                WiFi.status() == WL_CONNECTED ? "ok" : "failed", sleepMvMin, sleepMvMax);
  nextTick = millis(); // redraw now
}

// --- what's wrong, for the footer -------------------------------------------------------
void netResult(bool ok) {
  if (ok) netFailSince = 0;
  else if (!netFailSince) netFailSince = millis() | 1;
}
// one failed request is nothing (they are retried within seconds): only when it lasts
const char *netTrouble() {
  if (WiFi.status() != WL_CONNECTED) return asleep ? L("NO WI-FI", "KEIN WLAN") : L("NO WI-FI - SETUP OPENS IN A MOMENT", "KEIN WLAN - EINRICHTUNG STARTET GLEICH");
  if (netFailSince && (asleep || millis() - netFailSince > 60000)) return L("NO INTERNET", "KEIN INTERNET");
  return nullptr;
}

// Battery empty: say so on the panel (it keeps the picture without power), then deep sleep so the cell isn't
// drained further. Every 10 min the chip boots, looks at the voltage (first thing in setup(), ~0.1 s) and goes
// straight back unless it recovered: the charger lifts it at once. Calibration knobs: EMPTY_MV / RECOVER_MV.
// Serial "empty" / "hot" show the screens and sleep 20 s, to check them without draining or heating a cell.
//
// The same way out for two things that must not go on: the chip too hot (TOO_HOT_C: the board has no sensor
// on the cell, the chip's own temperature is what it knows; the linear charger next to it is the usual heat
// source) and a cell above OVER_MV (a charger that doesn't stop). Asleep the frame adds no heat of its own;
// the charger is hardware, only unplugging stops it, so the screen says that.
#define PORTAL_ROUNDS 3  // setup screens in a row before the frame starts pausing
#define NO_WIFI_MS 30000 // live without Wi-Fi this long: open the setup
#define EMPTY_MV 3350
#define RECOVER_MV 3550
#define TOO_HOT_C 70 // awake with Wi-Fi the chip sits around 45-55
#define COOL_C 55
#define OVER_MV 4320
enum { RUN, EMPTY, HOT, OVER, NOWIFI };
RTC_DATA_ATTR static uint8_t stopped = RUN;
static void sleepStopped(uint32_t s = 600) {
  esp_sleep_enable_timer_wakeup(s * 1000000ULL);
  esp_deep_sleep_start();
}
static void showStop(uint8_t why, uint32_t s) {
  static const char *const say[][2] = {
      {"", ""},
      {"Battery empty", "Plug in a USB-C charger. The frame comes back by itself within ten minutes."},
      {"Too hot", "The frame switched itself off. Unplug the charger and take it out of the sun. It comes back by itself when it has cooled down."},
      {"Battery problem", "The battery voltage is too high. Unplug the charger and do not charge this frame again before someone has looked at the battery."},
      {"No Wi-Fi", "The frame can't reach its Wi-Fi. Is the router on? It tries again every half hour by itself. Each time it then shows a QR code for five minutes: scan it to connect the frame to another Wi-Fi."},
  };
  Serial.printf("stop: %s, deep sleep\n", say[why][0]);
  Serial.flush();
  epd.fillScreen(BBEP_WHITE);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  int mx, my, w = epd._bbep.width;
  matInset(mx, my);
  int x = mx + 24, y = epd._bbep.height / 2 - 70;
  y += lineH(4) * wrap(say[why][0], 4, x, y, w - 2 * x, 2) + 12;
  wrap(say[why][1], 1, x, y, w - 2 * x, 8);
  requestFull();
  show(false);
  while (displayBusy()) displayLoop(), delay(20);
  stopped = why;
  sleepStopped(s);
}
static void showEmpty(uint32_t s) { showStop(EMPTY, s); }
// still the reason to stay off?
static bool stillStopped() {
  int mv = batteryMv(true);
  return stopped == EMPTY ? mv >= 2500 && mv < RECOVER_MV : stopped == HOT ? temperatureRead() > COOL_C : stopped == OVER ? mv > OVER_MV : false;
}
// once a minute; three in a row: not a dip while the Wi-Fi sends, not one odd reading
static void checkEmpty() {
  static int lows = 0, hots = 0, overs = 0;
  int mv = batteryMv(true);
  lows = mv >= 2500 && mv < EMPTY_MV && !usbPowered ? lows + 1 : 0; // < 2.5 V: no battery at all
  hots = temperatureRead() >= TOO_HOT_C ? hots + 1 : 0;
  overs = mv > OVER_MV ? overs + 1 : 0;
  if (hots >= 3) showStop(HOT, 600);
  if (overs >= 3) showStop(OVER, 600);
  if (lows >= 3) showStop(EMPTY, 600);
}

// Everything back to how it came: Wi-Fi, settings, maps. Then the setup screen. Hold the button 10 s,
// serial "factory", or the web UI.
void factoryReset() {
  Serial.println("factory reset");
  wm.resetSettings();
  LittleFS.format();
  Preferences prefs;
  prefs.begin("frame");
  prefs.clear();
  delay(300);
  ESP.restart();
}

// The one button: 3 s = Wi-Fi setup (the footer says so when the Wi-Fi is gone), 10 s = factory reset.
// The footer answers while it is held, so nobody has to count.
static void watchButton() {
  static uint32_t since = 0;
  static int stage = 0;
  if (digitalRead(PIN_BUTTON) == HIGH) {
    if (stage == 1) { // let go between 3 and 10 s: Wi-Fi setup
      Preferences prefs;
      prefs.begin("frame");
      prefs.putBool("portal", true);
      restartPending = true;
    }
    since = 0, stage = 0;
    return;
  }
  if (!since) since = millis() | 1;
  uint32_t held = millis() - since;
  int now = held >= 10000 ? 2 : held >= 3000 ? 1 : 0;
  if (now == stage) return;
  stage = now;
  footerOverride = now == 2 ? "RESETTING EVERYTHING ..." : "LET GO: WI-FI SETUP - HOLD ON: RESET";
  drawFooter();
  show(true);
  if (now == 2) {
    while (displayBusy()) displayLoop(), delay(20);
    factoryReset();
  }
}

// --- main -------------------------------------------------------------------------------

void setup() {
  if (stopped) { // woke from a stop (empty, too hot ...): still so -> back to sleep, the panel says it already
    if (stillStopped()) sleepStopped();
    stopped = RUN;
  }
  // everything over 512 bytes (JSON, pages, long strings) goes to the PSRAM: saving the settings left the internal heap in
  // pieces of 30 kB and every TLS connection failed after it ("SSL - Memory allocation failed", 26.12.2026)
  if (psramFound()) heap_caps_malloc_extmem_enable(512);
  Serial.begin(115200);
  Serial.setTimeout(50);
  while (!Serial && millis() < 3000) delay(10); // give the USB console a chance to catch boot logs
  pinMode(PIN_BUTTON, INPUT_PULLUP);
#if CONFIG_IDF_TARGET_ESP32C6
  pinMode(8, OUTPUT), digitalWrite(8, HIGH); // user LED (3V3 -> LED -> IO8): off. PWR / CAP LEDs are hardwired
#endif
  LittleFS.begin(true); // formats on first boot
  loadConfig();
  displayInit();
  setupWifi();
}

void loop() {
  handleSerial();
  watchMotion();
  if (restartPending) {
    Serial.println("restarting");
    delay(500); // let the portal's HTTP response go out
    ESP.restart();
  }
  if (wm.getConfigPortalActive()) {
    wm.process();
    // joined after all although WiFiManager called it a failure (seen 27.11.2026: on the Wi-Fi, setup screen forever)
    if (!portalAsked && !restartPending && WiFi.status() == WL_CONNECTED) Serial.println("portal: joined, restarting"), restartPending = true;
    // nobody asked for the setup, the saved Wi-Fi just didn't answer (router off, power cut): try it again
    // every 5 min unless someone is setting it up right now
    if (!portalAsked && !restartPending && millis() > 300000 && wm.getWiFiIsSaved() && !WiFi.softAPgetStationNum()) {
      // the frame has no button in its picture frame: the setup opens by itself, so it must also end by itself.
      // PORTAL_ROUNDS x 5 min of setup screen in a row, then half an hour of deep sleep between the rounds:
      // a router that stays off costs days of battery, not hours. Counted in flash, a restart forgets RAM.
      Preferences p;
      p.begin("frame");
      uint8_t rounds = p.getUChar("rounds", 0) + 1;
      p.putUChar("rounds", rounds);
      p.end();
      Serial.printf("portal: trying the saved Wi-Fi again (round %d)\n", rounds);
      if (rounds >= PORTAL_ROUNDS) showStop(NOWIFI, 1800);
      restartPending = true;
    }
    return;
  }
  webLoop();
  displayLoop();
  // No button to ask for the setup (display, USB port, sensor, nothing else): when someone
  // stands in front of a live frame that has had no Wi-Fi for NO_WIFI_MS, it restarts into the setup screen.
  static uint32_t noWifi = 0;
  if (WiFi.status() == WL_CONNECTED || asleep) noWifi = 0;
  else if (!noWifi) noWifi = millis() | 1;
  else if (!restartPending && millis() - noWifi > NO_WIFI_MS) Serial.println("no wi-fi: opening the setup"), restartPending = true;
  watchButton();
  if (appPending) {
    appPending = false;
    startApp();
  }
  if (asleep && !sleepPending && !sleepy()) asleep = false, nextTick = millis(); // live again: redraw now
  if (app && (int32_t)(millis() - nextTick) >= 0 && hoursMask() != shownMask) startApp(); // the hour of another part has come
  if (app && app->tick && (int32_t)(millis() - nextTick) >= 0) nextTick = millis() + runApps(false), lastUpdate = millis();
  if (present()) stayAwake(AWAKE_MS, "motion");
  static uint32_t emptyAt = 0;
  if (millis() - emptyAt > 60000) emptyAt = millis(), checkEmpty();
  if (findD9) { // 0 V / 3.3 V, one second each; D9 is free on this board
    pinMode(8, OUTPUT);
    digitalWrite(8, (millis() / 1000) & 1);
    stayAwake(1000, "find d9");
    if (millis() - findD9 > 600000) findD9 = 0, pinMode(8, INPUT);
  }
  logBattery();
  // nobody there: sleep once the redraw is on the panel
  if ((sleepPending || sleepy()) && !displayBusy() && (int32_t)(nextTick - millis()) > 0) {
    if (!asleep && app && app->tick) { // first the view that may go stale, then sleep
      asleep = true;
      requestFull(); // the asleep view stays for an hour: start it clean
      runApps(false);
      return;
    }
    asleep = true, sleepPending = false;
    idle();
  }
  delay(5);
}

bool motionStuck() { return motion == 1 && !present(); } // web.cpp
