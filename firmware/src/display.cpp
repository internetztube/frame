#include <LittleFS.h>
#include <WiFi.h>
#include <mbedtls/base64.h>
#include <qrcode.h> // ESP-IDF's encoder
#include "Fonts/Courier_Prime_10.h"
#include "Fonts/Courier_Prime_16.h"
#include "Fonts/Courier_Prime_24.h"
#include "Fonts/Courier_Prime_32.h"
#include "Fonts/Courier_Prime_40.h"
#include "frame.h"
#include "splash.h"

#if CONFIG_IDF_TARGET_ESP32C6
// Seengreat ESP32-C6 E-Paper Driver Board Rev 1.4 (schematic V1.4, pin table)
#define EPD_SCK 5
#define EPD_MOSI 4
#define EPD_CS 7
#define EPD_RST 6
#define EPD_DC 3
#define EPD_BUSY 2
#else
// pins from usetrmnl/trmnl-firmware board_config.cpp, "xiao_epaper_display"
#define EPD_SCK 7
#define EPD_MOSI 9
#define EPD_CS 44
#define EPD_RST 38
#define EPD_DC 10
#define EPD_BUSY 4
#endif

BBEPAPER epd(EP75_800x480);
static bool hasImage = false; // partial refresh needs a 1-bit image already in panel RAM
static uint32_t lastFull = 0;
static bool fullPending = true;

void requestFull() { fullPending = true; }

// bb_epaper's partial LUT drives every changed pixel for 2x30 frames (~1.5 s). Fewer frames = faster,
// at the cost of slightly paler black and more ghosting. Calibration knob: config.partialFrames.
// We copy the library's table to RAM, patch the frame counts and point the driver at the copy.
static uint8_t partialInit[512];
static const uint8_t *stockPartial = nullptr;

void displayTune() {
  int frames = constrain(config["partialFrames"] | 15, 3, 30);
  memcpy(partialInit, stockPartial, sizeof(partialInit)); // the table is ~230 bytes, reading past it is harmless
  int patched = 0;
  for (int i = 0; i + 4 < (int)sizeof(partialInit); i++)
    if (partialInit[i] == 30 && partialInit[i + 1] == 1 && partialInit[i + 2] == 30 && partialInit[i + 3] == 1) {
      partialInit[i] = partialInit[i + 2] = frames;
      patched++;
    }
  epd._bbep.pInitPart = partialInit;
  Serial.printf("partial refresh: %d frames per phase (%d LUTs patched)\n", frames, patched);
}

void displayInit() {
  epd.setPanelType(EP75_800x480); // the constructor doesn't set it, refresh() silently fails without
  epd.initIO(EPD_DC, EPD_RST, EPD_BUSY, EPD_CS, EPD_MOSI, EPD_SCK, 8000000);
  epd.allocBuffer();
  stockPartial = epd._bbep.pInitPart;
  displayTune();
}

// The refresh runs in the background (1.7 s partial, 4.1 s full) so the web server stays responsive;
// displayLoop() powers the panel off once it's done.
static bool refreshing = false;
static bool refreshPartial;
static uint32_t refreshStart;

bool displayBusy() { return refreshing; }

void displayLoop() {
  if (!refreshing) return;
  bool busy = epd.isBusy(), stuck = busy && millis() - refreshStart > 20000; // a full one takes ~4 s: panel not answering (cable?)
  if (busy && !stuck) return; // (only if still busy: a slow download keeps us from looking for longer than 20 s)
  refreshing = false;
  if (stuck) { // reset the panel's controller, the next refresh is a full one with its whole init
    Serial.println("panel: still busy after 20 s, resetting it (display cable seated?)");
    digitalWrite(EPD_RST, LOW), delay(10), digitalWrite(EPD_RST, HIGH), delay(10);
    hasImage = false;
  }
  // after a full one: power off (what refresh(..., true) does too). Between partials it stays on,
  // a power cycle per frame costs time; the partial init sends power-on anyway
  if (!refreshPartial) epd.sleep(0);
  Serial.printf("refresh %s took %ums\n", refreshPartial ? "partial" : "full", millis() - refreshStart);
}

