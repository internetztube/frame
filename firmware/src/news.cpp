// ORF headlines: orf.at's front page itself (75 kB of HTML, no feed: the RSS has other stories in another order).
// First the top stories (the pictures at the top), then the ticker below them, in the page's order. All the same
// size, as many as fit whole. Every 5 min while live, asleep with the wake-up.
#include <functional>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define FETCH_MS 60000 // "gerne jede Minute"
#define MAX_ITEMS 24
#define FEED_ITEMS 12 // of a feed: its stories are long, the download stops there
#define MAX_SOURCES 4

// config.news.sources = ["oe1", "standard", "orf", "https://...a feed"]: several under each other, each with its own bar
// and as many whole headlines as its share of the height holds. Without it: config.news.feed, or orf.at
struct Source { String id, name, titles[MAX_ITEMS]; int count = 0; uint32_t fetchedAt = 0; char stand[6] = ""; };
static Source sources[MAX_SOURCES];
static int nSources = 0;
static Source *into = sources; // the source the fetch functions fill
#define titles into->titles
#define count into->count

// the few entities ORF uses; &#NNN; becomes UTF-8
static String unescape(String s) {
  s.replace("&amp;", "&"), s.replace("&quot;", "\""), s.replace("&apos;", "'"), s.replace("&lt;", "<"), s.replace("&gt;", ">");
  for (int i; (i = s.indexOf("&#")) >= 0;) {
    int e = s.indexOf(';', i);
    if (e < 0) break;
    long c = s[i + 2] == 'x' ? strtol(s.c_str() + i + 3, nullptr, 16) : atol(s.c_str() + i + 2);
    char u[4] = "";
    if (c >= 0x800 && c < 0x10000) u[0] = 0xE0 | c >> 12, u[1] = 0x80 | ((c >> 6) & 0x3F), u[2] = 0x80 | (c & 0x3F), u[3] = 0; // curly quotes
    else if (c >= 0x80 && c < 0x800) u[0] = 0xC0 | c >> 6, u[1] = 0x80 | (c & 0x3F), u[2] = 0;
    else if (c > 0 && c < 0x80) u[0] = c, u[1] = 0;
    s = s.substring(0, i) + u + s.substring(e + 1);
  }
  return s;
}

// what is between the tags, white space and line breaks as single spaces
static String plain(const String &html) {
  String out;
  bool tag = false, space = false;
  for (char c : html) {
    if (c == '<') tag = true, space = true;
    else if (c == '>') tag = false;
    else if (tag) continue;
    else if (c == ' ' || c == '\n' || c == '\r' || c == '\t') space = true;
    else {
      if (space && out.length()) out += ' ';
      space = false, out += c;
    }
  }
  return unescape(out);
}

// every `open` ... `close` after a `mark`, each headline once
static int collect(const String &html, const char *mark, const char *open, const char *close, int n) {
  for (int at = 0; n < MAX_ITEMS && (at = html.indexOf(mark, at)) >= 0;) {
    int a = html.indexOf(open, at), b = html.indexOf(close, a);
    if (a < 0 || b < 0) break;
    String t = plain(html.substring(html.indexOf('>', a) + 1, b));
    bool twice = !t.length();
    for (int i = 0; i < n; i++) twice |= titles[i] == t;
    if (!twice) titles[n++] = t;
    at = b;
  }
  return n;
}

