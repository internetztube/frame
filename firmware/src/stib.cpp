// Brussels departures (STIB-MIVB): the waiting times of a stop, live. No key: the open data of
// data.belgianmobility.io. config.stib = {name, points: ["3572", ...]}: a stop is several points (one per platform),
// their ids are in .../static/StopDetails (which line passes what: .../static/StopsByLine). One row per line and
// direction with its next two departures.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define FETCH_MS 30000
#define MAX_ROWS 14

struct Row { char line[6], to[28]; int at[2]; bool spare; }; // at: minutes of the day, -1 = none
static Row rows[MAX_ROWS];
static int count = 0;
static bool have = false;
static uint32_t fetchedAt = 0;

// "GARE CENTRALE" -> "Gare Centrale"
static void calm(char *s) {
  bool first = true;
  for (; *s; s++) {
    if (!first && *s >= 'A' && *s <= 'Z') *s += 32;
    first = *s == ' ' || *s == '-' || *s == '.';
  }
}

static bool fetch() {
  String where;
  for (JsonVariantConst p : config["stib"]["points"].as<JsonArrayConst>()) {
    String id = p | "";
    bool plain = id.length() && id.length() < 8;
    for (char c : id) plain &= isalnum(c) != 0; // it goes into a URL
    if (plain) where += String(where.length() ? "%2C" : "") + "%22" + id + "%22";
  }
  if (!where.length()) return false;
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, "https://api-management-discovery-production.azure-api.net/api/datasets/stibmivb/rt/WaitingTimes?limit=40&where=pointid%20in%20(" + where + ")");
  http.setTimeout(8000);
  int code = http.GET();
  String body = code == 200 ? http.getString() : "";
  netResult(code == 200);
  http.end();
  JsonDocument doc;
  if (code != 200 || deserializeJson(doc, body)) return Serial.printf("stib -> %d\n", code), false;
  int n = 0;
  for (JsonObjectConst r : doc["results"].as<JsonArrayConst>()) {
    JsonDocument times; // a JSON text inside the JSON
    if (n >= MAX_ROWS || deserializeJson(times, r["passingtimes"] | "[]")) continue;
    Row &row = rows[n];
    snprintf(row.line, sizeof(row.line), "%s", r["lineid"] | "");
    row.to[0] = 0, row.at[0] = row.at[1] = -1, row.spare = false;
    int k = 0;
    for (JsonObjectConst p : times.as<JsonArrayConst>()) {
      const char *t = p["expectedArrivalTime"] | ""; // "2026-12-21T20:45:35.331+01:00"
      if (k >= 2 || strlen(t) < 16) continue;
      if (!row.to[0]) snprintf(row.to, sizeof(row.to), "%s", p["destination"]["fr"] | ""), calm(row.to);
      row.at[k++] = atoi(t + 11) * 60 + atoi(t + 14);
    }
    // config.stib.only = [{line: "60", to: "ambiorix", say: "Schuman"}]: only these lines in these directions (`to` =
    // a part of the destination), named by where they take the owner (`say`), not by their terminus
    JsonArrayConst only = config["stib"]["only"];
    bool keep = only.isNull() || !only.size();
    // {line, point: "3572"}: that line at that platform = that direction, whatever terminus it runs to today (38 and 71
    // turned at Trône one evening and fell out: "nutze die aktuellen Haltestellen"). No line: {to, say} only renames
    // (the feed has no accents)
    const String at = r["pointid"].as<String>();
    for (JsonObjectConst o : only) {
      const char *line = o["line"] | "", *point = o["point"] | "";
      if (*line && strcmp(line, row.line)) continue;
      if (*point ? at != point : !strcasestr(row.to, o["to"] | "")) continue;
      if (*line) keep = true, row.spare = o["spare"] | false;
      if (o["say"].is<const char *>()) snprintf(row.to, sizeof(row.to), "%s", o["say"].as<const char *>());
    }
    if (k && keep) n++;
  }
  // {spare: true} in config.stib.only: a line that only fills up, behind the others and only while fewer than
  // config.stib.min (4) of them run ("nur nachgereiht ... wenn weniger als 4 andere angezeigt werden")
  const int real = std::count_if(rows, rows + n, [](const Row &r) { return !r.spare; });
  std::sort(rows, rows + n, [](const Row &a, const Row &b) { return a.spare != b.spare ? b.spare : atoi(a.line) != atoi(b.line) ? atoi(a.line) < atoi(b.line) : strcmp(a.to, b.to) < 0; });
  n = max(real, min(n, (int)(config["stib"]["min"] | 4)));
  count = n, have = true;
  Serial.printf("stib: %d rows\n", n);
  return true;
}