static uint32_t frameHash() { // FNV-1a over the framebuffer, ~1 ms
  uint32_t h = 2166136261u;
  const uint8_t *b = (const uint8_t *)epd.getBuffer();
  for (int i = 0; i < FRAME_BYTES; i++) h = (h ^ b[i]) * 16777619u;
  return h;
}
static uint32_t lastHash = 0;

// passepartout: config.matW / matH = its window in mm (0: none), tuned by eye on the wall (141 x 91
// for a 139 x 89 cut). The apps draw inside matInset() (window minus 2 mm a side), around it just their
// paper. 7.5" panel: 163.2 x 97.92 mm for 800 x 480 px = 0.204 mm per px.
// Mirrored in ui/src/web/orientation.ts (the map is rendered into the same rectangle)
void matInset(int &x, int &y) {
  float a = config["matW"] | 0.0f, b = config["matH"] | 0.0f;
  if (a < 20 || b < 20) a = 141, b = 91; // unset (the web UI saves 0 for an empty field): the default mat, every frame has it
  int sw = epd._bbep.width, sh = epd._bbep.height;
  int lng = lroundf((max(a, b) - 4) / 0.204f), shrt = lroundf((min(a, b) - 4) / 0.204f);
  x = max(0, (sw - (sw >= sh ? lng : shrt)) / 2), y = max(0, (sh - (sw >= sh ? shrt : lng)) / 2);
}

void show(bool partial) {
  // e-ink: every refresh flickers a bit and wears the panel. Same picture as on screen: don't touch it.
  uint32_t h = frameHash();
  bool fullDue = fullPending || millis() - lastFull >= (config["fullEvery"] | 10) * 60000UL;
  if (partial && hasImage && !fullDue && h == lastHash) return;
  lastHash = h;
  while (refreshing && epd.isBusy() && millis() - refreshStart < 20000) delay(2); // previous one still running
  displayLoop();
  // full refresh against ghosting: on request (app switch) and every config.fullEvery minutes
  uint32_t every = (config["fullEvery"] | 10) * 60000UL;
  partial = partial && hasImage && !fullPending && millis() - lastFull < every;
  if (!partial) lastFull = millis(), fullPending = false;
  // UC8179 partial: new image to plane 0 only, the panel diffs against what it shows
  epd.writePlane(partial ? PLANE_0 : PLANE_BOTH);
  epd.refresh(partial ? REFRESH_PARTIAL : REFRESH_FULL, false);
  hasImage = true;
  refreshing = true;
  refreshPartial = partial;
  refreshStart = millis();
  dumpFrame();
}

// serial "panel": one full refresh, timed. ~4 s = fine; a few ms or 20 s = the panel doesn't answer (cable, S1/S2)
// Gluing aid (serial "mat"): where the passepartout goes. The solid line is the edge of what the apps draw
// (window minus 2 mm a side), the dotted one 1 mm further out is the cut of a mat that is 2 mm smaller than
// the window setting (139 x 89 for 141 x 91). Glue so the solid line shows with the same gap all around.
// The picture stays on the panel without power.
void matGuide() {
  int mx, my, w = epd._bbep.width, h = epd._bbep.height;
  matInset(mx, my);
  epd.fillScreen(BBEP_WHITE);
  for (int i = 0; i < 2; i++) epd.drawRect(mx + i, my + i, w - 2 * (mx + i), h - 2 * (my + i), BBEP_BLACK);
  const int o = 5; // 1 mm
  for (int x = mx - o; x < w - mx + o; x += 4) epd.drawPixel(x, my - o, BBEP_BLACK), epd.drawPixel(x, h - my + o - 1, BBEP_BLACK);
  for (int y = my - o; y < h - my + o; y += 4) epd.drawPixel(mx - o, y, BBEP_BLACK), epd.drawPixel(w - mx + o - 1, y, BBEP_BLACK);
  epd.drawLine(w / 2 - 20, h / 2, w / 2 + 20, h / 2, BBEP_BLACK); // centre, and the middle of every side
  epd.drawLine(w / 2, h / 2 - 20, w / 2, h / 2 + 20, BBEP_BLACK);
  epd.drawLine(w / 2, my, w / 2, my + 14, BBEP_BLACK), epd.drawLine(w / 2, h - my - 15, w / 2, h - my - 1, BBEP_BLACK);
  epd.drawLine(mx, h / 2, mx + 14, h / 2, BBEP_BLACK), epd.drawLine(w - mx - 15, h / 2, w - mx - 1, h / 2, BBEP_BLACK);
  epd.setFont(FONT_8x8);
  epd.setTextColor(BBEP_BLACK, BBEP_WHITE);
  const char *t = "PASSEPARTOUT: SAME GAP ALL AROUND";
  epd.setCursor(w / 2 - (int)strlen(t) * 4, h / 2 + 34);
  epd.print(t);
  requestFull();
  show(false);
}