// config.news.feed: an RSS feed instead of orf.at (config.news.name is its title). Feeds are big (Politico: 300 kB
// for 30 stories with their text), so the titles are picked out of the stream and the rest is never kept
static bool fetchFeed(const char *url) {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.useHTTP10(true); // no chunked encoding: the stream is the body
  http.begin(tls, url);
  http.setTimeout(8000);
  int code = http.GET(), n = 0;
  netResult(code == 200);
  if (code == 200) {
    String buf;
    auto &in = http.getStream();
    // with sections picked and a limit: one story of every section among those shown ("immer mindestens eine aus Inland und
    // eine aus Wirtschaft"), so read on (orf.at's feed is small) and remember each story's section
    const int shown = config["news"]["max"] | 0, limit = shown && config["news"]["only"].size() ? MAX_ITEMS : FEED_ITEMS;
    uint8_t sec[MAX_ITEMS] = {};
    int nSec = 0;
    for (uint32_t last = millis(); n < limit && (http.connected() || in.available()) && millis() - last < 8000;) {
      char chunk[512];
      int got = in.available() ? in.readBytes(chunk, min<int>(in.available(), sizeof(chunk))) : 0;
      if (got <= 0) { delay(5); continue; }
      buf.concat(chunk, got), last = millis();
      for (;;) {
        int item = buf.indexOf("<item");
        if (item < 0) { buf.remove(0, max(0, (int)buf.length() - 8)); break; } // a tag may be cut in two
        int a = buf.indexOf("<title>", item), b = a < 0 ? -1 : buf.indexOf("</title>", a);
        if (b < 0) { buf.remove(0, item); break; } // more to come
        // config.news.only = ["Ausland", "Inland", "Wirtschaft"]: only stories of these sections (<dc:subject> or
        // <category>, orf.at: rss.orf.at/news.xml). That needs the whole item first
        JsonArrayConst only = config["news"]["only"];
        if (only.size()) {
          const int end = buf.indexOf("</item>", b);
          if (end < 0) { buf.remove(0, item); break; }
          const String it = buf.substring(b, end);
          bool keep = false;
          nSec = 0;
          for (JsonVariantConst v : only) {
            if (!keep) sec[n] = nSec;
            nSec++;
            keep |= it.indexOf(String("<dc:subject>") + (v | "?") + "<") >= 0 || it.indexOf(String("<category>") + (v | "?") + "<") >= 0;
          }
          if (!keep) { buf.remove(0, end); continue; }
        }
        String t = buf.substring(a + 7, b);
        t.replace("<![CDATA[", ""), t.replace("]]>", "");
        t = plain(t);
        t.replace("\xE2\x80\x99", "'"), t.replace("\xE2\x80\x98", "'"); // the fonts turn curly quotes into "
        if (t.length() && n < limit) titles[n++] = t;
        buf.remove(0, b);
      }
    }
    // a section with no story in the feed (20 stories, on a holiday none from "Inland"): the newest one of that section
    // of orf.at's front page (its ticker is sorted by section and reaches further back), looked up every 5 min
    // (100 kB, and what it adds is older anyway); if that fails its last one seen stays (in RAM)
    static String keptOf[8];
    static uint32_t pageAt = 0;
    bool missing = false;
    for (int j = 0; shown && j < min(nSec, 8); j++) {
      int at = -1;
      for (int i = 0; i < n && at < 0; i++) if (sec[i] == j) at = i;
      if (at >= 0) keptOf[j] = titles[at];
      else missing = true;
    }
    String page;
    if (missing && strstr(url, "rss.orf.at") && (!pageAt || millis() - pageAt >= 290000UL)) {
      http.end(), buf = String(); // one TLS connection at a time
      HTTPClient h2;
      h2.begin(tls, "https://orf.at/");
      h2.setTimeout(8000);
      const int c2 = h2.GET();
      page = c2 == 200 ? h2.getString() : "";
      netResult(c2 == 200);
      h2.end();
      if (c2 == 200) pageAt = millis() | 1;
    }
    for (int j = 0; shown && j < min(nSec, 8); j++) {
      bool has = false;
      for (int i = 0; i < n; i++) has |= sec[i] == j;
      if (has) continue;
      String cls = config["news"]["only"][j] | "";
      cls.toLowerCase();
      cls = "class=\"ticker-ressort " + cls + "\"";
      const int at = page.indexOf(cls), end = at < 0 ? -1 : page.indexOf("class=\"ticker-ressort ", at + 10);
      const int hl = at < 0 ? -1 : page.indexOf("class=\"ticker-story-headline\"", at);
      if (hl >= 0 && (end < 0 || hl < end)) {
        const int a = page.indexOf("<a ", hl), b = a < 0 ? -1 : page.indexOf("</a>", a);
        if (b > 0) keptOf[j] = plain(page.substring(page.indexOf('>', a) + 1, b));
      }
      if (keptOf[j].length() && n < MAX_ITEMS) titles[n] = keptOf[j], sec[n++] = j;
    }
    // config.news.quota = [3, 1, 1]: so many of each section of config.news.only, the newest ones ("3 Außenpolitik, eine
    // Innenpolitik und eine Wirtschaft"); they come first in the feed's order, the others stay behind them as a reserve
    if (JsonArrayConst quota = config["news"]["quota"]; quota.size() && shown) {
      int left[8] = {}, m = 0;
      for (int j = 0; j < 8; j++) left[j] = quota[j] | 0;
      String t2[MAX_ITEMS];
      uint8_t s2[MAX_ITEMS];
      bool pick[MAX_ITEMS] = {};
      for (int i = 0; i < n; i++)
        if (left[sec[i] & 7] > 0) left[sec[i] & 7]--, pick[i] = true;
      for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++)
          if (pick[i] == !pass) t2[m] = titles[i], s2[m++] = sec[i];
      for (int i = 0; i < n; i++) titles[i] = t2[i], sec[i] = s2[i];
    }
    // a section that is not among the first `shown`: its newest story takes the place of the oldest story of a section that has two
    // among the first config.news.min of them, when that is fewer: a headline over two lines leaves room for one fewer
    const int win = min<int>(shown, config["news"]["min"] | shown);
    for (int j = 0; win && j < nSec && n > win; j++) {
      int have[8] = {}, from = -1;
      for (int i = 0; i < win; i++) have[sec[i] & 7]++;
      for (int i = win; i < n && from < 0; i++) if (sec[i] == j) from = i;
      if (have[j & 7] || from < 0) continue;
      for (int i = win - 1; i >= 0; i--)
        if (have[sec[i] & 7] > 1) { std::swap(titles[i], titles[from]), std::swap(sec[i], sec[from]); break; } // swapped, not lost: it may still be the fifth
    }
  }
  http.end();
  if (!n) return Serial.printf("feed -> %d, no titles\n", code), false;
  count = n;
  Serial.printf("feed: %d headlines\n", n);
  return true;
}

