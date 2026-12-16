// Wiener Linien departure board: next departures for chosen stations, service notices for chosen lines.
// Open data (CC BY 4.0), no key: wienerlinien.at/ogd_realtime. Departures every 30 s, notices every 2 min.
//
// config.transit: stops [{diva, name, lines: ["U1", ...] (empty: all)}],
//                 info {lines: ["U6", ...], kinds: ["stoerungkurz", "stoerunglang", "aufzugsinfo"]},
//                 theme, size, departures, columns: see the drawing part below
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <algorithm>
#include "frame.h"

#define DEPARTURES_MS 30000
#define INFO_MS 120000
#define MAX_ROWS 24
#define MAX_INFOS 6

struct Row { // one line in one direction at one station
  uint8_t stop;     // index in config.transit.stops
  uint8_t kind;     // 0 metro, 1 tram, 2 bus, 3 other: badge style and order
  char line[6], towards[32];
  int8_t mins[3];
  uint8_t n;
};
struct Info {
  uint8_t kind; // 2 long, 3 short disruption, 1 elevator (the API's category ids)
  char lines[24], title[120], text[1000]; // the whole reason, never cut
};

static Row rows[MAX_ROWS];
static int rowCount = 0;
static Info infos[MAX_INFOS];
static int infoCount = 0;
static uint32_t fetchedAt = 0, infoAt = 0;
static bool departuresOk = false;

// copy as one line. Stays UTF-8: bb_epaper maps it to the fonts' Windows-1252 itself (Hütteldorf, Straße)
static void oneLine(const char *in, char *out, size_t size) {
  strlcpy(out, in, size);
  for (char *c = out; *c; c++)
    if (*c == '\n' || *c == '\r') *c = ' ';
  // strlcpy may have cut a multi-byte character in half: drop the stump
  size_t n = strlen(out), i = n;
  while (i && ((uint8_t)out[i - 1] & 0xC0) == 0x80) i--; // back over continuation bytes
  if (i && (uint8_t)out[i - 1] >= 0xC0) {                 // out[i - 1] starts a character
    uint8_t lead = out[i - 1];
    if (n - (i - 1) < (size_t)(lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2)) out[i - 1] = 0;
  }
}

static JsonDocument get(const String &url, JsonDocument &filter) {
  JsonDocument doc;
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.useHTTP10(true); // no chunked encoding, the parser reads the stream as is
  http.begin(tls, url);
  http.setTimeout(8000);
  int code = http.GET();
  netResult(code == 200);
  if (code == 200) {
    // Read the body ourselves, then parse: handing the parser the TLS stream ended early on the ESP32-C6
    // ("IncompleteInput" on every call), a short gap in the data was taken for the end. ~50 kB for two stops
    String body;
    auto &in = http.getStream();
    for (uint32_t last = millis(); (http.connected() || in.available()) && millis() - last < 8000;) {
      char buf[512];
      int n = in.available() ? in.readBytes(buf, min<int>(in.available(), sizeof(buf))) : 0;
      if (n > 0) body.concat(buf, n), last = millis();
      else delay(5);
    }
    DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter),
                                              DeserializationOption::NestingLimit(16)); // departures sit 11 deep
    if (err) Serial.printf("wl json: %s after %u bytes\n", err.c_str(), body.length()), doc.clear();
  } else Serial.printf("wl -> %d\n", code);
  http.end();
  return doc;
}

// the config comes from anyone on the Wi-Fi, the notices from the API: strings only, and for URLs
// only letters and digits (line names like U6, 13A, N60; kinds like stoerungkurz)
static const char *str(JsonVariantConst v) { return v.is<const char *>() ? v.as<const char *>() : ""; }
static bool token(const char *s) {
  if (!*s || strlen(s) > 24) return false;
  for (; *s; s++)
    if (!isalnum((uint8_t)*s)) return false;
  return true;
}