void panelTest() {
  uint32_t t = millis();
  epd.writePlane(PLANE_BOTH);
  epd.refresh(REFRESH_FULL, false);
  int level = digitalRead(EPD_BUSY);
  while (epd.isBusy() && millis() - t < 20000) delay(2);
  Serial.printf("panel: full refresh took %u ms, BUSY pin right after start %d, now %d\n", millis() - t, level, digitalRead(EPD_BUSY));
}

void dumpFrame() {
  if (!Serial) return; // no host listening: skip, writes would stall
  uint8_t out[404];
  size_t n;
  const uint8_t *buf = (const uint8_t *)epd.getBuffer();
  // portrait: bb_epaper draws into a 480 px wide buffer and only rotates while sending it to the panel
  Serial.printf("FRAME:%s", epd._bbep.width == W ? "" : "P");
  for (int i = 0; i < FRAME_BYTES; i += 300) {
    mbedtls_base64_encode(out, sizeof(out), &n, buf + i, min(300, FRAME_BYTES - i));
    Serial.write(out, n);
  }
  Serial.println();
}

// sets the biggest font whose rendering of s fits maxW, returns the width.
// bb_epaper's "point sizes" render much bigger than the name says, so measure instead of guessing
int fitFont(const String &s, int maxW, std::initializer_list<const void *> fonts) {
  BB_RECT r;
  for (const void *f : fonts) {
    epd.setFont(f);
    epd.getStringBox(s, &r);
    if (r.w <= maxW) return r.w;
  }
  return r.w; // nothing fits: smallest one
}

// one of the pre-rendered cards (ui/src/splash.ts) with its runtime slots filled.
// Portrait (480 px wide rows, see setRotation): the _P bitmap, same slots relative to its card
static int cardX, cardY;
void showCard(const uint8_t *land, const uint8_t *port, const String &qr, const String &sub, const String &main) {
  bool portrait = epd._bbep.width != W;
  uint8_t *out = (uint8_t *)epd.getBuffer(), *end = out + FRAME_BYTES; // (count, byte) runs, see rle() in splash.ts
  for (const uint8_t *in = portrait ? port : land; out < end; in += 2) memset(out, in[1], min<int>(in[0], end - out)), out += in[0];
  cardX = portrait ? CARD_P_X : CARD_X, cardY = portrait ? CARD_P_Y : CARD_Y;
  esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
  cfg.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
  cfg.display_func = [](esp_qrcode_handle_t q) {
    int n = esp_qrcode_get_size(q), m = min(7, SLOT_QR_SIZE / n);
    int ox = cardX + SLOT_QR_DX + (SLOT_QR_SIZE - n * m) / 2, oy = cardY + SLOT_QR_DY + (SLOT_QR_SIZE - n * m) / 2;
    for (int y = 0; y < n; y++)
      for (int x = 0; x < n; x++)
        if (esp_qrcode_get_module(q, x, y)) epd.fillRect(ox + x * m, oy + y * m, m, m, BBEP_BLACK);
  };
  esp_qrcode_generate(&cfg, qr.c_str());
  epd.setTextColor(BBEP_BLACK, BBEP_WHITE);
  int w = fitFont(sub, SLOT_SUB_MAX_W, {Courier_Prime_16, Courier_Prime_10});
  epd.setCursor(cardX + SLOT_SUB_CENTER - w / 2, cardY + SLOT_SUB_DY);
  epd.print(sub.c_str());
  fitFont(main, SLOT_MAIN_MAX_W, {Courier_Prime_40, Courier_Prime_32, Courier_Prime_24, Courier_Prime_16});
  epd.setCursor(cardX + SLOT_MAIN_DX, cardY + SLOT_MAIN_DY);
  epd.print(main.c_str());
  show(false);
}

