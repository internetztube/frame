// ORF headlines: the news.ORF.at feed (rss.orf.at/news.xml, ~15 KB RSS 1.0), in its order, which is the
// order on orf.at. All the same size, as many as fit whole. Every 5 min while live, asleep with the wake-up.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define FETCH_MS 300000
#define MAX_ITEMS 24

static String titles[MAX_ITEMS];
static int count = 0;
static uint32_t fetchedAt = 0;
static char stand[6] = ""; // when the feed came in, "20:06"

// the few entities ORF uses; &#NNN; becomes UTF-8
static String unescape(String s) {
  s.replace("&amp;", "&"), s.replace("&quot;", "\""), s.replace("&apos;", "'"), s.replace("&lt;", "<"), s.replace("&gt;", ">");
  for (int i; (i = s.indexOf("&#")) >= 0;) {
    int e = s.indexOf(';', i);
    if (e < 0) break;
    long c = s[i + 2] == 'x' ? strtol(s.c_str() + i + 3, nullptr, 16) : atol(s.c_str() + i + 2);
    char u[4] = "";
    if (c >= 0x80 && c < 0x800) u[0] = 0xC0 | c >> 6, u[1] = 0x80 | (c & 0x3F), u[2] = 0;
    else if (c > 0 && c < 0x80) u[0] = c, u[1] = 0;
    s = s.substring(0, i) + u + s.substring(e + 1);
  }
  return s;
}

static bool fetch() {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, "https://rss.orf.at/news.xml");
  http.setTimeout(8000);
  int code = http.GET();
  String xml = code == 200 ? http.getString() : "";
  netResult(code == 200);
  http.end();
  if (code != 200) return Serial.printf("orf -> %d\n", code), false;
  int n = 0;
  for (int at = 0; n < MAX_ITEMS && (at = xml.indexOf("<item ", at)) >= 0;) {
    int a = xml.indexOf("<title>", at), b = xml.indexOf("</title>", a);
    if (a < 0 || b < 0) break;
    titles[n++] = unescape(xml.substring(a + 7, b));
    at = b;
  }
  if (!n) return false;
  count = n;
  struct tm t;
  if (getLocalTime(&t, 0)) strftime(stand, sizeof(stand), "%H:%M", &t);
  Serial.printf("orf: %d headlines\n", n);
  return true;
}

static void render() {
  int sw = epd._bbep.width, sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  const int margin = 20 + mx, w = sw - 2 * margin, bottom = sh - my - 34; // footer below
  int y = 20 + my, hf = 4;
  text("orf.at", hf, margin, y, w);
  if (stand[0]) text(stand, hf, sw - margin - textW(stand, hf), y, w);
  y += cap(hf) + 18;
  divider(margin, y - 6, w);
  y += 12;
  if (!count) text("Warte auf orf.at ...", 2, margin, y, w);
  for (int i = 0; i < count; i++) {
    int f = 3, lines = 5; // all alike, never cut a headline: a whole one fewer instead
    int used = wrap(titles[i].c_str(), f, margin, y, w, lines, false); // only whole headlines: measure first
    if (y + used * lineH(f) > bottom) break;
    wrap(titles[i].c_str(), f, margin, y, w, lines);
    y += used * lineH(f) + 10;
  }
  drawFooter();
  show(true);
}

void newsStart() {
  fetchedAt = fetch() ? millis() : 0;
  render();
}

uint32_t newsTick() {
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : fetchedAt;
  render(); // unchanged frames are skipped
  return 60000;
}