static uint8_t kindOf(const char *type) {
  if (!strcmp(type, "ptMetro")) return 0;
  if (!strncmp(type, "ptTram", 6)) return 1; // ptTram, ptTramWLB
  if (!strncmp(type, "ptBus", 5)) return 2;
  return 3;
}

static bool wanted(JsonArrayConst filter, const char *line) {
  if (filter.size() == 0) return true;
  for (JsonVariantConst l : filter)
    if (!strcmp(str(l), line)) return true;
  return false;
}

static bool fetchDepartures() {
  JsonArrayConst stops = config["transit"]["stops"];
  if (stops.size() == 0) return false;
  String url = "https://www.wienerlinien.at/ogd_realtime/monitor?";
  for (JsonObjectConst s : stops) url += "diva=" + String((long)(s["diva"] | 0)) + "&";
  JsonDocument filter;
  JsonObject m = filter["data"]["monitors"].add<JsonObject>();
  m["locationStop"]["properties"]["name"] = true; // the DIVA, as a string
  JsonObject l = m["lines"].add<JsonObject>();
  for (const char *k : {"name", "towards", "type"}) l[k] = true;
  l["departures"]["departure"].add<JsonObject>()["departureTime"]["countdown"] = true;
  JsonDocument doc = get(url, filter);
  if (!doc["data"]["monitors"].is<JsonArray>()) return false;

  rowCount = 0;
  for (JsonObject mon : doc["data"]["monitors"].as<JsonArray>()) {
    long diva = atol(mon["locationStop"]["properties"]["name"] | "0");
    int stop = -1;
    for (int i = 0; i < (int)stops.size() && stop < 0; i++)
      if ((long)(stops[i]["diva"] | 0) == diva) stop = i;
    if (stop < 0) continue;
    for (JsonObject line : mon["lines"].as<JsonArray>()) {
      const char *name = line["name"] | "";
      if (!*name || !wanted(stops[stop]["lines"], name)) continue;
      char towards[32];
      oneLine(line["towards"] | "", towards, sizeof(towards));
      // the same line and direction from two platforms: one row
      Row *r = nullptr;
      for (int i = 0; i < rowCount && !r; i++)
        if (rows[i].stop == stop && !strcmp(rows[i].line, name) && !strcmp(rows[i].towards, towards)) r = &rows[i];
      if (!r) {
        if (rowCount == MAX_ROWS) continue;
        r = &rows[rowCount++];
        memset(r, 0, sizeof(Row));
        r->stop = stop, r->kind = kindOf(line["type"] | "");
        strlcpy(r->line, name, sizeof(r->line));
        strlcpy(r->towards, towards, sizeof(r->towards));
      }
      for (JsonObject d : line["departures"]["departure"].as<JsonArray>()) {
        if (!d["departureTime"]["countdown"].is<int>()) continue;
        int c = d["departureTime"]["countdown"];
        // keep the three soonest
        if (r->n < 3) r->mins[r->n++] = c;
        else if (c < r->mins[2]) r->mins[2] = c;
        std::sort(r->mins, r->mins + r->n);
      }
    }
  }
  // station by station in config order, then U-Bahn, tram, bus, then the line number
  std::sort(rows, rows + rowCount, [](const Row &a, const Row &b) {
    if (a.stop != b.stop) return a.stop < b.stop;
    if (a.kind != b.kind) return a.kind < b.kind;
    int na = atoi(a.line + (a.kind == 0)), nb = atoi(b.line + (b.kind == 0));
    if (na != nb) return na < nb;
    int c = strcmp(a.line, b.line);
    return c ? c < 0 : strcmp(a.towards, b.towards) < 0;
  });
  fetchedAt = millis();
  Serial.printf("wl: %d departure rows\n", rowCount);
  return true;
}