// small print, bottom right: where the settings are
// battery, as TRMNL's "xiao_epaper_display" row: ADC on GPIO1 behind a 1:2 divider, switched on by GPIO6.
// Read once a minute: the number shouldn't wobble from refresh to refresh
// Seengreat C6: GPIO0 behind 1M/1M, always on (BATT_EN -1)
#if CONFIG_IDF_TARGET_ESP32C6
#define BATT_PIN 0
#define BATT_EN -1
#else
#define BATT_PIN 1
#define BATT_EN 6
#endif

int batteryMv(bool fresh) {
  static int mv = 0;
  static uint32_t at = 0;
  if (!fresh && at && millis() - at < 60000) return mv;
  if (BATT_EN >= 0) pinMode(BATT_EN, OUTPUT), digitalWrite(BATT_EN, HIGH), delay(10);
  analogRead(BATT_PIN); // sets the ADC up for analogReadMilliVolts()
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) sum += analogReadMilliVolts(BATT_PIN);
  if (BATT_EN >= 0) digitalWrite(BATT_EN, LOW);
  mv = sum / 8 * 2;
  at = millis() | 1;
  return mv;
}

// Li-ion under light load. ponytail: rough curve, a fuel gauge would need coulomb counting.
// A charged cell rests at ~4.15 V, not 4.2: that is "100", or a full battery reads 97.
static int pctOf(int mv) {
  static const int16_t curve[][2] = {{3300, 0}, {3500, 5}, {3600, 15}, {3700, 30}, {3800, 50}, {3900, 65}, {4000, 80}, {4100, 93}, {4150, 100}};
  if (mv <= curve[0][0]) return 0;
  for (int i = 1; i < 9; i++)
    if (mv < curve[i][0]) return curve[i - 1][1] + (mv - curve[i - 1][0]) * (curve[i][1] - curve[i - 1][1]) / (curve[i][0] - curve[i - 1][0]);
  return 100;
}

// What the owner reads, like a phone: it only climbs while charging and only sinks on battery, so it never
// wobbles. The charger lifts the voltage (CHARGE_LIFT_MV, a calibration knob) until the cell is full (FULL_MV).
#define CHARGE_LIFT_MV 120
#define FULL_MV 4180
bool charging();
int batteryPct() {
  static int shown = -1;
  int mv = batteryMv();
  if (mv < 2500) return shown = -1; // no battery
  bool chg = charging();
  int raw = chg ? (mv >= FULL_MV ? 100 : min(99, pctOf(mv - CHARGE_LIFT_MV))) : pctOf(mv);
  // against the direction only when it is far off (a charger nobody noticed, a cell swapped)
  if (shown < 0 || (chg ? raw > shown : raw < shown) || abs(raw - shown) >= 10) shown = raw;
  return shown;
}

// battery icon + "87%" in FONT_8x8 at the text position x/y, returns the width (0: no battery)
// Charging: no pin tells us (the charger only drives its own LEDs), so: a computer on the USB, or the voltage
// jumped up since the last reading (1 A into the cell lifts it at once) and hasn't dropped back since.
// ponytail: heuristic, a slow charger (R5 swapped for less current) may need a lower step than 25 mV
bool usbPowered = false; // main.cpp: a host sends USB frames
bool charging() {
  static int last = 0;
  static bool up = false;
  int mv = batteryMv();
  if (last && mv - last >= 25) up = true;
  if (last && last - mv >= 25) up = false;
  last = mv;
  return up || usbPowered || mv >= 4180; // 4.18 V and more only happens on the charger: the bolt stays when full
}

