#include <LittleFS.h>
#include <WiFi.h>
#include <mbedtls/base64.h>
#include <qrcode.h> // ESP-IDF's encoder
#include "Fonts/Courier_Prime_10.h"
#include "Fonts/Courier_Prime_16.h"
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
#define PART_PAD 6 // px between a column's content and the line to the next one ("the time more to the right")
static int part = 0, fullW = 0;
static bool composing = false; // all parts drew, the screen is put together
static bool partClip = false; // the part is a screen of its own (the map): no passepartout in it // an app draws its part of the screen; fullW: the screen's real width meanwhile
void matInset(int &x, int &y) {
  float a = config["matW"] | 0.0f, b = config["matH"] | 0.0f;
  if (a < 20 || b < 20) a = 141, b = 91; // unset (the web UI saves 0 for an empty field): the default mat, every frame has it
  if (part && partClip) {
    x = y = 0;
    return;
  }
  int sw = fullW ? fullW : epd._bbep.width, sh = epd._bbep.height;
  int lng = lroundf((max(a, b) - 4) / 0.204f), shrt = lroundf((min(a, b) - 4) / 0.204f);
  x = max(0, (sw - (sw >= sh ? lng : shrt)) / 2), y = max(0, (sh - (sw >= sh ? shrt : lng)) / 2);
  if (fullW && epd._bbep.width != fullW) x = cardLook() ? CARD_GAP / 2 : PART_PAD; // in a column: a little air to the line between two
}