static bool fetchOrf() {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, "https://orf.at/");
  http.setTimeout(8000);
  int code = http.GET();
  String html = code == 200 ? http.getString() : "";
  netResult(code == 200);
  http.end();
  if (code != 200) return Serial.printf("orf -> %d\n", code), false;
  int n = collect(html, "oon-grid-texts-container-mobile", "<h1", "</h1>", 0); // the top stories
  n = collect(html, "class=\"ticker-story-headline\"", "<a ", "</a>", n);
  if (!n) return false;
  count = n;
  Serial.printf("orf: %d headlines\n", n);
  return true;
}

// Ö1's journals: what the latest one opened with (Frühjournal at 6, Morgenjournal at 7 ...). ORF's audio API, no key:
// the day's programme (100 kB), then that broadcast with its stories (8 kB)
static bool fetchOe1() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return false;
  for (int back = 0; back < 2; back++, t.tm_mday--, mktime(&t)) { // nothing yet today: yesterday's last
    char day[12];
    strftime(day, sizeof(day), "%Y%m%d", &t);
    WiFiClientSecure tls;
    tls.setInsecure(); // public read-only data
    HTTPClient http;
    http.begin(tls, String("https://audioapi.orf.at/oe1/api/json/4.0/broadcasts/") + day);
    http.setTimeout(8000);
    int code = http.GET();
    String body = code == 200 ? http.getString() : "";
    netResult(code == 200);
    http.end();
    JsonDocument list, filter;
    filter[0]["title"] = true, filter[0]["href"] = true, filter[0]["niceTimeISO"] = true;
    if (code != 200 || deserializeJson(list, body, DeserializationOption::Filter(filter))) return Serial.printf("oe1 -> %d\n", code), false;
    JsonArrayConst all = list.as<JsonArrayConst>();
    for (int i = (int)all.size() - 1, tried = 0; i >= 0 && tried < 3; i--) {
      const char *title = all[i]["title"] | "", *href = all[i]["href"] | "", *at = all[i]["niceTimeISO"] | "";
      if (!strstr(title, "ournal") || strncmp(href, "https://audioapi.orf.at/", 24) || strlen(at) < 16) continue;
      tried++; // one that has not been on yet has no stories
      http.begin(tls, href);
      http.setTimeout(8000);
      code = http.GET();
      body = code == 200 ? http.getString() : "";
      netResult(code == 200);
      http.end();
      JsonDocument doc, f2;
      f2["items"][0]["title"] = true;
      if (code != 200 || deserializeJson(doc, body, DeserializationOption::Filter(f2))) continue;
      int n = 0;
      for (JsonObjectConst it : doc["items"].as<JsonArrayConst>()) {
        String s = it["title"] | "";
        s.trim();
        if (s.length() && !s.startsWith("Wetter") && n < FEED_ITEMS) titles[n++] = s;
      }
      if (n < 2) continue;
      count = n;
      String name = title;
      name.replace("\xC3\x96" "1 ", ""); // "Ö1 Morgenjournal": the bar is short
      into->name = name;
      snprintf(into->stand, sizeof(into->stand), "%.5s", at + 11);
      Serial.printf("oe1: %s %s, %d stories\n", title, into->stand, n);
      return true;
    }
  }
  return false;
}