int drawBattery(int x, int y, bool draw, int ink) {
  int p = batteryPct();
  if (p < 0) return 0;
  String s = String(p) + "%";
  bool bolt = charging();
  if (draw) {
    epd.drawRect(x, y - 1, 17, 10, ink);
    epd.fillRect(x + 17, y + 2, 2, 4, ink);
    epd.fillRect(x + 2, y + 1, (13 * p + 50) / 100, 6, ink);
    if (bolt) { // 5 x 9 px, right of the battery
      static const uint8_t rows[] = {0b00010, 0b00110, 0b01100, 0b11000, 0b11111, 0b00011, 0b00110, 0b01100, 0b01000};
      for (int r = 0; r < 9; r++)
        for (int c = 0; c < 5; c++)
          if (rows[r] >> (4 - c) & 1) epd.drawPixel(x + 23 + c, y - 1 + r, ink);
    }
    epd.setFont(FONT_8x8);
    epd.setCursor(x + (bolt ? 32 : 24), y);
    epd.print(s.c_str());
  }
  return (bolt ? 32 : 24) + s.length() * 8;
}

// what the frame is doing: asleep (data of when, next update) or live, and the control panel's address
const char *footerOverride = nullptr;
String footerNote(bool brief) {
  if (footerOverride) return footerOverride;
  // what the owner has to know comes first: the battery, then the network (it has to
  // say what's wrong by itself). Battery under 15 % and not charging: ask for the charger
  int pct = batteryPct();
  bool low = pct >= 0 && pct <= 15 && !charging();
  const char *net = netTrouble();
  if (asleep) {
    time_t now = time(nullptr), next = now + (config["idleMin"] | 60) * 60;
    struct tm a, b;
    localtime_r(&now, &a), localtime_r(&next, &b);
    char s[64];
    const char *tail = low ? "LOW BATTERY" : net ? net : "motion wakes it"; // short: the line has to fit the portrait window
    if (now < 1700000000) snprintf(s, sizeof(s), brief ? "ASLEEP" : "ASLEEP, %s", tail); // no clock yet: no made-up time
    else if (brief) snprintf(s, sizeof(s), "ASLEEP %02d:%02d", a.tm_hour, a.tm_min);
    else snprintf(s, sizeof(s), "ASLEEP  %02d:%02d, next %02d:%02d, %s", a.tm_hour, a.tm_min, b.tm_hour, b.tm_min, tail);
    return s;
  }
  if (low) return "LOW BATTERY, PLEASE CHARGE";
  if (net) return net;
  String ip = WiFi.localIP().toString();
  if (strcmp(config["power"] | "saver", "saver")) return ip;
  // why it is live, so "it never sleeps" can be read off the panel: LIVE USB / WEB / MOTION / BUTTON / DEBUG
  extern const char *awakeWhy; // main.cpp
  String why = usbPowered ? "usb" : awakeWhy;
  why = why.substring(0, why.indexOf(why.indexOf(':') >= 0 ? ':' : ' ') >= 0 ? why.indexOf(why.indexOf(':') >= 0 ? ':' : ' ') : why.length());
  why.toUpperCase();
  return "LIVE " + why + "  " + ip;
}

int footerW() {
  int b = drawBattery(0, 0, false);
  return footerNote().length() * 8 + (b ? b + 16 : 0);
}

void drawFooter() {
  static int lastW = 0; // clear what a longer note left behind
  String s = footerNote();
  epd.setFont(FONT_8x8); // the library's tiny pixel font: real small print
  int mx, my;
  matInset(mx, my);
  int w = footerW(), x = epd._bbep.width - mx - w - 14, y = epd._bbep.height - my - 24; // in the current rotation
  int clear = max(w, lastW);
  lastW = w;
  epd.fillRect(epd._bbep.width - mx - clear - 19, y - 5, clear + 10, 18, BBEP_WHITE);
  epd.setTextColor(BBEP_BLACK, BBEP_WHITE);
  drawBattery(x, y);
  epd.setCursor(x + w - s.length() * 8, y);
  epd.print(s.c_str());
}

bool loadBackground(const char *app) {
  File f = LittleFS.open(String("/bg/") + app + ".bin");
  if (!f || f.size() != FRAME_BYTES) return false;
  f.read((uint8_t *)epd.getBuffer(), FRAME_BYTES);
  return true;
}