// --- several apps on one screen ---------------------------------------------------------------
// No app knows about the others. Each draws at the top left of a screen that is as wide as its columns
// (epd._bbep.width is set to that; bb_epaper derives its row length from it) and ends after its share of the height
// (reserveH() is the rest). Its show() and drawFooter() only note that it drew; its picture is copied to where it
// belongs in `kept`. After the last one the whole of `kept` goes on the panel with one footer. Works because every app
// lays itself out from matInset() and the width down to "footer minus reserveH()". An app that didn't redraw keeps
// its old picture.
int partNarrow = 0, partSplit = 0, partStepW = 0, partStepY = 0;
static int gave = 0, gaveY = 0; // what partTrim() left free last time and from which y of the picture: the first part of the row grows into it, as an L
static int partX = 0, partW = 0, partY = 0, partH = 0, partTopY = 0, fullH = 0;
static bool partL = false, partR = false, partShown = false, partPartial = true, anyShown = false, allPartial = true;
static uint8_t kept[FRAME_BYTES];
static int partTop() {
  int mx, my;
  matInset(mx, my);
  return my;
}
static int mastH() { return paperLook() ? cap(3) + 22 : 0; }
static int partRoom() { return epd._bbep.height - 2 * partTop() - FOOTER_H - mastH(); }
// the paper look's head: the day big, the date at the right, a thick rule
static void drawMast() {
  struct tm t;
  if (!paperLook() || !getLocalTime(&t, 0)) return;
  static const char *const DAY[][7] = {{"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"}, {"Sonntag", "Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag"}};
  static const char *const MON[][12] = {{"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"},
      {"J\xC3\xA4nner", "Februar", "M\xC3\xA4rz", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember"}};
  int mx, my;
  matInset(mx, my);
  const int de = *L("", "d") ? 1 : 0, w = epd._bbep.width;
  char date[32];
  snprintf(date, sizeof(date), de ? "%d. %s" : "%d %s", t.tm_mday, MON[de][t.tm_mon]);
  text(DAY[de][t.tm_wday], 3, mx, my + 2, w - 2 * mx);
  text(date, 1, w - mx - textW(date, 1), my + 2 + cap(3) - cap(1), w);
  epd.fillRect(mx, my + cap(3) + 10, w - 2 * mx, 3, ink);
}
int reserveH() { return part && !partClip ? partRoom() - partH + (cardLook() ? CARD_GAP + CARD_PAD - 8 - BAND : 0) : 0; } // cards: room for the frame and the gap below
static struct { int x0, x1, y0, y1, need, step, sy; } beside; // the card at the left of the row being drawn
static int rowEnd = 0; // cards: where the next row starts when the one above ended early
static void partKeep() {
  if (!part) return;
  const int top = partTopY, sp = (partW + 7) / 8, dp = fullW / 8, sy = partClip ? -top : 0; // the map's own screen starts at 0
  const uint8_t *src = (const uint8_t *)epd.getBuffer();
  auto get = [&](int x, int y) { return (src[(y + sy) * sp + (x >> 3)] & (0x80 >> (x & 7))) != 0; };
  auto put = [&](int x, int y, bool white) {
    if (x < 0 || y < 0 || x >= fullW || y >= fullH) return; // never outside the picture
    uint8_t *d = kept + y * dp + (x >> 3), m = 0x80 >> (x & 7);
    *d = white ? *d | m : *d & ~m;
  };
  // a card with another one under it clears its whole cell, but below its own end not what a neighbour reaches into (the L-shaped card)
  const int rows = cardLook() && partHug && layUsed > top && !partClip ? min(partH, layUsed - top) : partH;
  for (int y = top; partShown && y < top + partH; y++) {
    for (int x = y < top + rows ? 0 : min(gave, partW); x < partW; x++) // below its card: not the strip the L-shaped neighbour reaches into
      if (!partStepW || x < partW - partStepW || y >= partStepY) put(partX + x, y + partY, get(x, y)); // an L: its upper right belongs to the neighbour
    if (partClip) continue;
    // bars and rules go on to the panel's edge, under the passepartout; a line between two columns
    for (int x = 0; partL && x < partX; x++) put(x, y + partY, get(0, y));
    for (int x = partX + partW; partR && x < fullW; x++) put(x, y + partY, get(partW - 1, y));
    if (!partL && !paperLook() && !cardLook()) put(partX, y + partY, !get(1, y)); // black on white, white through a bar
  }
  if (partShown && cardLook() && !partClip) { // the card: a round frame, two pixels, from the part's top to where its content ended
    int mx, my;
    matInset(mx, my); // still the part's own screen
    const int x0 = partX + mx, x1 = partX + partW - mx - 1, y0 = partY + top, full = partY + top + partH - CARD_GAP, r = 9;
    const int need = layUsed > top + 40 ? min(partY + layUsed - CARD_GAP, full) : full; // where its content ends
    int y1 = partHug ? need : full;
    // step > 0: an L, the frame is narrower by `step` px above the y `sy`
    auto frame = [&](int x0, int x1, int y0, int y1, int step = 0, int sy = 0) {
      for (int k = 0; k < 2; k++) {
        const int a = x0 + k, b = x1 - k, c = y0 + k, d = y1 - k, q = r - k, e = b - step, f = sy + k; // e: the right edge of the head, f: the step
        auto arc = [&](int cx, int cy, int sx, int syy, int q) {
          for (int i = 0; i <= q; i++) {
            const int j = (int)lroundf(sqrtf((float)(q * q - i * i)));
            put(cx + sx * i, cy + syy * j, false), put(cx + sx * j, cy + syy * i, false);
          }
        };
        for (int x = a + q; x <= (step ? e : b) - q; x++) put(x, c, false);
        for (int x = a + q; x <= b - q; x++) put(x, d, false);
        for (int y = c + q; y <= d - q; y++) put(a, y, false);
        arc(a + q, c + q, -1, -1, q), arc(a + q, d - q, -1, 1, q), arc(b - q, d - q, 1, 1, q);
        if (!step) {
          for (int y = c + q; y <= d - q; y++) put(b, y, false);
          arc(b - q, c + q, 1, -1, q);
          continue;
        }
        const int in = r + k; // the inner corner is a curve too ("keine Ecke"): around a point in the notch, so the inner line has the bigger radius
        arc(e - q, c + q, 1, -1, q);
        for (int y = c + q; y <= f - in; y++) put(e, y, false);
        arc(e + in, f - in, -1, 1, in);
        for (int x = e + in; x <= b - q; x++) put(x, f, false);
        arc(b - q, f + q, 1, -1, q);
        for (int y = f + q; y <= d - q; y++) put(b, y, false);
      }
    };
    // Two cards side by side end on one line ("nicht eines weiter nach unten als das andere"): the right one says so
    // (partLevel), both end where the longer content ends, the left one's frame is drawn again and the row below moves up
    if (partLevel && beside.x1 > 0 && beside.x1 < x0) {
      y1 = min(max(need, beside.need), max(full, beside.y1));
      if (beside.y1 > y1) {
        for (int y = y1 - r; y <= beside.y1; y++)
          for (int x = beside.x0; x <= beside.x1; x++)
            if (y > y1 || x < beside.x0 + 2 || x > beside.x1 - 2) put(x, y, true);
        frame(beside.x0, beside.x1, beside.y0, y1, beside.step, beside.sy);
      }
      rowEnd = y1 + CARD_GAP;
    }
    else if (!partL && !partHug && rowEnd) { // a third card in that row (landscape): it ends on the same line, unless it holds more
      y1 = min(full, max(need, rowEnd - CARD_GAP));
      rowEnd = max(rowEnd, y1 + CARD_GAP);
    }
    if (partL && !partR) beside = {x0, x1, y0, y1, need, partStepW, partY + partStepY};
    else if (partL) beside = {0, 0, 0, 0, 0};
    if (partSplit > 0 && partX + partSplit > x0 + 30 && partX + partSplit < x1 - 30) frame(x0, partX + partSplit - CARD_GAP / 2 - 1, y0, y1), frame(partX + partSplit + CARD_GAP / 2, x1, y0, y1);
    else frame(x0, x1, y0, y1, partStepW, partY + partStepY);
  }
  partSplit = 0;
  if (partShown) anyShown = true, allPartial &= partPartial;
  epd._bbep.width = fullW, epd._bbep.height = fullH;
  part = fullW = 0;
}
// what the part right of the first one gave up last time: the first one takes it ("verbreitere das Wetterfenster nach rechts")
#define ROWS 5 // as many as there are parts
static int freedW[ROWS], freedY[ROWS]; // what a part gave up of its columns (partShrink()), by the row it is in
static int &freedAt(int y) { // that row's entry (a free one if it has none)
  int k = 0;
  for (int i = ROWS - 1; i >= 0; i--)
    if (freedW[i] && freedY[i] == y) return freedW[i];
    else if (!freedW[i]) k = i;
  return freedY[k] = y, freedW[k];
}

void partReset() { memset(kept, 0xFF, sizeof(kept)), beside = {0, 0, 0, 0, 0}, rowEnd = 0, memset(freedW, 0, sizeof(freedW)), gave = 0; } // a new layout: no card of the old one left
// The app that draws next gets `pct` % of the height, `fromPct` % down from the top, and `span` of the `cols` columns
// from column `col`. clip: the map, which gets width and height of its area as its screen. pct 0: all have drawn,
// put them on the panel
void partTrim(int w) {
  if (!part || partClip || w < 60 || w >= partW) return;
  gave = partW - w, gaveY = partY;
  partX += partW - w, partW = w, partL = false; // at the right ("beide Kursfenster nach rechts")
  epd._bbep.width = partW;
}

void partShrink(int w) {
  if (!part || partClip || w < 60 || w >= partW) return;
  freedAt(partY) = partW - w;
  partX += partW - w, partW = w, partL = false;
  epd._bbep.width = partW;
}

void partBegin(int fromPct, int pct, int col, int span, int cols, bool clip) {
  partKeep();
  if (!pct) {
    if (anyShown) composing = true, memcpy(epd.getBuffer(), kept, FRAME_BYTES), drawMast(), drawFooter(), show(allPartial), composing = false;
    anyShown = false, allPartial = true;
    return;
  }
  int mx, my;
  matInset(mx, my);
  const int room = partRoom(), w = epd._bbep.width, x0 = max(0, mx - PART_PAD), colW = (w - 2 * x0) / cols;
  const int prevY = partY, prevX = partX, prevW = partW;
  const bool prevL = partL, prevR = partR;
  partY = room * fromPct / 100, partH = fromPct + pct >= 100 ? room - partY : room * (fromPct + pct) / 100 - partY;
  partY += mastH();
  if (partAfter && prevY + partAfter - my < partY) partH += partY - (prevY + partAfter - my), partY = prevY + partAfter - my; // closes the gap below a part that didn't need its height
  if (col == 0 && !partAfter) beside = {0, 0, 0, 0, 0}; // a new row (the part before is in place by now): no card of the old row beside it
  if (rowEnd && !partAfter && col == 0 && rowEnd - my < partY) partH += partY - (rowEnd - my), partY = rowEnd - my;
  { // the other parts of a row start where its first one does, also when that moved up
    static int rowAt = -1, rowY = 0, rowH = 0;
    const int at = room * fromPct / 100;
    if (col == 0 && !partAfter) rowAt = at, rowY = partY, rowH = partH;
    else if (!partAfter && at == rowAt) partY = rowY, partH = rowH;
  }
  if (col == 0) rowEnd = 0; // used; kept for the other cards of the same row
  partL = col == 0, partR = col + span >= cols;
  partX = partL && partR ? 0 : x0 + col * colW, partW = partL && partR ? w : span * colW;
  if (partAfter && prevW > 0 && !clip) partX = prevX, partW = prevW, partL = prevL, partR = prevR; // under a part: as wide as that one, also when it shrank ("immer so breit wie das Fenster mit den Öffis")
  partStepW = partStepY = 0;
  if (col > 0 && !partAfter) freedAt(partY) = 0; // it says so again when it draws
  else if (col > 0) gave = 0; // the part under it too
  else if (col == 0 && !clip && !(partL && partR) && !partAfter) {
    partW += freedAt(partY); // of its own row only: two rows may each have a part that shrinks
    if (gave > 0 && cardLook() && gaveY + my - partY > 40) partW += gave, partStepW = gave, partStepY = gaveY + my - partY; // an L: wider below the neighbour
  }
  if (partNarrow > 0 && !clip && !(partL && partR)) { // at the right of its columns, the rest stays free ("das gesamte Fenster nach rechts schieben")
    const int cut = partW * min(partNarrow, 60) / 100;
    partX += cut, partW -= cut, partL = false;
  }
  partTopY = my, fullH = epd._bbep.height;
  if (clip) { // the map: a screen of its own, as wide as the other parts' content (2 mm inside the passepartout's window:
    // right at its edge the passepartout cut the map off), whole bytes
    const int edge = (mx + 7) & ~7;
    const int l = partL ? edge : (x0 + col * colW + 8) & ~7, r = partR ? w - edge : (x0 + (col + span) * colW) & ~7;
    partX = l, partW = r - l;
  }
  part = 1, fullW = w, partShown = false, partClip = clip;
  epd._bbep.width = partW;
  if (clip) epd._bbep.height = partH;
}

void show(bool partial) {
  if (part) {
    partShown = true, partPartial = partial;
    return;
  }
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
  int w = fitFont(sub, SLOT_SUB_MAX_W, {SANS[1], SANS[0], SANS[6]});
  epd.setCursor(cardX + SLOT_SUB_CENTER - w / 2, cardY + SLOT_SUB_DY);
  epd.print(sub.c_str());
  fitFont(main, SLOT_MAIN_MAX_W, {SANS[5], SANS[4], SANS[3], SANS[2], SANS[1], SANS[0]});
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
#define DONE_MV 4080 // on the cable, at least this and flat for 10 min: charged
bool charging();
int batteryPct() {
  static int shown = -1;
  int mv = batteryMv();
  if (mv < 2500) return shown = -1; // no battery
  bool chg = charging();
  // Full: the charger reached FULL_MV, or it is on the cable, high and not climbing any more. The charger switches
  // off then and the cell relaxes to ~4.13 V: without this a full battery on the cable read 81 % for good
  static bool full = false;
  static int ref = 0;
  static uint32_t refAt = 0;
  if (!chg || mv < DONE_MV - 30) full = false, ref = 0;
  else if (mv >= FULL_MV) full = true;
  else if (!ref || mv > ref + 10) ref = mv, refAt = millis(); // still climbing
  else if (mv >= DONE_MV && millis() - refAt > 10 * 60000UL) full = true;
  int raw = chg ? (full ? 100 : min(99, pctOf(mv - CHARGE_LIFT_MV))) : pctOf(mv);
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

static int batteryIcon(int x, int y, int p, bool draw, int ink) { // returns the width, the gap to the text included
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
  }
  return bolt ? 32 : 24;
}

int drawBattery(int x, int y, bool draw, int ink) {
  int p = batteryPct();
  if (p < 0) return 0;
  String s = String(p) + "%";
  int w = batteryIcon(x, y, p, draw, ink);
  if (draw) {
    epd.setFont(FONT_8x8);
    epd.setCursor(x + w, y);
    epd.print(s.c_str());
  }
  return w + s.length() * 8;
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
    const char *tail = low ? L("LOW BATTERY", "AKKU SCHWACH") : net ? net : L("motion wakes it", "Bewegung weckt"); // short: the line has to fit the portrait window
    if (now < 1700000000) snprintf(s, sizeof(s), brief ? L("ASLEEP", "SCHLÄFT") : L("ASLEEP, %s", "SCHLÄFT, %s"), tail); // no clock yet: no made-up time
    else if (brief) snprintf(s, sizeof(s), L("ASLEEP %02d:%02d", "SCHLÄFT %02d:%02d"), a.tm_hour, a.tm_min);
    else snprintf(s, sizeof(s), L("ASLEEP  %02d:%02d, next %02d:%02d, %s", "SCHLÄFT  %02d:%02d, weiter %02d:%02d, %s"), a.tm_hour, a.tm_min, b.tm_hour, b.tm_min, tail);
    return s;
  }
  if (low) return L("LOW BATTERY, PLEASE CHARGE", "AKKU SCHWACH, BITTE LADEN");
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

static void smallPrint() { // over a map: battery and note, bottom right
  static int lastW = 0; // clear what a longer note left behind
  String s = footerNote();
  epd.setFont(FONT_8x8); // the library's tiny pixel font: real small print
  int mx, my;
  matInset(mx, my);
  int w = footerW(), x = epd._bbep.width - mx - w - 4, y = epd._bbep.height - my - 14; // in the current rotation
  int clear = max(w, lastW);
  lastW = w;
  epd.fillRect(epd._bbep.width - mx - clear - 9, y - 5, clear + 10, 18, BBEP_WHITE);
  epd.setTextColor(BBEP_BLACK, BBEP_WHITE);
  drawBattery(x, y);
  epd.setCursor(x + w - s.length() * 8, y);
  epd.print(s.c_str());
}

// a line over the whole width, below it: battery left, the control panel's address in the middle, the rest right
char footNote[64] = "";

void drawFooter() {
  if (part) return;
  if (config["app"] == "flights" && !composing) return smallPrint(); // the map alone: no footer bar over it
  int mx, my;
  matInset(mx, my);
  const int w = epd._bbep.width, h = epd._bbep.height, top = h - my - FOOTER_H, left = mx + 4, right = w - mx - 4;
  const int f = 6, y = top + 9, p = batteryPct(); // 6: the smallest font
  epd.fillRect(0, top, w, h - top, paper);
  epd.fillRect(0, top, w, 2, ink);
  if (p >= 0) {
    int x = left + batteryIcon(left, y + cap(f) / 2 - 4, p, true, ink);
    text((String(p) + "%").c_str(), f, x, y, right - x);
  }
  String note = footerNote(), ip = WiFi.localIP().toString();
  struct tm now;
  if (*footNote) text(footNote, f, (w - textW(footNote, f)) / 2, y, w); // config.weather.foot: the next holiday and summit in the middle, instead of the time (the weather card has it)
  else if ((config["clock"] | false) && !asleep && getLocalTime(&now, 0)) { // config.clock: the time in the middle (not asleep: it would stand still), the address stays with the state
    char hm[6];
    strftime(hm, sizeof(hm), "%H:%M", &now);
    tabular(hm, 0, (w + textW("00:00", 0)) / 2, y - 2);
  } else if (note.endsWith(ip)) {
    text(ip.c_str(), f, (w - textW(ip.c_str(), f)) / 2, y, w);
    note = note.substring(0, note.length() - ip.length());
    note.trim();
  }
  text(note.c_str(), f, right - textW(note.c_str(), f), y, w);
}

bool loadBackground(const char *app) {
  File f = LittleFS.open(String("/bg/") + app + ".bin");
  if (!f || f.size() != FRAME_BYTES) return false;
  f.read((uint8_t *)epd.getBuffer(), FRAME_BYTES);
  return true;
}
