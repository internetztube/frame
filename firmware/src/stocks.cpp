// Quotes: how a fund or share is doing. Yahoo Finance's chart endpoint (no key, unofficial), one call of 4 kB per
// symbol: three months of daily closes. config.stocks = [{symbol: "V3AA.DE", name: "Vanguard ESG Global All Cap"}],
// the symbol as Yahoo writes it (with the exchange: .DE Xetra, .L London). Per symbol: the change since the
// last close and over the three months, and those three months as a line. Every 15 min while live.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define FETCH_MS 900000
#define MAX_STOCKS 6
#define DAYS 270 // a year of trading days
#define Q 63     // of them in three months

struct Stock { char name[48], cur[5]; float price, prev, first, half, year, y3, close[DAYS]; int n; bool ok; };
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
    http.begin(tls, "https://query1.finance.yahoo.com/v8/finance/chart/" + sym + "?range=1y&interval=1d");
    http.setUserAgent("Mozilla/5.0"); // without one: 429
    http.setTimeout(8000);
    int code = http.GET();
    String body = code == 200 ? http.getString() : "";
    netResult(code == 200);
    http.end();
    JsonDocument doc, filter; // a year is 25 kB with all its columns
    filter["chart"]["result"][0]["meta"]["currency"] = true, filter["chart"]["result"][0]["meta"]["regularMarketPrice"] = true;
    filter["chart"]["result"][0]["indicators"]["quote"][0]["close"] = true;
    if (code != 200 || deserializeJson(doc, body, DeserializationOption::Filter(filter))) { Serial.printf("stocks %s -> %d\n", sym.c_str(), code); continue; }
    JsonObjectConst r = doc["chart"]["result"][0];
    k.n = 0;
    for (JsonVariantConst v : r["indicators"]["quote"][0]["close"].as<JsonArrayConst>())
      if (!v.isNull() && k.n < DAYS) k.close[k.n++] = v | 0.0f; // a day without trade is null
    if (k.n < 2) continue;
    snprintf(k.cur, sizeof(k.cur), "%s", r["meta"]["currency"] | "");
    k.price = r["meta"]["regularMarketPrice"] | k.close[k.n - 1];
    k.close[k.n - 1] = k.price;
    // what it closed at three and six months and a year ago; the line shows the last three months
    k.prev = k.close[k.n - 2], k.year = k.n >= 240 ? k.close[0] : 0, k.half = k.n > 2 * Q ? k.close[k.n - 1 - 2 * Q] : 0, k.first = k.n > Q ? k.close[k.n - 1 - Q] : 0; // 0: the fund is younger than that
    if (k.n > Q + 1) memmove(k.close, k.close + k.n - 1 - Q, (Q + 1) * sizeof(float)), k.n = Q + 1;
    // three years ago: a second, small call (monthly closes); a younger fund has no such figure
    k.y3 = 0;
    http.begin(tls, "https://query1.finance.yahoo.com/v8/finance/chart/" + sym + "?range=3y&interval=1mo");
    http.setUserAgent("Mozilla/5.0");
    http.setTimeout(8000);
    code = http.GET();
    body = code == 200 ? http.getString() : "";
    netResult(code == 200);
    http.end();
    JsonDocument old;
    if (code == 200 && !deserializeJson(old, body, DeserializationOption::Filter(filter))) {
      JsonArrayConst c = old["chart"]["result"][0]["indicators"]["quote"][0]["close"];
      for (JsonVariantConst v : c)
        if (!v.isNull()) { k.y3 = c.size() >= 35 ? v | 0.0f : 0; break; }
    }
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
  // Two funds in a narrow column: side by side, no line ("genau neben dem bestehenden, entferne den Chart"). The name on
  // two lines (a "\n" in config.stocks[].name says where), the day's figure, then a row per span: its name once, at the left
  if (count == 2 && w < 260 && stocks[0].ok && stocks[1].ok) {
    // A table: the first fund's name and figure at the left edge, the second one's at the right edge; below, a row
    // per span: its name once at the left, a column of figures per fund, right-aligned. Nothing is ever cut ("das geht
    // gar nicht"): the day's figures take the biggest size in which both fit side by side
    const char *const span[4] = {L("3 months", "3 Monate"), L("6 months", "6 Monate"), L("1 year", "1 Jahr"), L("3 years", "3 Jahre")};
    const int lh = cap(6) + 4, nh = cap(6) + 5;
    auto right = [&](const char *t, int f, int edge, int yy) { text(t, f, edge - textW(t, f), yy, textW(t, f) + 2); };
    const String day[2] = {pct(stocks[0].price, stocks[0].prev), pct(stocks[1].price, stocks[1].prev)};
    int df = 3;
    while (df > 0 && textW(day[0].c_str(), df) + 10 + textW(day[1].c_str(), df) > w) df--;
    for (int s2 = 0; s2 < 2; s2++) {
      String name = stocks[s2].name;
      const int nl = name.indexOf('\n');
      const String l1 = nl < 0 ? name : name.substring(0, nl), l2 = nl < 0 ? String() : name.substring(nl + 1);
      if (s2) right(l1.c_str(), 6, x + w, y), right(l2.c_str(), 6, x + w, y + nh), right(day[1].c_str(), df, x + w, y + 2 * nh + 3);
      else text(l1.c_str(), 6, x, y, w), text(l2.c_str(), 6, x, y + nh, w), text(day[0].c_str(), df, x, y + 2 * nh + 3, w);
    }
    { // a fine line between the two funds: their names nearly touch ("das G von ESG und das V von Vanguard")
      int wide[2];
      for (int s2 = 0; s2 < 2; s2++) {
        String name = stocks[s2].name;
        const int nl = name.indexOf('\n');
        wide[s2] = max(textW(day[s2].c_str(), df), nl < 0 ? textW(name.c_str(), 6) : max(textW(name.substring(0, nl).c_str(), 6), textW(name.substring(nl + 1).c_str(), 6)));
      }
      epd.fillRect(x + wide[0] + (w - wide[0] - wide[1]) / 2, y - 1, 1, 2 * nh + 3 + cap(df) + 2, ink);
    }
    y += 2 * nh + 3 + cap(df) + 8;
    int labelW = 0, valW = textW("-", 6);
    for (int j = 0; j < 4; j++) {
      const float a = j == 0 ? stocks[0].first : j == 1 ? stocks[0].half : j == 2 ? stocks[0].year : stocks[0].y3;
      const float b = j == 0 ? stocks[1].first : j == 1 ? stocks[1].half : j == 2 ? stocks[1].year : stocks[1].y3;
      if (a <= 0 && b <= 0) continue;
      labelW = max(labelW, textW(span[j], 6));
      if (a > 0) valW = max(valW, textW(pct(stocks[0].price, a).c_str(), 6));
    }
    const int xa = x + labelW + 10 + valW; // the first fund's figures end here
    for (int j = 0; j < 4; j++) {
      const float a = j == 0 ? stocks[0].first : j == 1 ? stocks[0].half : j == 2 ? stocks[0].year : stocks[0].y3;
      const float b = j == 0 ? stocks[1].first : j == 1 ? stocks[1].half : j == 2 ? stocks[1].year : stocks[1].y3;
      if (a <= 0 && b <= 0) continue;
      text(span[j], 6, x, y, labelW + 2);
      right(a > 0 ? pct(stocks[0].price, a).c_str() : "-", 6, xa, y);
      right(b > 0 ? pct(stocks[1].price, b).c_str() : "-", 6, x + w, y);
      y += lh;
    }
    if (cardLook()) partHug = partLevel = true, layEnd(0, 1, y - 4); // the card ends right below the last row ("nach 3 Jahren soll das Fenster sofort aufhören")
    else layEnd(0, 1, reserveH() ? bottom + 2 : y - 3);
    drawFooter();
    show(true);
    return;
  }
  for (int i = 0, shown = 0; i < count; i++) {
    const Stock &k = stocks[i];
    const String day = pct(k.price, k.prev);
    const int nf = textW(k.name, 0) <= w ? 0 : 6, nameLines = wrap(k.name, nf, x, y, w, 2, false), df = textW(day.c_str(), 3) <= w / 2 ? 3 : 2;
    // below the day's figure: three and six months, one and three years, small. A line each, written out ("schreibe 6
    // Monate und 1 Jahr aus"), two on a line where the column is wide enough; close together: the card must not grow
    String rows[4] = {String(L("3 months", "3 Monate")) + " " + pct(k.price, k.first), String(L("6 months", "6 Monate")) + " " + pct(k.price, k.half),
                      String(L("1 year", "1 Jahr")) + " " + pct(k.price, k.year), k.y3 > 0 ? String(L("3 years", "3 Jahre")) + " " + pct(k.price, k.y3) : String()};
    int small = k.y3 > 0 ? 4 : 3;
    if (textW((rows[0] + ", " + rows[1]).c_str(), 6) <= w && textW((rows[2] + ", " + rows[3]).c_str(), 6) <= w)
      rows[0] += ", " + rows[1], rows[1] = rows[2] + (small == 4 ? ", " + rows[3] : String()), small = 2;
    const int lh = cap(6) + 4, nh = nf == 6 ? cap(6) + 5 : lineH(nf);
    const int need = nameLines * nh + (k.ok ? cap(df) + 8 + small * lh - 4 : lineH(6)); // 8: the comma of the big figure hangs below the line
    if (y + need > bottom + (cardLook() ? 12 : 0)) break; // a card has its own air below // whole or not at all
    if (shown++) layRule(0, 1, y - 5);
    y += wrap(k.name, nf, x, y, w, 2) * nh;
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
    for (int j = 0; j < small; j++) text(rows[j].c_str(), 6, x, y + j * lh, w);
    y += small * lh + 8;
  }
  layEnd(0, 1, reserveH() ? bottom + 2 : y - 3); // above another row: at the bottom of its cell, level with its neighbour
  drawFooter();
  show(true);
}

void stocksStart() { // a restart for another layout doesn't fetch again
  if (!stocks) stocks = big<Stock>(MAX_STOCKS);
  static String was; // other funds picked: fetch at once
  String is;
  serializeJson(config["stocks"], is);
  if (is != was) was = is, fetchedAt = 0;
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : 0;
  render();
}

uint32_t stocksTick() {
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : fetchedAt;
  render(); // unchanged frames are skipped
  return 60000;
}