static void fetchInfos() {
  JsonArrayConst lines = config["transit"]["info"]["lines"];
  JsonArrayConst kinds = config["transit"]["info"]["kinds"];
  infoAt = millis();
  infoCount = 0;
  if (lines.size() == 0 || kinds.size() == 0) return;
  String url = "https://www.wienerlinien.at/ogd_realtime/trafficInfoList?";
  int nl = 0, nk = 0;
  for (JsonVariantConst l : lines)
    if (token(str(l))) url += "relatedLine=" + String(str(l)) + "&", nl++;
  for (JsonVariantConst k : kinds)
    if (token(str(k))) url += "name=" + String(str(k)) + "&", nk++;
  if (!nl || !nk) return;
  JsonDocument filter;
  JsonObject t = filter["data"]["trafficInfos"].add<JsonObject>();
  for (const char *k : {"refTrafficInfoCategoryId", "title", "description", "relatedLines"}) t[k] = true;
  t["time"]["start"] = true;
  JsonDocument doc = get(url, filter);
  if (!doc["data"].is<JsonObject>()) return;

  char now[20];
  time_t tt = time(nullptr);
  struct tm lt;
  strftime(now, sizeof(now), "%Y-%m-%dT%H:%M:%S", localtime_r(&tt, &lt)); // the API's times are Vienna time too
  // disruptions first, elevators after; short notices repeat per stop, keep one each
  for (int pass : {2, 3, 1})
    for (JsonObject i : doc["data"]["trafficInfos"].as<JsonArray>()) {
      if ((i["refTrafficInfoCategoryId"] | 0) != pass || infoCount == MAX_INFOS) continue;
      if (strncmp(i["time"]["start"] | "", now, 19) > 0) continue; // announced, not yet
      Info &n = infos[infoCount];
      memset(&n, 0, sizeof(Info));
      n.kind = pass;
      for (JsonVariantConst v : i["relatedLines"].as<JsonArrayConst>()) {
        const char *l = str(v);
        if (*l && strlen(n.lines) + strlen(l) + 2 < sizeof(n.lines)) strcat(strcat(n.lines, n.lines[0] ? " " : ""), l);
      }
      oneLine(i["title"] | "", n.title, sizeof(n.title));
      oneLine(i["description"] | "", n.text, sizeof(n.text));
      if (pass == 1) { // elevator: title is the station, description the elevator
        char t2[120];
        snprintf(t2, sizeof(t2), "Lift %s", n.title);
        strlcpy(n.title, t2, sizeof(n.title));
      }
      if (!strcmp(n.text, n.title)) n.text[0] = 0; // short notices repeat the title
      bool dup = false;
      for (int k = 0; k < infoCount && !dup; k++) dup = !strcmp(infos[k].title, n.title) && !strcmp(infos[k].lines, n.lines);
      if (!dup) infoCount++;
    }
  Serial.printf("wl: %d notices\n", infoCount);
}

// --- drawing ------------------------------------------------------------------------------------
// A departure board in a bold sans (Inter, OFL, converted with bb_epaper's fontconvert, Latin-1 so
// umlauts are real glyphs). Countdowns sit in fixed fields: nothing jumps when 9 becomes 10.
// Everything in the panel's current orientation (sw x sh), so portrait works too.
//
// config.transit: theme ("dark": white on black | "light"), size (0 auto | 3 small | 4 medium |
//                 5 large), departures (1-3 per row), columns (1-3)
#include <Group5.h> // BB_FONT: the font file layout
#include "fonts/Inter_Bold_9.h"
#include "fonts/Inter_Bold_11.h"
#include "fonts/Inter_Bold_14.h"
#include "fonts/Inter_Bold_17.h"
#include "fonts/Inter_Bold_20.h"
#include "fonts/Inter_Bold_24.h"
#include "fonts/Inter_Bold_6.h"

const uint8_t *const SANS[7] = {Inter_Bold_9, Inter_Bold_11, Inter_Bold_14, Inter_Bold_17, Inter_Bold_20, Inter_Bold_24, Inter_Bold_6};
#define BIGGEST 5
#define SMALL 1 // station names
#define NOTE 6  // notices: the smallest, last in SANS so the sizes 0-5 stay in order

static int sw = W, sh = H; // screen size in the current rotation
int ink = BBEP_WHITE, paper = BBEP_BLACK;