// A page as a stream: `eat` gets what has come so far, takes out what it has read and says true when it has enough.
// Pages of 300 kB never fit the heap whole
static bool scan(const String &url, std::function<bool(String &)> eat) {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.useHTTP10(true); // no chunked encoding: the stream is the body
  http.begin(tls, url);
  http.setTimeout(8000);
  const int code = http.GET();
  netResult(code == 200);
  bool done = false;
  if (code == 200) {
    String buf;
    auto &in = http.getStream();
    for (uint32_t last = millis(); !done && (http.connected() || in.available()) && millis() - last < 8000;) {
      char chunk[512];
      int got = in.available() ? in.readBytes(chunk, min<int>(in.available(), sizeof(chunk))) : 0;
      if (got <= 0) { delay(5); continue; }
      buf.concat(chunk, got), last = millis();
      done = eat(buf);
      if (buf.length() > 4000) buf.remove(0, buf.length() - 400); // nothing found in it: keep the end, a match may be cut in two
    }
  } else Serial.printf("news: %s -> %d\n", url.c_str(), code);
  http.end();
  return done;
}

// Source "playbook": POLITICO's Brussels Playbook, the morning newsletter, as five lines: the title of the latest issue
// and its first topics (the paragraphs that open with bold capitals, "FRANCE TO VOTE EARLIER:"). Its feed answers 403
// to a program, the pages don't: the list for the latest issue's address, then the issue (300 kB each). No summary: that
// would take a language model, so these are the newsletter's own words
static bool fetchPlaybook() {
  const String base = "https://www.politico.eu/newsletter/brussels-playbook/";
  String issue;
  scan(base, [&](String &buf) {
    for (int a = 0; (a = buf.indexOf("/newsletter/brussels-playbook/", a)) >= 0; a += 30) {
      const int b = buf.indexOf('/', a + 30);
      if (b < 0) return buf.remove(0, a), false; // more to come
      const String slug = buf.substring(a + 30, b);
      if (slug.length() > 4 && slug != "feed" && slug != "page" && slug.indexOf('"') < 0 && slug.indexOf('<') < 0) return issue = slug, true;
    }
    return false;
  });
  if (!issue.length()) return Serial.println("playbook: no issue found"), false;
  int n = 0;
  auto add = [&](String t) {
    t = plain(t), t.trim();
    t.replace("\xE2\x80\x99", "'"), t.replace("\xE2\x80\x98", "'"); // the fonts turn curly quotes into "
    if (t.length() && n < 5) titles[n++] = t;
  };
  scan(base + issue + "/", [&](String &buf) {
    if (!n) { // first the page's title, up to " – POLITICO"
      const int a = buf.indexOf("<title>"), b = a < 0 ? -1 : buf.indexOf("</title>", a);
      if (b < 0) return false;
      String t = plain(buf.substring(a + 7, b));
      if (int cut = t.indexOf("POLITICO"); cut > 0) t.remove(cut);
      while (t.length() && (uint8_t)t[t.length() - 1] != ')' && !isalnum((uint8_t)t[t.length() - 1])) t.remove(t.length() - 1); // the dash before it
      add(t), buf.remove(0, b);
    }
    for (int a; (a = buf.indexOf("<p><strong>")) >= 0;) {
      const int b = buf.indexOf("</strong>", a);
      if (b < 0) return buf.remove(0, a), false; // more to come
      String t = plain(buf.substring(a + 11, b));
      t.trim();
      bool caps = t.endsWith(":") && t.length() >= 8 && t.length() <= 60 && !t.startsWith("*") && !t.startsWith("GOOD ");
      for (char c : t) caps &= !(c >= 'a' && c <= 'z');
      if (caps) t.remove(t.length() - 1), add(t);
      buf.remove(0, b);
      if (n >= 5) return true;
    }
    return false;
  });
  Serial.printf("playbook: %s, %d lines\n", issue.c_str(), n);
  if (n < 2) return false;
  count = n;
  return true;
}