// "3 12" (minutes from now) while live, "20:45 21:04" asleep: that can't go stale
static String when(const Row &r, bool both = true) {
  struct tm t;
  bool clock = getLocalTime(&t, 0);
  String s;
  for (int at : r.at) {
    if (at < 0) continue;
    char b[8];
    int in = clock ? (at - t.tm_hour * 60 - t.tm_min + 1440) % 1440 : 0;
    if (!clock && !asleep) continue; // live without a clock yet: nothing, never a clock time ("immer nur die Minuten")
    if (asleep) snprintf(b, sizeof(b), "%02d:%02d", at / 60, at % 60);
    else if (in > 720) continue; // gone already
    else snprintf(b, sizeof(b), "%d", in);
    s += String(s.length() ? "  " : "") + b;
    if (!both) break;
  }
  return s;
}

static void render() {
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int x, w, lx, lw;
  laySpan(0, 1, x, w, lx, lw);
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND, cols = constrain((int)(config["stib"]["columns"] | (w >= 380 ? 2 : 1)), 1, 2); // config.stib.columns: 2 also in a narrower card
  char now[6] = "";
  struct tm t;
  if (getLocalTime(&t, 0)) strftime(now, sizeof(now), "%H:%M", &t);
  int y = my;
  y += layBar(0, 1, y, config["stib"]["name"] | L("Departures", "Abfahrten"), asleep ? now : "min") + (cardLook() ? 1 : 6); // a card has no bar above: less air ("oben zu viel Platz")
  if (!have) text(L("Waiting for the departures ...", "Warte auf die Abfahrten ..."), 2, x, y, w);
  else if (!count) text(L("No departures right now", "Gerade keine Abfahrten"), 2, x, y, w);
  // the biggest type in which every row fits its column whole: sign, destination, times
  // with the next two departures, else with the next one only: a destination is never cut
  int f = 0, signW = 0, top = y, last = y;
  bool both = true, fits = false;
  for (int v : {2, 1, 0, 12, 11, 10}) {
    if (v < 10 && !(config["stib"]["two"] | true)) continue; // config.stib.two false: only the next departure, never the one after ("nicht die übernächste")
    int c = v % 10, cx, cw, clx, clw;
    f = c, both = v < 10, signW = textW("88", c) + 12, fits = true;
    laySpan(0, cols, cx, cw, clx, clw);
    for (int i = 0; i < count && fits; i++) fits = signW + 8 + textW(rows[i].to, c) + 14 + textW(when(rows[i], both).c_str(), c) <= cw;
    // the names that can come count too (config.stib.only[].say), so size and width stay the same whatever runs ("soll immer die gleiche Breite haben")
    for (JsonObjectConst o : config["stib"]["only"].as<JsonArrayConst>())
      if (fits && o["say"].is<const char *>()) fits = signW + 8 + textW(o["say"].as<const char *>(), c) + 14 + textW("88", c) <= cw;
    if (fits) break;
  }
  const int rh = cap(f) + 10, perCol = min((count + cols - 1) / cols, max(0, (bottom - y) / rh));
  // one size for all destinations ("so groß schreiben wie alle anderen"): the biggest in which the longest fits beside its times
  int nfAll = f;
  {
    int cx, cw, clx, clw, step = 0;
    laySpan(0, cols, cx, cw, clx, clw);
    const int ladder[] = {f, f - 1, f - 2, 10, 9, 6};
    for (int i = 0; i < count && i < perCol * cols; i++) {
      const int room = cw - signW - 8 - tabular(when(rows[i], both).c_str(), f, 0, 0, false) - 4;
      while (step < 5 && (ladder[step] < 0 || (ladder[step] < 9 && ladder[step] > f) || textW(rows[i].to, ladder[step]) > room)) step++;
    }
    nfAll = ladder[step];
  }
  int nameW[2] = {0, 0}, timeW[2] = {0, 0}; // per column: its longest name and widest time, the times stand below one another right behind it
  for (int i = 0; i < count && i < perCol * cols; i++) {
    const int col = min(1, i / max(1, perCol));
    nameW[col] = max(nameW[col], textW(rows[i].to, nfAll)), timeW[col] = max(timeW[col], tabular(when(rows[i], both).c_str(), f, 0, 0, false));
  }
  for (JsonObjectConst o : config["stib"]["only"].as<JsonArrayConst>()) // every name that can come, two figures: both columns equally wide, always
    if (o["say"].is<const char *>()) nameW[0] = max(nameW[0], textW(o["say"].as<const char *>(), nfAll));
  nameW[0] = nameW[1] = max(nameW[0], nameW[1]), timeW[0] = timeW[1] = max(max(timeW[0], timeW[1]), tabular("88", f, 0, 0, false));
  // a card only as wide as its rows need, every column as wide as its own ("dieses Fenster nur so breit wie nötig",
  // "zu viel Luft auf der rechten Seite"); config.stib.hug false: the whole width
  bool hug = cardLook() && count && perCol > 0 && (config["stib"]["hug"] | true);
  const int near = 6, need[2] = {signW + 8 + nameW[0] + near + timeW[0], signW + 8 + nameW[1] + near + timeW[1]}, between = 13; // as tight as two figures behind the longest name allow
  if (need[0] + (count > perCol ? between + need[1] : 0) > w) hug = false; // does not fit: the columns of the layout
  if (hug) {
    partShrink(need[0] + (count > perCol ? between + need[1] : 0) + epd._bbep.width - w);
    epd.fillScreen(paper);
    laySpan(0, 1, x, w, lx, lw);
  }
  for (int i = 0; i < count && i < perCol * cols; i++) {
    int col = i / perCol, cx, cw, clx, clw, ry = top + (i % perCol) * rh;
    laySpan(col, cols, cx, cw, clx, clw);
    if (hug) {
      cx = x + (col ? need[0] + between : 0), cw = need[min(1, col)];
      if (i % perCol) for (int px = cx; px < cx + cw; px += 3) epd.drawPixel(px, ry - 1, ink);
    } else if (i % perCol) layRule(col, cols, ry - 1);
    epd.fillRect(cx, ry + 2, signW, rh - 5, BBEP_BLACK); // the line as a sign
    ink = BBEP_WHITE, text(rows[i].line, f, cx + (signW - textW(rows[i].line, f)) / 2, ry + 5, signW), ink = BBEP_BLACK;
    String ws = when(rows[i], both);
    int tw = tabular(ws.c_str(), f, 0, 0, false), room = cw - signW - 8 - tw - 4, nf = nfAll;
    char to[28];
    snprintf(to, sizeof(to), "%s", rows[i].to);
    for (char *sp; textW(to, nf) > room && (sp = strrchr(to, ' '));) *sp = 0; // still too long: without its last word
    text(to, nf, cx + signW + 8, ry + 5 + (cap(f) - cap(nf)) / 2, room);
    // the minutes right behind the name, not at the far edge ("nahe am längsten Namen, aber trotzdem vertikal untereinander")
    tabular(ws.c_str(), f, config["stib"]["close"] | true ? min(cx + cw, cx + signW + 8 + nameW[min(1, col)] + near + timeW[min(1, col)]) : cx + cw, ry + 5);
    last = max(last, ry + rh);
  }
  if (hug && count > perCol) epd.fillRect(x + need[0] + between / 2, top, 1, last - top, ink);
  else if (cols > 1 && perCol > 0) layColRule(cols, top, last - top);
  layEnd(0, 1, last);
  drawFooter();
  show(true);
}

void stibStart() { // a restart for another layout doesn't fetch again
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : 0;
  render();
}

uint32_t stibTick() {
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : fetchedAt;
  render(); // unchanged frames are skipped
  return 30000;
}