// glyph metrics straight from the font: both bb_font layouts (fontconvert picks the small one when it fits)
static void glyph(int f, uint8_t c, int &adv, int &top) {
  const BB_FONT *bf = (const BB_FONT *)SANS[f];
  adv = top = 0;
  if (c < bf->first || c > bf->last) return;
  if (bf->u16Marker == BB_FONT_MARKER) {
    const BB_GLYPH &g = bf->glyphs[c - bf->first];
    adv = g.xAdvance, top = -g.yOffset;
  } else {
    const BB_GLYPH_SMALL &g = ((const BB_FONT_SMALL *)bf)->glyphs[c - bf->first];
    adv = g.xAdvance, top = -g.yOffset;
  }
}
static int adv(int f, uint8_t c) {
  int a, t;
  glyph(f, c, a, t);
  return a;
}
int cap(int f) { // height of a capital
  int a, t;
  glyph(f, 'H', a, t);
  return t;
}
int lineH(int f) { return cap(f) * 3 / 2 + 6; } // descenders and some air

// UTF-8 -> Latin-1, what the fonts have (32..255): dashes and quotes simplified, anything else dropped
static int latin1(const char *in, uint8_t *out, int max) {
  int n = 0;
  for (const uint8_t *s = (const uint8_t *)in; *s && n < max; s++) {
    uint8_t c = 0;
    if (*s < 0x80) c = *s == '\n' || *s == '\r' ? ' ' : *s;
    else if ((*s == 0xC2 || *s == 0xC3) && (s[1] & 0xC0) == 0x80) {
      c = (*s & 3) << 6 | (*++s & 0x3F);
      if (c < 0xA0) c = 0; // C1 controls
      else if (c == 0xA0) c = ' ';
    } else if (*s == 0xE2 && s[1] == 0x80 && s[2]) {
      c = s[2] == 0x93 || s[2] == 0x94 ? '-' : s[2] >= 0x98 && s[2] <= 0x9F ? '"' : 0;
      s += 2;
    } else
      while ((s[1] & 0xC0) == 0x80) s++; // anything else: skip the whole character
    if (c >= 32) out[n++] = c;
  }
  out[n] = 0;
  return n;
}

// s with the top of its capitals at y, cut at maxW (like the real displays); returns the width.
// draw = false: only measure
int text(const char *s, int f, int x, int y, int maxW, bool draw) {
  uint8_t a[160];
  char u[320];
  int n = latin1(s, a, sizeof(a) - 1), w = 0, k = 0;
  for (int i = 0; i < n; i++) {
    int d = adv(f, a[i]);
    if (w + d > maxW) break;
    w += d;
    if (a[i] < 0x80) u[k++] = a[i];
    else u[k++] = 0xC0 | a[i] >> 6, u[k++] = 0x80 | (a[i] & 0x3F); // print() wants UTF-8 back
  }
  u[k] = 0;
  if (draw && k) {
    epd.setFont(SANS[f]);
    epd.setTextColor(ink, BBEP_TRANSPARENT);
    epd.setCursor(x, y + cap(f));
    epd.print(u);
  }
  return w;
}
int textW(const char *s, int f) { return text(s, f, 0, 0, 100000, false); }

// whole words over at most `lines` lines of maxW, "..." when it doesn't all fit; returns the lines used
int wrap(const char *s, int f, int x, int y, int maxW, int lines, bool draw) {
  const int lh = lineH(f);
  int used = 0;
  char t[240];
  const char *p = s;
  while (*p && used < lines) {
    bool last = used == lines - 1;
    const char *cut = nullptr; // end of the last word that fits
    for (const char *q = p;;) {
      const char *e = strchr(q, ' '), *end = e ? e : q + strlen(q);
      snprintf(t, sizeof(t), "%.*s%s", (int)(end - p), p, last && *end ? "..." : ""); // the last line keeps room for "..."
      if (textW(t, f) > maxW) break;
      cut = end;
      if (!e) break;
      q = e + 1;
    }
    if (!cut) { // one word longer than the line: cut it hard
      text(p, f, x, y + used * lh, maxW, draw);
      return used + 1;
    }
    snprintf(t, sizeof(t), "%.*s%s", (int)(cut - p), p, last && *cut ? "..." : "");
    text(t, f, x, y + used * lh, maxW, draw);
    used++;
    p = cut;
    while (*p == ' ') p++;
  }
  return used;
}

