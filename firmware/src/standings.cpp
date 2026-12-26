// League tables: the first TOP and the last LAST clubs of Serie A and the Bundesliga with their points, one league at a
// time, the other one every SWAP_MIN minutes. ESPN's site API (no key, unofficial):
// site.api.espn.com/apis/v2/sports/soccer/<league>/standings, 65 kB, sorted by rank. config.table.width (98) = the
// width of the text; the part gives the rest of its columns to the first part of its row (partShrink()).
#include <algorithm>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define REFRESH_MS 900000UL // the table itself
#define LIVE_MS 60000UL // the scores while a match runs
#define LOOK_MS 600000UL // the scores otherwise: has one kicked off?
#define RETRY_MS 300000UL
#define SWAP_MIN 1
#define TOP 4
#define LAST 6 // Serie A from the 15th, the Bundesliga from the 13th: as many of both ("bei beiden Ligen gleich viele")
#define CLUBS 24

struct Club { char name[16], abbr[5]; int pts, gd, id, live, liveGd, played; bool in; }; // played: matches so far; in: its match runs // live: what a running match gives it right now
static struct { const char *id, *name; int safe; Club clubs[CLUBS]; int n; uint32_t at; bool tried; uint32_t scoresAt; bool running; } leagues[] = {{"ita.1", "Serie A", 17}, {"ger.1", "Bundesliga", 15}}; // safe: a line below that place ("Strich zwischen 17. und 18.", Bundesliga "zwischen 16 und 15")

static bool fetch(int l) {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, String("https://site.api.espn.com/apis/v2/sports/soccer/") + leagues[l].id + "/standings");
  http.setTimeout(12000);
  const int code = http.GET();
  String body = code == 200 ? http.getString() : ""; // the whole body first (CLAUDE.md)
  http.end();
  netResult(code == 200);
  JsonDocument filter, doc;
  JsonObject e = filter["children"][0]["standings"]["entries"][0].to<JsonObject>();
  e["team"]["shortDisplayName"] = e["team"]["abbreviation"] = e["team"]["id"] = true;
  e["stats"][0]["name"] = e["stats"][0]["value"] = true;
  if (code != 200 || deserializeJson(doc, body, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(40)))
    return Serial.printf("table %s -> %d\n", leagues[l].id, code), false;
  int n = 0;
  for (JsonObjectConst t : doc["children"][0]["standings"]["entries"].as<JsonArrayConst>()) {
    if (n >= CLUBS) break;
    Club &c = leagues[l].clubs[n];
    String name = t["team"]["shortDisplayName"] | "";
    for (const char *const *m : {(const char *const[]){"Cologne", "K\xC3\xB6ln"}, (const char *const[]){"Inter Milan", "Inter"}, (const char *const[]){"AS Roma", "Roma"}})
      if (name == m[0]) name = m[1]; // as people say them
    snprintf(c.name, sizeof(c.name), "%s", name.c_str());
    snprintf(c.abbr, sizeof(c.abbr), "%s", t["team"]["abbreviation"] | "");
    c.pts = c.gd = c.live = c.liveGd = c.played = 0, c.in = false, c.id = atoi(t["team"]["id"] | "0");
    for (JsonObjectConst s : t["stats"].as<JsonArrayConst>())
      if (!strcmp(s["name"] | "", "points")) c.pts = lroundf(s["value"] | 0.0f); // a float in the data: `| 0` would not take it
      else if (!strcmp(s["name"] | "", "gamesPlayed")) c.played = lroundf(s["value"] | 0.0f);
      else if (!strcmp(s["name"] | "", "pointDifferential")) c.gd = lroundf(s["value"] | 0.0f);
    if (*c.name) n++;
  }
  if (n < TOP + LAST) return Serial.printf("table %s: only %d clubs\n", leagues[l].id, n), false;
  leagues[l].n = n;
  Serial.printf("table %s: %d clubs, first %s %d\n", leagues[l].id, n, leagues[l].clubs[0].name, leagues[l].clubs[0].pts);
  return true;
}

// The table as it would be right now ("Blitztabelle"): today's scoreboard, every running match counts as if it ended
// like this (3 / 1 / 0 points and its goal difference on top). Only matches that run: a finished one is in the table
// a few minutes later.
static bool scores(int l) {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, String("https://site.api.espn.com/apis/site/v2/sports/soccer/") + leagues[l].id + "/scoreboard");
  http.setTimeout(12000);
  const int code = http.GET();
  String body = code == 200 ? http.getString() : "";
  http.end();
  netResult(code == 200);
  JsonDocument filter, doc;
  JsonObject e = filter["events"][0].to<JsonObject>();
  e["status"]["type"]["state"] = true;
  e["competitions"][0]["competitors"][0]["team"]["id"] = e["competitions"][0]["competitors"][0]["score"] = true;
  if (code != 200 || deserializeJson(doc, body, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(40)))
    return Serial.printf("table %s scores -> %d\n", leagues[l].id, code), false;
  auto &g = leagues[l];
  for (int i = 0; i < g.n; i++) g.clubs[i].live = g.clubs[i].liveGd = 0, g.clubs[i].in = false;
  g.running = false;
  for (JsonObjectConst ev : doc["events"].as<JsonArrayConst>()) {
    if (strcmp(ev["status"]["type"]["state"] | "", "in")) continue;
    JsonArrayConst two = ev["competitions"][0]["competitors"];
    const int goals[2] = {atoi(two[0]["score"] | "0"), atoi(two[1]["score"] | "0")};
    for (int k = 0; k < 2; k++)
      for (int i = 0; i < g.n; i++)
        if (g.clubs[i].id == atoi(two[k]["team"]["id"] | "-1")) {
          const int d = goals[k] - goals[1 - k];
          g.clubs[i].live = d > 0 ? 3 : d == 0 ? 1 : 0, g.clubs[i].liveGd = d, g.clubs[i].in = g.running = true;
        }
  }
  std::stable_sort(g.clubs, g.clubs + g.n, [](const Club &a, const Club &b) { // equal: the order of the table stays
    return a.pts + a.live != b.pts + b.live ? a.pts + a.live > b.pts + b.live : a.gd + a.liveGd > b.gd + b.liveGd;
  });
  Serial.printf("table %s scores: %s\n", g.id, g.running ? "a match runs" : "none runs");
  return true;
}

