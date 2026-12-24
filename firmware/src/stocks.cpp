// Quotes: how a fund or share is doing. Yahoo Finance's chart endpoint (no key, unofficial), one call of 4 kB per
// symbol: three months of daily closes. config.stocks = [{symbol: "V3AA.DE", name: "Vanguard ESG Global All Cap"}],
// the symbol as Yahoo writes it (with the exchange: .DE Xetra, .L London). Per symbol: the change since the
// last close and over the three months, and those three months as a line. Every 15 min while live.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define FETCH_MS 900000
#define MAX_STOCKS 6
#define DAYS 70

struct Stock { char name[40], cur[5]; float price, prev, first, close[DAYS]; int n; bool ok; };
static Stock *stocks; // big(): see frame.h
static int count = 0;
static uint32_t fetchedAt = 0;
static char stand[6] = "";

static bool fetch() {
  int n = 0, good = 0;
  for (JsonObjectConst s : config["stocks"].as<JsonArrayConst>()) {
    if (n >= MAX_STOCKS) break;
    String sym = s["symbol"] | "";
    bool plain = sym.length() && sym.length() < 16;
    for (char c : sym) plain &= isalnum(c) || c == '.' || c == '-' || c == '='; // it goes into a URL
    if (!plain) continue;
    Stock &k = stocks[n++];
    snprintf(k.name, sizeof(k.name), "%s", s["name"] | sym.c_str());
    WiFiClientSecure tls;
    tls.setInsecure(); // public read-only data
    HTTPClient http;
    http.begin(tls, "https://query1.finance.yahoo.com/v8/finance/chart/" + sym + "?range=3mo&interval=1d");
    http.setUserAgent("Mozilla/5.0"); // without one: 429
    http.setTimeout(8000);
    int code = http.GET();
    String body = code == 200 ? http.getString() : "";
    netResult(code == 200);
    http.end();
    JsonDocument doc;
    if (code != 200 || deserializeJson(doc, body)) { Serial.printf("stocks %s -> %d\n", sym.c_str(), code); continue; }
    JsonObjectConst r = doc["chart"]["result"][0];
    k.n = 0;
    for (JsonVariantConst v : r["indicators"]["quote"][0]["close"].as<JsonArrayConst>())
      if (!v.isNull() && k.n < DAYS) k.close[k.n++] = v | 0.0f; // a day without trade is null
    if (k.n < 2) continue;
    snprintf(k.cur, sizeof(k.cur), "%s", r["meta"]["currency"] | "");
    k.price = r["meta"]["regularMarketPrice"] | k.close[k.n - 1];
    k.prev = k.close[k.n - 2], k.first = r["meta"]["chartPreviousClose"] | k.close[0];
    k.close[k.n - 1] = k.price;
    k.ok = true, good++;
    Serial.printf("stocks: %s %.2f %s, %d days\n", sym.c_str(), k.price, k.cur, k.n);
  }
  count = n;
  struct tm t;
  if (good && getLocalTime(&t, 0)) strftime(stand, sizeof(stand), "%H:%M", &t);
  return good > 0 || !n;
}

// "+0,8 %": a comma in German
static String pct(float now, float then) {
  char b[16];
  snprintf(b, sizeof(b), "%+.1f %%", then > 0 ? (now / then - 1) * 100 : 0);
  if (*L("", "d"))
    for (char *c = b; *c; c++)
      if (*c == '.') *c = ',';
  return b;
}

static void render() {
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int x, w, lx, lw;
  laySpan(0, 1, x, w, lx, lw);
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND;
  int y = my;
  y += layBar(0, 1, y, L("Quotes", "Kurse"), stand) + 4;
  if (!count) text(L("No symbol set", "Kein Kurs eingestellt"), 1, x, y, w), y += lineH(1);
  // Per symbol: its name small, the change since the last close big (that is the question: "how is it doing"), the three
  // months as a line beside it, their change below. No price: "the absolute price is irrelevant to me"
  for (int i = 0, shown = 0; i < count; i++) {
    const Stock &k = stocks[i];
    char line[64];
    snprintf(line, sizeof(line), "%s, %s %s", L("today", "heute"), L("3 months", "3 Monate"), pct(k.price, k.first).c_str());
    const String day = pct(k.price, k.prev);
    const int nf = textW(k.name, 0) <= w ? 0 : 6, nameLines = wrap(k.name, nf, x, y, w, 2, false), df = textW(day.c_str(), 3) <= w / 2 ? 3 : 2;
    const int need = nameLines * lineH(nf) + (k.ok ? cap(df) + 8 + lineH(6) : lineH(6));
    if (y + need > bottom) break; // whole or not at all
    if (shown++) layRule(0, 1, y - 5);
    y += wrap(k.name, nf, x, y, w, 2) * lineH(nf);
    if (!k.ok) { text(L("no data", "keine Daten"), 6, x, y, w), y += lineH(6) + 8; continue; }
    const int dw = text(day.c_str(), df, x, y + 1, w), cx = x + dw + 14, cw = x + w - cx, ch = cap(df) + 2;
    if (cw >= 50) { // the three months as a line, the close before them as a dotted level
      float lo = k.first, hi = k.first;
      for (int j = 0; j < k.n; j++) lo = min(lo, k.close[j]), hi = max(hi, k.close[j]);
      auto py = [&](float v) { return y + ch - (hi > lo ? (int)lroundf((v - lo) / (hi - lo) * (ch - 2)) : ch / 2) - 1; };
      for (int px = cx; px < cx + cw; px += 4) epd.drawPixel(px, py(k.first), BBEP_BLACK);
      for (int j = 1; j < k.n; j++) {
        const int x0 = cx + (j - 1) * (cw - 1) / (k.n - 1), x1 = cx + j * (cw - 1) / (k.n - 1);
        epd.drawLine(x0, py(k.close[j - 1]), x1, py(k.close[j]), BBEP_BLACK), epd.drawLine(x0, py(k.close[j - 1]) + 1, x1, py(k.close[j]) + 1, BBEP_BLACK);
      }
    }
    y += cap(df) + 8;
    text(line, 6, x, y, w);
    y += lineH(6) + 8;
  }
  layEnd(0, 1, reserveH() ? bottom + 2 : y - 3); // above another row: at the bottom of its cell, level with its neighbour
  drawFooter();
  show(true);
}

void stocksStart() { // a restart for another layout doesn't fetch again
  if (!stocks) stocks = big<Stock>(MAX_STOCKS);
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : 0;
  render();
}

uint32_t stocksTick() {
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : fetchedAt;
  render(); // unchanged frames are skipped
  return 60000;
}