void divider(int x, int y, int w) {
  for (int i = x; i < x + w; i += 6) epd.fillRect(i, y, 2, 2, ink);
}

static int minutes(const Row &r, int k, int age) { return constrain(r.mins[k] - age, 0, 99); }

// Tabular figures, right edge at `right`: every digit (and the "*") centred in a cell as wide as the widest
// digit, so a 1 doesn't hug the right edge, tens and units stand under each other and a ticking clock doesn't
// shift (Inter's own digits are proportional). Returns the width.
static int tabular(const char *s, int f, int right, int y, bool draw = true) {
  int cell = 0, x = right;
  for (char c = '0'; c <= '9'; c++) cell = max(cell, adv(f, c));
  for (int i = strlen(s) - 1; i >= 0; i--) {
    bool fig = isdigit(s[i]) || s[i] == '*';
    int a = adv(f, s[i]), w = fig ? cell : a;
    char c[2] = {s[i], 0};
    x -= w;
    if (draw) text(c, f, x + (w - a) / 2, y, w);
  }
  return right - x;
}

// fixed fields of a row in font f: line, then the countdowns right-aligned, two digits wide each
struct Fields {
  int line, dep, digit, dest; // dest: room for the destination
};
static Fields fields(int f, int deps, int colW) {
  int digit = 0;
  for (char c = '0'; c <= '9'; c++) digit = max(digit, adv(f, c));
  Fields fl = {textW("N66", f) + cap(f), 2 * digit + cap(f), digit, 0};
  // asleep: the interval instead of countdowns (those would be stale)
  fl.dest = colW - fl.line - (asleep ? textW("alle 9 min", f) + cap(f) / 2 : deps * fl.dep); // two-digit intervals use up the gap
  return fl;
}

// the destination as it fits: "Michelbeuern - AKH" without its second half if there is no room for both
static const char *dest(const Row &r, int f, int room) {
  static char t[sizeof(r.towards)];
  strlcpy(t, r.towards, sizeof(t));
  char *dash = strstr(t, " - ");
  if (dash && textW(t, f) > room) *dash = 0;
  return t;
}

// how many destinations don't fit in full at font f? Cut names are hard to read
static int cut(int f, int deps, int colW) {
  int room = fields(f, deps, colW).dest, n = 0;
  for (int i = 0; i < rowCount; i++) n += textW(dest(rows[i], f, room), f) > room;
  return n;
}
static bool whole(int f, int deps, int colW) { return !cut(f, deps, colW); }

