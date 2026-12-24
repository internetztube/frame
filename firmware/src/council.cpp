// EU meetings: the Councils of ministers, European Councils, Eurogroup, Euro summits and international summits of
// today and the next days. The Council's own feeds, one per kind of meeting (the calendar page itself answers 403 to
// anything but a browser): consilium.europa.eu/<lang>/rss/meetings.ashx?cat=<cat>, 11 to 35 kB each, coming meetings
// first. The day is <a10:updated>, the last day only in the link (".../2027/01/21-22/"). config.council.days (3) = how
// far ahead; nothing in that time: the next ones. One feed per tick, all of them again every REFRESH_MS.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define REFRESH_MS 6 * 3600000UL
#define RETRY_MS 300000UL
#define MAX_MEETINGS 40
#define AHEAD_DAYS 120 // later ones are not kept

static const char *const CATS[] = {"euco", "euros", "eurog", "is", "fac", "gac", "ecofin", "jha", "agri", "compet", "envi", "epsco", "eycs", "tte"};
#define NC 14
struct Meeting { int from, to; uint8_t cat; char title[96]; }; // days: year * 372 + (month - 1) * 31 + day - 1
static Meeting *meetings; // big(): see frame.h
static int count = 0, nextCat = 0;
static uint32_t doneAt = 0, failedAt = 0;
static bool loaded = false;
static String lang;

static int dayNo(int y, int m, int d) { return y * 372 + (m - 1) * 31 + d - 1; }
static int today() {
  struct tm t;
  return getLocalTime(&t, 0) ? dayNo(t.tm_year + 1900, t.tm_mon + 1, t.tm_mday) : 0;
}

// what the fonts can't draw, and the entities of a feed
static void tidy(String &s) {
  s.replace("<![CDATA[", ""), s.replace("]]>", ""), s.replace("&amp;", "&"), s.replace("&quot;", "\""), s.replace("&#39;", "'"), s.replace("&apos;", "'");
  s.replace("\xE2\x80\x9E", "\""), s.replace("\xE2\x80\x9C", "\""), s.replace("\xE2\x80\x9D", "\""), s.replace("\xE2\x80\x93", "-"), s.replace("\xC2\xA0", " ");
  s.replace("  ", " "), s.trim();
}

static bool fetch(int c) {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, String("https://www.consilium.europa.eu/") + lang + "/rss/meetings.ashx?cat=" + CATS[c]);
  http.setTimeout(8000);
  int code = http.GET();
  String xml = code == 200 ? http.getString() : "";
  netResult(code == 200);
  http.end();
  if (code != 200) return Serial.printf("council %s -> %d\n", CATS[c], code), false;
  const int now = today();
  int k = 0, n = 0;
  for (int i = 0; i < count; i++)
    if (meetings[i].cat != c) meetings[k++] = meetings[i];
  for (int at = 0; (at = xml.indexOf("<item>", at)) >= 0 && k < MAX_MEETINGS;) {
    const int end = xml.indexOf("</item>", at);
    if (end < 0) break;
    String item = xml.substring(at, end);
    at = end;
    int a = item.indexOf("<title>"), b = item.indexOf("</title>"), u = item.indexOf("<a10:updated>"), l = item.indexOf("<link>"), le = item.indexOf("</link>");
    int y, m, d;
    if (a < 0 || b < 0 || u < 0 || sscanf(item.c_str() + u + 13, "%d-%d-%d", &y, &m, &d) != 3) continue;
    Meeting g = {};
    g.from = g.to = dayNo(y, m, d), g.cat = c;
    if (l >= 0 && le > l) { // ".../21-22/": until the 22nd (of the next month if that is smaller)
      String path = item.substring(l, le);
      int dash = path.lastIndexOf('-'), slash = path.lastIndexOf('/', path.length() - 2);
      if (dash > slash && slash >= 0) {
        int last = atoi(path.c_str() + dash + 1);
        if (last > 0 && last <= 31) g.to = last >= d ? dayNo(y, m, last) : dayNo(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, last);
      }
    }
    if (g.to < now) break; // from here on: the past
    if (g.from > now + AHEAD_DAYS) continue;
    String title = item.substring(a + 7, b);
    tidy(title);
    snprintf(g.title, sizeof(g.title), "%s", title.c_str());
    meetings[k++] = g, n++;
  }
  count = k;
  Serial.printf("council: %s, %d coming, %d in all\n", CATS[c], n, count);
  return true;
}