static void render() {
  int sh = epd._bbep.height, mx, my, x, w, lx, lw;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  laySpan(0, 1, x, w, lx, lw);
  if (const int want = config["table"]["width"] | 98; want < w) partShrink(want + epd._bbep.width - w), laySpan(0, 1, x, w, lx, lw);
  epd.fillScreen(paper);
  const int bottom = sh - my - FOOTER_H - reserveH() - (cardLook() ? CARD_PAD + CARD_GAP - 4 : 8 + BAND);
  int l = (time(nullptr) / 60 / SWAP_MIN) % 2;
  if (!leagues[l].n) l = !l; // the other one until this one is there
  const auto &g = leagues[l];
  int y = my;
  // in a card: the league small, no pictogram ("dieses Zeichen herausgeben und die Überschrift kleiner machen")
  if (cardLook()) y += CARD_PAD + 5; // in a card: no head at all, the room goes to the rows ("die Überschrift nicht, wichtiger ist der 15.")
  else y += layBar(0, 1, y, g.name, L("pts", "Pkt")) + 2;
  if (!g.n) text(L("Loading ...", "Lade ..."), 6, x, y, w), y += lineH(6) + 6;
  else {
    // the first TOP, then from the 15th down, LAST at least ("den 15. auch erwähnen": six of Serie A's 20, five of the Bundesliga's 18)
    const int from = g.n - LAST, n = TOP + LAST, gap = 5;
    auto row = [&](int i) { return i < TOP ? i : from + i - TOP; };
    int fewest = 99; // who has played more than that is a match ahead
    for (int i = 0; i < n; i++) fewest = min(fewest, g.clubs[row(i)].played); // of those shown: all alike, no dots
    int f = 6; // the biggest type in which nine rows fit the height
    for (int c : {10, 9, 6}) // Inter 9 left three letters of a name
      if (y + (n - 1) * (cap(c) + 3) + cap(c) + 2 * gap + 4 <= bottom) { f = c; break; } // 4: clear of the frame below
    const int lh = min(cap(f) + 6, (bottom - y - cap(f) - 2 * gap - 4) / (n - 1)), // rows closer rather than smaller type ("eine Spur größer")
       rankW = textW("00.", f) + 4, ptsW = textW("00", f) + 6, nameW = w - rankW - ptsW;
    for (int i = 0; i < n; i++) {
      const Club &c = g.clubs[row(i)];
      if (i == TOP) y += gap; // a little air where the table is left out, no line
      if (row(i) == g.safe) epd.fillRect(lx, y - (lh - cap(f)) / 2, lw, 1, ink), y += gap; // half way between the two rows ("mittig, nicht direkt unter einer")
      char b[8];
      snprintf(b, sizeof(b), "%d.", row(i) + 1); // "einen Punkt nach der Zahl"
      tabular(b, f, x + rankW - 5, y);
      const bool bold = i == 0; // the leader heavier: drawn twice, a pixel apart (there is one weight only)
      if (bold) tabular(b, f, x + rankW - 4, y);
      String name = c.name; // too long: as many letters as fit, no dot ("einfach nur so viele Buchstaben, wie sich ausgehen")
      while (name.length() > 3 && textW(name.c_str(), f) > nameW) {
        name.remove(name.length() - 1);
        while ((name[name.length() - 1] & 0xC0) == 0x80) name.remove(name.length() - 1); // not half an umlaut
        name.trim();
      }
      text(name.c_str(), f, x + rankW, y, nameW + 2);
      if (bold) text(name.c_str(), f, x + rankW + 1, y, nameW + 2);
      // a small dot after the name, at the top: its match runs, or it has played this round already ("ein Spiel mehr als die
      // anderen"); config.table.test: every second club, to look at it
      if (c.in || c.played > fewest || ((config["table"]["test"] | false) && i % 2)) epd.fillRect(x + rankW + textW(name.c_str(), f) + 2, y, 3, 3, ink);
      snprintf(b, sizeof(b), "%d", c.pts + c.live);
      tabular(b, f, x + w, y);
      if (bold) tabular(b, f, x + w - 1, y);
      y += lh;
    }
  }
  layEnd(0, 1, y - 1);
  drawFooter();
  show(true);
}

void standingsStart() { render(); }

uint32_t standingsTick() {
  bool did = false, live = false;
  for (int l = 0; l < 2 && !did; l++) { // one download per tick
    auto &g = leagues[l];
    if (!g.tried || millis() - g.at >= (g.n ? REFRESH_MS : RETRY_MS)) g.tried = did = true, g.at = millis(), fetch(l), g.scoresAt = 0; // a new table: its running matches on top again
    else if (g.n && (!g.scoresAt || millis() - g.scoresAt >= (g.running ? LIVE_MS : LOOK_MS))) did = true, g.scoresAt = millis() | 1, scores(l);
  }
  for (auto &g : leagues) live |= g.running;
  render(); // unchanged frames are skipped
  return !leagues[0].scoresAt || !leagues[1].scoresAt ? 300 : live ? 20000 : 60000;
}