// the departures, flowing down the columns; with several stations their name heads their rows.
// draw = false: only check whether all rows fit (for the auto size)
static bool rows_(int f, int deps, int cols, int colW, int top, int bottom, bool draw) {
  JsonArrayConst stops = config["transit"]["stops"];
  bool single = stops.size() == 1;
  int mx, my;
  matInset(mx, my);
  const int margin = 20 + mx, gap = 32;
  const int rowH = lineH(f) + cap(f) / 4;
  const Fields fl = fields(f, deps, colW);
  const int stopH = cap(SMALL) + 14, stopGap = 18; // air above a station that follows another
  int age = fetchedAt ? (millis() - fetchedAt) / 60000 : 0; // minutes since the countdowns came in
  int col = 0, y = top, lastStop = -1;
  for (int i = 0; i < rowCount; i++) {
    const Row &r = rows[i];
    bool header = !single && (r.stop != lastStop || y == top); // station name, again at a column's top
    bool next = lastStop >= 0 && r.stop != lastStop && col + 1 < cols; // each station its own column, while there are some
    int need = (header ? stopH + (y == top ? 0 : stopGap) : 0) + rowH;
    if (next || y + need > bottom) { // column full: next one
      if (++col == cols) return false;
      y = top, header = !single;
    }
    int x = margin + col * (colW + gap);
    if (header) {
      if (y != top) y += stopGap;
      if (draw) {
        int nw = text(stops[r.stop]["name"] | "", SMALL, x, y, colW);
        divider(x + nw + 10, y + cap(SMALL) - 2, colW - nw - 10);
      }
      y += stopH;
    }
    lastStop = r.stop;
    if (draw) {
      text(r.line, f, x, y, fl.line - cap(f) / 2);
      int right = x + colW;
      if (asleep && r.n >= 2) { // the interval from the next departures
        char t[16];
        snprintf(t, sizeof(t), "alle %d min", max(1, (r.mins[r.n - 1] - r.mins[0] + (r.n - 1) / 2) / (r.n - 1)));
        text(t, f, right - textW(t, f), y, right - x);
      }
      for (int k = 0; k < (asleep ? 0 : min((int)r.n, deps)); k++) {
        char m[4];
        int v = minutes(r, k, age);
        snprintf(m, sizeof(m), v ? "%d" : "*", v); // * = leaving now, like on the platform
        int fieldR = right - (deps - 1 - k) * fl.dep; // right edge of field k
        tabular(m, f, fieldR, y);
      }
      text(dest(r, f, fl.dest), f, x + fl.line, y, fl.dest);
    }
    y += rowH;
  }
  return true;
}