static bool fetch(Source &s) {
  into = &s;
  const bool oe1 = s.id == "oe1";
  bool ok = oe1 ? fetchOe1() : s.id == "playbook" ? fetchPlaybook() : s.id == "orf" ? fetchOrf() : fetchFeed(s.id == "standard" ? "https://www.derstandard.at/rss" : s.id.c_str());
  struct tm t;
  if (ok && !oe1 && getLocalTime(&t, 0)) strftime(s.stand, sizeof(s.stand), "%H:%M", &t); // a journal says when it was on
  return ok;
}

// the sources as the settings say, their headlines kept when they stay
static void pickSources() {
  String ids[MAX_SOURCES], names[MAX_SOURCES];
  int n = 0;
  for (JsonVariantConst v : config["news"]["sources"].as<JsonArrayConst>())
    if (n < MAX_SOURCES && v.is<const char *>()) {
      // "playbook@4-13": this source only from 4 to 13 o'clock (a morning newsletter)
      const char *at = strrchr(v.as<const char *>(), '@');
      int from, to;
      struct tm t;
      if (at && sscanf(at, "@%d-%d", &from, &to) == 2 && getLocalTime(&t, 0) && !(from <= to ? t.tm_hour >= from && t.tm_hour < to : t.tm_hour >= from || t.tm_hour < to)) continue;
      ids[n] = v.as<const char *>();
      if (at && at[1] >= '0' && at[1] <= '9') ids[n].remove(at - v.as<const char *>());
      names[n] = ids[n] == "playbook" ? "Politico Playbook" : ids[n].startsWith("http") ? config["news"]["name"] | "News" : ids[n] == "orf" ? "orf.at" : ids[n] == "standard" ? "derStandard.at" : ids[n] == "oe1" ? "\xC3\x96" "1 Journal" : "News", n++;
    }
  if (!n) {
    const char *feed = config["news"]["feed"] | "";
    ids[0] = *feed ? feed : "orf", names[0] = *feed ? config["news"]["name"] | "News" : "orf.at", n = 1;
  }
  bool same = n == nSources;
  for (int i = 0; i < n && same; i++) same = sources[i].id == ids[i];
  if (same) return;
  for (int i = 0; i < n; i++) {
    sources[i].id = ids[i], sources[i].name = names[i], sources[i].fetchedAt = 0, sources[i].stand[0] = 0;
    into = &sources[i], count = 0;
  }
  nSources = n;
}

// fetches what is due, one source at a time (the frame is deaf meanwhile); true: more wait
static bool work(bool all) {
  pickSources();
  bool did = false;
  for (int i = 0; i < nSources; i++) {
    Source &s = sources[i];
    if (s.fetchedAt && millis() - s.fetchedAt < FETCH_MS) continue;
    if (did && !all) return true;
    s.fetchedAt = (fetch(s) || s.fetchedAt ? millis() : millis() - FETCH_MS + 60000) | 1, did = true; // never worked: again in a minute
  }
  return false;
}

// the biggest type in which every word of a headline fits the width (a column of the screen is narrow); -1: none
static int sizeFor(const String &s, int w) {
  for (int f : {1, 0, 6}) {
    bool fits = true;
    for (int a = 0, b; fits && a < (int)s.length(); a = b + 1) {
      b = s.indexOf(' ', a);
      if (b < 0) b = s.length();
      fits = textW(s.substring(a, b).c_str(), f) <= w;
    }
    if (fits) return f;
  }
  return -1;
}