// one feed if one is due; true: more wait
static bool work() {
  const char *want = *L("", "d") ? "de" : "en";
  if (lang != want) lang = want, nextCat = 0, doneAt = 0, count = 0, loaded = false;
  if (!today()) return false; // no clock yet
  if (nextCat >= NC && millis() - doneAt >= REFRESH_MS) nextCat = 0;
  if (nextCat >= NC || (failedAt && millis() - failedAt < RETRY_MS)) return false;
  if (!fetch(nextCat)) return failedAt = millis() | 1, loaded = true, false;
  failedAt = 0;
  if (++nextCat >= NC) doneAt = millis(), loaded = true;
  return nextCat < NC;
}

// "Mo 25.01." / "21.-22.01." / "heute"
static String when(const Meeting &g, int now) {
  static const char *const DAY[][7] = {{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"}, {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"}};
  char b[24];
  const int d = g.from % 31 + 1, m = g.from / 31 % 12 + 1, y = g.from / 372;
  if (g.to > g.from) return snprintf(b, sizeof(b), "%02d.-%02d.%02d.", d, g.to % 31 + 1, g.to / 31 % 12 + 1), String(b);
  if (g.from == now) return L("today", "heute");
  if (g.from == now + 1) return L("tomorrow", "morgen");
  struct tm t = {};
  t.tm_year = y - 1900, t.tm_mon = m - 1, t.tm_mday = d, t.tm_hour = 12, mktime(&t);
  snprintf(b, sizeof(b), "%s %02d.%02d.", DAY[*L("", "d") ? 1 : 0][t.tm_wday], d, m);
  return b;
}

static void render() {
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int x, w, lx, lw;
  laySpan(0, 1, x, w, lx, lw);
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND, now = today(), days = config["council"]["days"] | 3;
  std::sort(meetings, meetings + count, [](const Meeting &a, const Meeting &b) { return a.from != b.from ? a.from < b.from : a.cat < b.cat; });
  int soon = 0;
  for (int i = 0; i < count; i++) soon += meetings[i].from <= now + days;
  int y = my;
  y += layBar(0, 1, y, L("EU meetings", "EU-Termine"), !count ? nullptr : soon ? L("today and ahead", "heute und danach") : L("next", "kommende")) + 4;
  if (!count) text(!loaded ? L("Loading the meetings ...", "Lade die Termine ...") : L("No meetings ahead", "Keine Termine"), 0, x, y, w), y += lineH(0) + 6;
  const int f = w >= 300 ? 0 : 6;
  int whenW = 0, shown = 0;
  for (int i = 0; i < count; i++)
    if (!soon || meetings[i].from <= now + days) whenW = max(whenW, textW(when(meetings[i], now).c_str(), f));
  const bool beside = whenW + 10 + 140 <= w; // a narrow column: the day above its meeting
  for (int i = 0; i < count; i++) {
    const Meeting &g = meetings[i];
    if (soon && g.from > now + days) break;
    const int tx = beside ? x + whenW + 10 : x, tw = x + w - tx, lines = wrap(g.title, f, tx, y, tw, 3, false);
    const int need = lines * lineH(f) + (beside ? 0 : lineH(f));
    if (y + need > bottom) break; // whole or not at all
    if (shown++) layRule(0, 1, y - 6);
    text(when(g, now).c_str(), f, x, y, beside ? whenW : w);
    if (!beside) y += lineH(f);
    y += wrap(g.title, f, tx, y, tw, 3) * lineH(f) + 8;
  }
  layEnd(0, 1, y - 5);
  drawFooter();
  show(true);
}

void councilStart() {
  if (!meetings) meetings = big<Meeting>(MAX_MEETINGS);
  render();
} // 14 feeds: they come with the ticks, one at a time

uint32_t councilTick() {
  bool more = work();
  while (more && asleep) more = work(); // nobody waits for the frame: all that is due
  render();                             // unchanged frames are skipped
  return more ? 300 : 60000;
}