static void render() {
  sw = epd._bbep.width, sh = epd._bbep.height;
  JsonObjectConst c = config["transit"];
  bool light = c["theme"] == "light";
  ink = light ? BBEP_BLACK : BBEP_WHITE, paper = light ? BBEP_WHITE : BBEP_BLACK;
  int cols = constrain((int)(c["columns"] | 1), 1, 3), deps = constrain((int)(c["departures"] | 2), 1, 3);
  int size = constrain((int)(c["size"] | 0), 0, 5); // 0: auto
  epd.fillScreen(paper);
  JsonArrayConst stops = c["stops"];
  int mx, my;
  matInset(mx, my);
  const int margin = 20 + mx, gap = 32;
  int colW = (sw - 2 * margin - gap * (cols - 1)) / cols;
  const bool tall = sh > sw;

  // header: station (or "Abfahrten") and clock, as big as the station's name allows
  time_t tt = time(nullptr);
  struct tm lt;
  localtime_r(&tt, &lt);
  char clock[12] = "", title[64]; // with seconds: also shows how fresh the frame is (redrawn every 10 s)
  if (lt.tm_year > 120) strftime(clock, sizeof(clock), asleep ? "%H:%M" : "%H:%M:%S", &lt); // asleep: when the data is from
  oneLine(stops.size() == 1 ? (stops[0]["name"] | "") : "Abfahrten", title, sizeof(title));
  int hf = BIGGEST;
  while (hf > 2 && textW(title, hf) + tabular(clock, hf, 0, 0, false) + 2 * cap(hf) > sw - 2 * margin) hf--;
  int cw = tabular(clock, hf, sw - margin, 20 + my);
  text(title, hf, margin, 20 + my, sw - 2 * margin - cw - cap(hf));
  int top = 20 + my + cap(hf) + 18;
  divider(margin, top - 6, sw - 2 * margin);
  top += 12;

  // notices at the bottom: small (Inter 9) but whole, the title and under it the complete reason.
  // At most half the height; one that doesn't
  // fit whole is left out
  const int bottom = sh - my - 34; // footer
  const int lh = lineH(NOTE);
  const int budget = sh / 2;
  auto note = [&](const Info &n, int y, bool draw) { // its height
    static char head[160];
    char first[8] = "";
    sscanf(n.lines, "%7s", first);
    size_t fl = strlen(first); // titles often start with the lines already ("1: Gleisbauarbeiten")
    bool named = fl && !strncmp(n.title, first, fl) && n.title[fl] && strchr(":, ", n.title[fl]);
    if (named) strlcpy(head, n.title, sizeof(head));
    else snprintf(head, sizeof(head), "%s: %s", n.lines, n.title);
    int l = wrap(head, NOTE, margin, y, sw - 2 * margin, 9, draw), indent = 2 * cap(NOTE);
    if (n.text[0]) l += wrap(n.text, NOTE, margin + indent, y + lh * l, sw - 2 * margin - indent, 40, draw);
    return lh * l + 6;
  };
  auto height = [&](int count) { // of the first `count` notices, divider included
    int h = count ? 12 : 0;
    for (int i = 0; i < count; i++) h += note(infos[i], 0, false);
    return h;
  };
  int shown = 0;
  while (shown < infoCount && height(shown + 1) <= budget) shown++;

  // row size: picked (a maximum) or auto. The line, 8 characters of destination and the countdown
  // fields must fit the column. Auto: the biggest size where all departures fit with their whole
  // destination, not below 14 pt;
  // the departures come first, so notices give way before that
  // Auto: the picked columns are a maximum. Fewer when that is the only way to bigger type with whole
  // destination names: two columns in portrait cut every name ("Heili", "Hütte") and left half the panel empty
  if (!size) {
    int best = -1, bestCols = cols, least = rowCount + 1;
    for (int n = cols; n >= 1; n--) {
      int w = (sw - 2 * margin - gap * (n - 1)) / n, s = 4;
      while (s >= 2 && !(rows_(s, deps, n, w, top, bottom - height(shown) - 4, false) && whole(s, deps, w))) s--;
      if (s >= 2 && s > best) best = s, bestCols = n;
      // nothing fits whole anywhere (one long name is enough): the layout that cuts the fewest
      if (best < 0 && rows_(2, deps, n, w, top, bottom - 4, false) && cut(2, deps, w) < least) least = cut(2, deps, w), bestCols = n;
    }
    cols = bestCols, colW = (sw - 2 * margin - gap * (cols - 1)) / cols;
  }
  int f = size == 3 ? 2 : size == 4 ? 3 : 4; // small, medium, large/auto
  auto wide = [&](int s) { return fields(s, deps, colW).dest >= 8 * adv(s, 'e'); };
  while (f > 0 && !wide(f)) f--;
  auto fits = [&](int s, int notices) { return rows_(s, deps, cols, colW, top, bottom - height(notices) - 4, false); };
  if (!size) {
    int floor = min(f, 2);
    while (f > floor && !(fits(f, shown) && whole(f, deps, colW))) f--;
    int fewer = shown; // notices only give way when that gets every departure on the panel
    while (fewer && !fits(f, fewer)) fewer--;
    if (fits(f, fewer)) shown = fewer;
  }
  int infoTop = bottom - height(shown);
  if (shown) {
    divider(margin, infoTop, sw - 2 * margin);
    int y = infoTop + 12;
    for (int i = 0; i < shown; i++) y += note(infos[i], y, true);
  }
  if (!rowCount) text(!stops.size() ? "Station im Control Panel wählen" : departuresOk ? "Gerade keine Abfahrten" : "Warte auf Echtzeitdaten ...", SMALL, margin, top, sw - 2 * margin);
  rows_(f, deps, cols, colW, top, infoTop - 4, true);

  drawFooter();
  show(true);
}

void transitStart() {
  rowCount = infoCount = 0;
  departuresOk = fetchDepartures();
  fetchInfos();
  render();
}

uint32_t transitTick() {
  if (millis() - fetchedAt >= DEPARTURES_MS || !departuresOk) departuresOk = fetchDepartures();
  if (millis() - infoAt >= INFO_MS) fetchInfos(); // both: after a sleep both are due
  render(); // the clock and the countdowns age between fetches; unchanged frames are skipped
  return 10000;
}