static void render() {
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int margin, w, lx, lw; // the layout system: a bar, rows with rules, a band at the end
  laySpan(0, 1, margin, w, lx, lw);
  const int bottom = sh - my - FOOTER_H - reserveH() - (cardLook() ? CARD_PAD + CARD_GAP - 4 : 8 + BAND); // a card has no band below: its rows go down to the frame
  int y = my;
  const int rank[] = {1, 0, 0, 0, 0, 0, 2}; // sizes 1 > 0 > 6 (Inter 11: "smaller, I want to see more")
  int f = (config["news"]["small"] | false) || nSources > 1 ? ((config["news"]["min"] | 0) && nSources > 1 ? 6 : 0) : 1; // config.news.small: the smaller type, more headlines. All alike: the size the longest word allows; several sources: more of each
  for (int k = 0; k < nSources; k++) {
    into = &sources[k];
    for (int i = 0; i < min<int>(count, config["news"]["max"] | 99); i++) // only those that can be shown decide the size
      if (int s = sizeFor(titles[i], w); s >= 0 && rank[s] > rank[f]) f = s;
  }
  // config.news.min = 5: at least that many whole headlines, in smaller type if it takes that ("mindestens 5 gleichzeitig")
  auto fit = [&](int f) {
    int n = 0, yy = my + 28; // 28: about the bar
    into = &sources[0];
    for (int i = 0; i < count; i++) {
      const int used = wrap(titles[i].c_str(), f, margin, yy, w, 8, false);
      if (yy + (used - 1) * lineH(f) + cap(f) + 3 > bottom) break; // the last line needs its letters, not a whole line of air
      yy += used * lineH(f) + 9, n++;
    }
    return n;
  };
  for (const int want = config["news"]["min"] | 0; nSources == 1 && f != 6 && fit(f) < want;) f = f == 1 ? 0 : 6;
  for (int k = 0; k < nSources; k++) {
    into = &sources[k];
    const int end = y + (bottom - y) / (nSources - k); // its share of what is left
    if (k) y += layEnd(0, 1, y - 7) - 7;
    y += layBar(0, 1, y, into->name.c_str(), into->stand) + 4;
    if (!count) text(L("Waiting for the news ...", "Warte auf die Nachrichten ..."), f, margin, y, w), y += lineH(f) + 9;
    for (int i = 0, shown = 0; i < count; i++) {
      const int lines = 8; // never cut a headline: a whole one fewer instead
      if (sizeFor(titles[i], w) < 0) continue;
      int used = wrap(titles[i].c_str(), f, margin, y, w, lines, false); // only whole headlines: measure first
      if (y + (used - 1) * lineH(f) + cap(f) + 3 > end || shown >= (int)(config["news"]["max"] | 99)) break; // config.news.max: not more than that ("reduziere die Anzahl der Nachrichten auf 5")
      if (shown++) layRule(0, 1, y - 7);
      wrap(titles[i].c_str(), f, margin, y, w, lines);
      y += used * lineH(f) + 9;
    }
  }
  layEnd(0, 1, y - 7);
  drawFooter();
  show(true);
}

// App "brief": POLITICO's Brussels Playbook (fetchPlaybook()) as a part of its own, all day, beside another part: five
// lines in the small type, whole or not at all. Every 30 min, after a failure every 5
static Source pb;
static void briefRender() {
  into = &pb;
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int x, w, lx, lw;
  laySpan(0, 1, x, w, lx, lw);
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND, f = 6, lh = cap(f) + 5;
  int y = my;
  y += layBar(0, 1, y, "Politico Playbook", pb.stand) + 2;
  if (!count) text(L("Loading ...", "Lade ..."), f, x, y, w), y += lh + 7;
  for (int i = 0, shown = 0; i < count; i++) {
    const int used = wrap(titles[i].c_str(), f, x, y, w, 3, false);
    if (y + used * lineH(f) > bottom) break;
    if (shown++) layRule(0, 1, y - 5);
    wrap(titles[i].c_str(), f, x, y, w, 3);
    y += used * lineH(f) + 7;
  }
  layEnd(0, 1, reserveH() ? bottom + 2 : y - 5);
  drawFooter();
  show(true);
}
static void briefWork() {
  into = &pb;
  if (pb.fetchedAt && millis() - pb.fetchedAt < (count ? 1800000UL : 300000UL)) return;
  struct tm t;
  if (fetchPlaybook() && getLocalTime(&t, 0)) strftime(pb.stand, sizeof(pb.stand), "%H:%M", &t);
  pb.fetchedAt = millis() | 1;
}
void briefStart() { briefWork(), briefRender(); }
uint32_t briefTick() { return briefWork(), briefRender(), 60000; }

void newsStart() { // a restart for another layout doesn't fetch again: the frame is deaf meanwhile
  pickSources();
  if (nSources == 1) work(true);
  render();
}

uint32_t newsTick() {
  bool more = work(asleep);
  render(); // unchanged frames are skipped
  return more ? 300 : 60000;
}
