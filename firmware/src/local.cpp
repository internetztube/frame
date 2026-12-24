// Waste collection for one place of Marktgemeinde Tuernitz (config.local.place: "Freiland", "Lehenrotte" or "Türnitz";
// config.local.bio false: the household has no bin for Biomüll), from the municipality's
// calendar (tuernitz.gem2go.page; www.tuernitz.gv.at is the same but its certificate is for another name).
// A block per kind of waste with its next dates; where that is too high (sharing the screen with another app): two
// columns of small ones. Today and tomorrow on light grey (black was tried: too heavy).
// Nothing on here has seconds, so asleep looks the same.
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "feeds.h"
#include "frame.h"

#define FETCH_MS (6 * 3600000) // the calendar changes a few times a year
#define CAL_PAGES 6            // 10 dates each, 6 = about 7 months; paper comes every 8 weeks
#define MAX_PICKS 8
#define DATES 6 // per kind of waste

struct Pick {
  char what[48];
  int n;
  struct {
    int d, m;
    long day; // since 1970
  } at[DATES];
};
static Pick picks[MAX_PICKS];
static int nPicks = 0;
static uint32_t fetchedAt = 0;
static const char *const DAY[] = {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"};

static String get(const String &url) {
  WiFiClientSecure tls;
  WiFiClient sock;
  HTTPClient http;
  tls.setInsecure(); // public read-only data
  if (url.startsWith("https")) http.begin(tls, url);
  else http.begin(sock, url);
  http.setTimeout(8000);
  int code = http.GET();
  String body = code == 200 ? http.getString() : "";
  netResult(code == 200);
  http.end();
  if (code != 200) Serial.printf("local: %s -> %d\n", url.c_str(), code);
  return body;
}

static bool fetchWaste() {
  const char *place = config["local"]["place"] | "Freiland";
  static Pick found[MAX_PICKS];
  int n = 0;
  for (int page = 0; page < CAL_PAGES; page++) {
    String html = get(String("https://tuernitz.gem2go.page/system/web/kalender.aspx?detailonr=225070087&typids=225070087&page=") + page);
    if (!html.length()) return false;
    const char *p = html.c_str(), *cell = "<td class=\"td_kal\""; // the rest of the tag differs (an icon in data-label)
    char date[120], cellText[120];
    while (between(p, cell, "</td>", date, sizeof(date)) && between(p, cell, "</td>", cellText, sizeof(cellText))) {
      int d, m, y;
      char *what = afterTag(cellText);
      if (sscanf(afterTag(date), "%d.%d.%d", &d, &m, &y) != 3 || !forPlace(what, place)) continue;
      if (!(config["local"]["bio"] | true) && !strcmp(what, "Biomüll")) continue; // not every household has that bin
      for (const char *tail : {" bzw. ", " werden "}) // "Gelbe Tonne bzw. Sack", "Christbäume werden abgeholt": room for a second date
        if (char *b = strstr(what, tail)) *b = 0;
      for (auto &say : {std::pair{"Biomüll", "Bio"}, {"Christbäume", "Christbaum"}}) // as people say it
        if (!strcmp(what, say.first)) strcpy(what, say.second);
      int k = 0; // its kind, in the order of the first collection
      while (k < n && strncmp(found[k].what, what, sizeof(found[k].what) - 1)) k++;
      if (k == MAX_PICKS) continue;
      if (k == n) found[n++].n = 0, strlcpy(found[k].what, what, sizeof(found[k].what));
      if (found[k].n < DATES) found[k].at[found[k].n++] = {d, m, dayNumber(y, m, d)};
    }
  }
  if (!n) return false;
  memcpy(picks, found, sizeof(picks)), nPicks = n;
  Serial.printf("local: %d kinds of waste for %s\n", n, place);
  return true;
}

static void wasteFetch() {
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetchWaste() ? millis() : 0;
}

static long today(struct tm *t = nullptr) { // 0: no clock yet
  struct tm mine;
  if (!t) t = &mine;
  return getLocalTime(t, 0) ? dayNumber(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday) : 0;
}

// date c of kind i (0: the next one): its text, false if there is none. soon: the next one is today or tomorrow
static bool cell(int i, int c, char *out, size_t size, bool &soon) {
  const Pick &p = picks[i];
  const long now = today();
  int from = 0;
  while (from < p.n && now && p.at[from].day < now) from++; // gone since the last fetch
  if (from + c >= p.n) return false;
  long in = p.at[from].day - now;
  soon = now && in <= 1;
  const auto &a = p.at[from + c];
  if (c) snprintf(out, size, "%02d.%02d.", a.d, a.m);
  else if (soon) strlcpy(out, in ? "Morgen" : "Heute", size);
  else snprintf(out, size, "%s, %02d.%02d.", DAY[(a.day + 4) % 7], a.d, a.m); // 1.1.1970 was a Thursday
  return true;
}

static int kinds() { // with a date to come
  char s[24];
  bool soon;
  int n = 0;
  for (int i = 0; i < nPicks; i++) n += cell(i, 0, s, sizeof(s), soon);
  return n;
}

static void tint(int x, int y, int w, int h) { // light grey, one pixel in four: today and tomorrow. The text stays ink
  for (int j = y + (y & 1); j < y + h; j += 2)
    for (int i = x + (x & 1); i < x + w; i += 2) epd.drawPixel(i, j, ink);
}

static void greyLine(int y) { // 75 % grey, to the panel's edge like every rule here (under the passepartout)
  for (int i = 0; i < epd._bbep.width; i++)
    if ((i & 3) != 3) epd.drawPixel(i, y, ink);
}

#define F 2 // the names in the rows: small, but big enough for older eyes

// The pictogram of a kind, h high, in ink: a wheelie bin (all the same, told apart by what is in them: residual
// waste full, the yellow one grey, paper empty) or a tree. Returns its width
static int icon(const char *what, int x, int y, int h, bool draw = true) {
  const int w = h * 7 / 10;
  if (!draw) return w;
  if (strstr(what, "Christ")) { // three tiers and a trunk
    const int trunk = h / 6, tier = (h - trunk) / 3;
    for (int k = 0; k < 3; k++)
      for (int j = 0; j < tier; j++) {
        int half = (w / 2) * (k + 2) / 4 * (j + 1) / tier;
        epd.fillRect(x + w / 2 - half, y + k * tier + j, 2 * half + 1, 1, ink);
      }
    epd.fillRect(x + w / 2 - w / 12, y + 3 * tier, w / 6 + 1, h - 3 * tier, ink);
    return w;
  }
  const int fill = strstr(what, "Rest") ? 2 : strstr(what, "Gelb") || strstr(what, "Bio") ? 1 : 0;
  const int lid = max(3, h / 8), r = max(3, h / 7), t = h >= 40 ? 3 : 2, top = y + lid + (h >= 40 ? 3 : 1), bot = y + h - r, lean = w / 8, over = max(2, w / 9);
  epd.fillRect(x, y, w, lid, ink); // the lid, a bit wider than the body below
  for (int j = top; j < bot; j++) {
    int in = over + lean * (j - top) / (bot - top), l = x + in, rr = x + w - in; // the lid stands over; narrower towards the wheel
    if (fill == 2 || j >= bot - t) epd.fillRect(l, j, rr - l, 1, ink);
    else {
      epd.fillRect(l, j, t, 1, ink), epd.fillRect(rr - t, j, t, 1, ink);
      for (int i = l + t + ((l + j) & 1); fill == 1 && i < rr - t; i += 2) epd.drawPixel(i, j, ink);
    }
  }
  for (int dy = -r; dy <= r; dy++) { // one wheel, seen from the side
    int half = (int)sqrtf(r * r - dy * dy);
    epd.fillRect(x + over + lean + r - half, bot + dy - 1, 2 * half + 1, 1, ink);
  }
  return w;
}

static int bar(int y) { // the part's head (layout system): "Müll Freiland", the day at the right
  struct tm t;
  char s[24] = "", title[48];
  if (today(&t)) snprintf(s, sizeof(s), "%s, %02d.%02d.", DAY[t.tm_wday], t.tm_mday, t.tm_mon + 1);
  snprintf(title, sizeof(title), "Müll %s", config["local"]["place"] | "Freiland");
  return y + layBar(0, 1, y, title, s) - 7; // the rows start at the bar: a black one would leave a white gap
}

// Two columns like the departure board above it (four in landscape): per kind its bin and name, below them the next
// collections, as many as fit. Whole rows only, down to `bottom`. Returns the y below
static int grid(int y, int bottom) {
  const int n = epd._bbep.width > epd._bbep.height ? 4 : epd._bbep.width < 300 ? 1 : 2; // 1: in a column of the screen
  const int df = 1, gap = 10, ih = cap(F) + 6, off = icon("", 0, 0, ih, false) + 8;
  const int cellH = 9 + cap(F) + 8 + cap(df) + 10;
  char s[24];
  bool soon;
  int k = 0, x, w, lx, lw, nf = F;
  laySpan(0, n, x, w, lx, lw);
  for (int i = 0; i < nPicks; i++) // a size smaller before a name is cut (four columns)
    while (cell(i, 0, s, sizeof(s), soon) && nf > 0 && off + textW(picks[i].what, nf) > w) nf--;
  for (int i = 0; i < nPicks; i++) {
    if (!cell(i, 0, s, sizeof(s), soon)) continue;
    const int cy = y + k / n * cellH;
    if (cy + cellH + 1 + BAND > bottom) break;
    laySpan(k % n, n, x, w, lx, lw);
    if (k % n == 0 && k) greyLine(cy);
    if (soon) tint(lx, cy, lw, cellH);
    if (k % n) epd.fillRect(lx, cy, 1, cellH, ink); // the rule between the columns
    // small type on grey doesn't read: paper behind the two lines
    if (soon) epd.fillRect(x - 4, cy + 4, off + textW(picks[i].what, nf) + 8, cap(F) + 9, paper);
    icon(picks[i].what, x, cy + 9 - 3, ih);
    text(picks[i].what, nf, x + off, cy + 9 + cap(F) - cap(nf), w - off);
    int datesW = 0; // how wide the dates get
    for (int c = 0; c < DATES && cell(i, c, s, sizeof(s), soon); c++) {
      int cw = tabular(s, df, 0, 0, false);
      if (datesW + cw > w) break;
      datesW += cw + gap;
    }
    if (soon) epd.fillRect(x - 4, cy + 4 + cap(F) + 9, datesW - gap + 8, cap(df) + 12, paper);
    for (int c = 0, dx = x; c < DATES && cell(i, c, s, sizeof(s), soon); c++) {
      int cw = tabular(s, df, 0, 0, false);
      if (dx + cw > x + w) break; // whole dates only
      tabular(s, df, dx + cw, cy + 9 + cap(F) + 8);
      dx += cw + gap;
    }
    k++;
  }
  y += (k + n - 1) / n * cellH;
  return y + layEnd(0, 1, y);
}

// --- the app: per kind its bin, its name big and below it the dates, as many as fit in a line. What comes next: bigger
static void render() {
  int sw = epd._bbep.width, sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  const int x = LAY_MARGIN + mx, w = sw - 2 * x, bottom = sh - my - FOOTER_H - reserveH() - 6; // matInset() has 2 mm of air already
  int y = bar(my); // right at the top: matInset() has 2 mm of air already
  if (!nPicks) text("Warte auf tuernitz.gem2go.page ...", 2, x, y + 14, w);
  const int n = kinds(), gap = 18;
  auto inner = [](bool big) { return big ? cap(5) + 14 + cap(3) : cap(4) + 12 + cap(2); };
  const int all = inner(true) + (n - 1) * inner(false);
  if (n && (all + n * 20 > bottom - y || w < 300)) grid(y, bottom + 6); // no room for blocks
  else {
    const int pad = constrain((bottom - y - all) / max(2 * n, 1), 10, 44), col = icon("", 0, 0, inner(true), false); // they share the height, with air up to a point
    char s[24];
    bool soon, first = true, line = false;
    for (int i = 0; i < nPicks; i++) {
      if (!cell(i, 0, s, sizeof(s), soon)) continue;
      const int nf = first ? 5 : 4, df = first ? 3 : 2, ih = inner(first), blockH = pad + ih + pad;
      if (line) greyLine(y);
      if (soon) tint(0, y + 1, sw, blockH - 1);
      line = true;
      const int tx = x + col + 18; // one text column: the smaller pictograms in the middle of the big one's width
      icon(picks[i].what, x + (col - icon("", 0, 0, ih, false)) / 2, y + pad, ih);
      text(picks[i].what, nf, tx, y + pad, x + w - tx);
      for (int c = 0, cx = tx; c < DATES && cell(i, c, s, sizeof(s), soon); c++) {
        int cw = tabular(s, df, 0, 0, false);
        if (cx + cw > x + w) break; // whole dates only
        tabular(s, df, cx + cw, y + pad + ih - cap(df));
        cx += cw + gap;
      }
      y += blockH, first = false;
    }
  }
  drawFooter();
  show(true);
}

void localStart() {
  static String was; // fetch again only for another place: a restart for another layout must be quick
  String now = String(config["local"]["place"] | "Freiland") + (config["local"]["bio"] | true);
  if (now != was) fetchedAt = 0, was = now;
  wasteFetch();
  render();
}

uint32_t localTick() {
  wasteFetch();
  render(); // unchanged frames are skipped
  return 60000;
}
