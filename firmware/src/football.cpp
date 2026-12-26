// Football: what is on, how the last matches ended and what comes next, per competition. ESPN's site API (no key,
// unofficial): .../soccer/<league>/scoreboard?dates=YYYYMM is a month (350 kB), ?dates=YYYYMMDD a day (for live scores).
// config.football.leagues = ["ita.1", "ger.1", ...] (default: all of LEAGUES), .teams = only these clubs, .nations =
// national teams. Without picked clubs the European cups show only matches of clubs seen in Serie A and the Bundesliga. A month per competition every SCHED_MS, the day every LIVE_MS while one of
// its matches runs; one download per tick, the frame is deaf meanwhile.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define SCHED_MS 3 * 3600000UL
#define RETRY_MS 300000UL
#define LIVE_MS 60000UL
#define PAST_S 21 * 86400L   // results older than that are gone
#define RUNS_S 3 * 3600L     // after kick-off a match counts as running until the feed says it is over
#define MAX_MATCHES 200
#define MAX_CLUBS 64

struct League { const char *id, *name; bool cup; };
static const League LEAGUES[] = {
    {"ita.1", "Serie A", false}, {"ger.1", "Bundesliga", false}, {"ita.2", "Serie B", false},
    {"uefa.champions", "Champions League", true}, {"uefa.europa", "Europa League", true}, {"uefa.europa.conf", "Conference League", true},
    {"nations", "Internationals", false}}; // no competition of its own: the matches of config.football.nations, see fetchNation()
#define NL 7
#define NAT 6
enum { PRE, IN, POST };
struct Match {
  time_t at;
  uint8_t league, state;
  int8_t hs, as;
  char home[20], away[20], note[10]; // note: "67'", "HT" while it runs; "Postponed" instead of a score
};
static Match *matches, *got; // big(): see frame.h
#define GOT 80
static int count = 0;
static uint16_t clubs[MAX_CLUBS]; // German and Italian first division clubs, for the cups
static int nClubs = 0;
static uint32_t schedAt[NL], liveAt[NL];
static bool schedOk[NL], loaded = false;

static bool wanted(int l) {
  if (l == NAT) return config["football"]["nations"].size() > 0;
  JsonArrayConst a = config["football"]["leagues"];
  if (a.isNull()) return true;
  for (JsonVariantConst v : a)
    if (v == LEAGUES[l].id) return true;
  return false;
}

// config.football.teams = ["Inter", "Bayern", ...]: only the matches of these clubs (a part of the name as the panel
// shows it, upper or lower case), in every competition. Without it: all of them
static bool mine(const Match &m) {
  JsonArrayConst a = config["football"]["teams"];
  if (!wanted(m.league)) return false;
  if (a.isNull() || !a.size() || m.league == NAT) return true;
  for (JsonVariantConst v : a) {
    const char *t = v | "";
    if (*t == '=' ? !strcasecmp(m.home, t + 1) || !strcasecmp(m.away, t + 1) : *t && (strcasestr(m.home, t) || strcasestr(m.away, t))) return true; // "=Inter": the whole name, not Inter d'Escaldes
  }
  return false;
}

// "2027-01-03T11:30Z" (UTC) -> time_t, without timegm()
static time_t utc(const char *s) {
  int y, m, d, hh, mm;
  if (sscanf(s, "%d-%d-%dT%d:%d", &y, &m, &d, &hh, &mm) != 5) return 0;
  y -= m <= 2;
  const long era = y / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (era * 146097L + doe - 719468L) * 86400L + hh * 3600L + mm * 60L;
}

// the names as people here say them
static void sayClub(char *out, int n, const char *name) {
  static const char *const DE[][2] = {{"Bayern Munich", "Bayern"}, {"FC Cologne", "K\xC3\xB6ln"}, {"Cologne", "K\xC3\xB6ln"}, {"Nuremberg", "N\xC3\xBCrnberg"},
      {"Inter Milan", "Inter"}, {"AC Milan", "Milan"}, {"Bayer Leverkusen", "Leverkusen"}, {"Borussia Dortmund", "Dortmund"}, {"Eintracht Frankfurt", "Frankfurt"},
      {"Hertha Berlin", "Hertha"}, {"Mainz", "Mainz"}, {"Monchengladbach", "Gladbach"}, {"Dusseldorf", "D\xC3\xBCsseldorf"}, {"Furth", "F\xC3\xBCrth"}};
  for (auto &p : DE)
    if (!strcmp(name, p[0])) name = p[1];
  snprintf(out, n, "%s", name);
}

// one download: a month or a day of a competition. Replaces what it has of that competition from the first match of the download on
static bool fetch(int l, const char *dates) {
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, String("https://site.api.espn.com/apis/site/v2/sports/soccer/") + LEAGUES[l].id + "/scoreboard?dates=" + dates);
  http.setTimeout(10000);
  int code = http.GET();
  String body = code == 200 ? http.getString() : "";
  netResult(code == 200);
  http.end();
  JsonDocument doc, filter;
  JsonObject e = filter["events"][0].to<JsonObject>();
  e["date"] = true, e["status"]["type"]["state"] = true, e["status"]["type"]["shortDetail"] = true;
  JsonObject c = e["competitions"][0]["competitors"][0].to<JsonObject>();
  c["homeAway"] = true, c["score"] = true, c["team"]["id"] = true, c["team"]["shortDisplayName"] = true;
  if (code != 200 || deserializeJson(doc, body, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(40)))
    return Serial.printf("football %s %s -> %d, %u bytes\n", LEAGUES[l].id, dates, code, (unsigned)body.length()), false;
  const time_t now = time(nullptr);
  time_t first = 0, last = 0;
  int n = 0;
  for (JsonObjectConst ev : doc["events"].as<JsonArrayConst>()) {
    Match m = {};
    m.at = utc(ev["date"] | ""), m.league = l, m.hs = m.as = -1;
    const char *state = ev["status"]["type"]["state"] | "pre", *detail = ev["status"]["type"]["shortDetail"] | "";
    m.state = !strcmp(state, "in") ? IN : !strcmp(state, "post") ? POST : PRE;
    if (m.state == IN || (m.state == POST && strncmp(detail, "FT", 2) && strncmp(detail, "AET", 3))) snprintf(m.note, sizeof(m.note), "%s", detail);
    bool ours = !LEAGUES[l].cup || config["football"]["teams"].size() > 0; // picked clubs: mine() decides
    for (JsonObjectConst t : ev["competitions"][0]["competitors"].as<JsonArrayConst>()) {
      const bool home = !strcmp(t["homeAway"] | "", "home");
      const int id = atoi(t["team"]["id"] | "0");
      sayClub(home ? m.home : m.away, sizeof(m.home), t["team"]["shortDisplayName"] | "");
      (home ? m.hs : m.as) = m.state == PRE ? -1 : atoi(t["score"] | "0");
      bool known = false;
      for (int i = 0; i < nClubs; i++) known |= clubs[i] == id;
      if (LEAGUES[l].cup) ours |= known;
      else if (!known && id && nClubs < MAX_CLUBS && l < 2) clubs[nClubs++] = id; // ita.1 and ger.1
    }
    if (!m.at || !m.home[0] || !m.away[0]) continue;
    first = first ? min(first, m.at) : m.at, last = max(last, m.at);
    if (ours && mine(m) && m.at > now - PAST_S && n < GOT) got[n++] = m;
  }
  // out: this competition's matches inside the downloaded span (and whatever got too old), in: what came
  int k = 0;
  for (int i = 0; i < count; i++) {
    const Match &m = matches[i];
    if (m.at <= now - PAST_S || (m.league == l && first && m.at >= first && m.at <= last)) continue;
    matches[k++] = m;
  }
  for (int i = 0; i < n && k < MAX_MATCHES; i++) matches[k++] = got[i];
  count = k;
  Serial.printf("football: %s %s, %d matches, %d in all, %u bytes\n", LEAGUES[l].id, dates, n, count, (unsigned)body.length());
  return true;
}

// National teams: config.football.nations = [474, 481, 162] (ESPN's team ids: Austria, Germany, Italy). A team's own
// schedule over all competitions: .../soccer/all/teams/<id>/schedule = what was (230 kB), ?fixture=true = what comes (16 kB).
// All of them in one go, they replace what is there. ponytail: while one of their matches runs the same downloads
// come every minute; the day's scoreboard of that match's competition (the event's league.slug) would be lighter
static bool fetchNations() {
  static const char *const DE[][2] = {{"Germany", "Deutschland"}, {"Italy", "Italien"}, {"Austria", "\xC3\x96sterreich"}, {"France", "Frankreich"}, {"Spain", "Spanien"},
      {"Belgium", "Belgien"}, {"Netherlands", "Niederlande"}, {"Switzerland", "Schweiz"}, {"Croatia", "Kroatien"}, {"Denmark", "D\xC3\xA4nemark"}, {"Sweden", "Schweden"},
      {"Norway", "Norwegen"}, {"Poland", "Polen"}, {"Hungary", "Ungarn"}, {"Serbia", "Serbien"}, {"Greece", "Griechenland"}, {"Scotland", "Schottland"}, {"Ireland", "Irland"},
      {"Slovenia", "Slowenien"}, {"Slovakia", "Slowakei"}, {"Czechia", "Tschechien"}, {"Romania", "Rum\xC3\xA4nien"}, {"Turkey", "T\xC3\xBCrkei"}, {"T\xC3\xBCrkiye", "T\xC3\xBCrkei"},
      {"Ukraine", "Ukraine"}, {"Finland", "Finnland"}, {"Iceland", "Island"}, {"Bulgaria", "Bulgarien"}, {"Albania", "Albanien"}, {"Brazil", "Brasilien"}, {"Argentina", "Argentinien"}};
  const time_t now = time(nullptr);
  int n = 0;
  bool ok = true;
  for (JsonVariantConst v : config["football"]["nations"].as<JsonArrayConst>())
    for (int fixture = 0; fixture < 2; fixture++) {
      WiFiClientSecure tls;
      tls.setInsecure(); // public read-only data
      HTTPClient http;
      http.begin(tls, String("https://site.api.espn.com/apis/site/v2/sports/soccer/all/teams/") + (v | 0) + "/schedule" + (fixture ? "?fixture=true" : ""));
      http.setTimeout(10000);
      int code = http.GET();
      String body = code == 200 ? http.getString() : "";
      netResult(code == 200);
      http.end();
      JsonDocument doc, filter;
      JsonObject e = filter["events"][0].to<JsonObject>();
      e["date"] = true;
      JsonObject c = e["competitions"][0].to<JsonObject>();
      c["status"]["type"]["state"] = true, c["status"]["type"]["shortDetail"] = true;
      JsonObject t = c["competitors"][0].to<JsonObject>();
      t["homeAway"] = true, t["score"]["displayValue"] = true, t["team"]["shortDisplayName"] = true;
      if (code != 200 || deserializeJson(doc, body, DeserializationOption::Filter(filter), DeserializationOption::NestingLimit(40))) {
        Serial.printf("football nation %d -> %d\n", (int)(v | 0), code), ok = false;
        continue;
      }
      for (JsonObjectConst ev : doc["events"].as<JsonArrayConst>()) {
        Match m = {};
        m.at = utc(ev["date"] | ""), m.league = NAT, m.hs = m.as = -1;
        JsonObjectConst st = ev["competitions"][0]["status"]["type"];
        const char *state = st["state"] | "pre", *detail = st["shortDetail"] | "";
        m.state = !strcmp(state, "in") ? IN : !strcmp(state, "post") ? POST : PRE;
        if (m.state == IN || (m.state == POST && strncmp(detail, "FT", 2) && strncmp(detail, "AET", 3))) snprintf(m.note, sizeof(m.note), "%s", detail);
        for (JsonObjectConst k : ev["competitions"][0]["competitors"].as<JsonArrayConst>()) {
          const bool home = !strcmp(k["homeAway"] | "", "home");
          const char *name = k["team"]["shortDisplayName"] | "";
          if (*L("", "d"))
            for (auto &p : DE)
              if (!strcmp(name, p[0])) name = p[1];
          snprintf(home ? m.home : m.away, sizeof(m.home), "%s", name);
          (home ? m.hs : m.as) = m.state == PRE ? -1 : atoi(k["score"]["displayValue"] | "0");
        }
        bool twice = false; // Germany - Italy is in both teams' lists
        for (int i = 0; i < n; i++) twice |= got[i].at == m.at && !strcmp(got[i].home, m.home);
        if (m.at > now - PAST_S && m.home[0] && m.away[0] && !twice && n < GOT) got[n++] = m;
      }
    }
  if (!ok) return false;
  int k = 0;
  for (int i = 0; i < count; i++)
    if (matches[i].league != NAT) matches[k++] = matches[i];
  for (int i = 0; i < n && k < MAX_MATCHES; i++) matches[k++] = got[i];
  count = k;
  Serial.printf("football: national teams, %d matches, %d in all\n", n, count);
  return true;
}

static bool running(const Match &m, time_t now) { return m.state == IN || (m.state == PRE && now >= m.at - 600 && now <= m.at + RUNS_S); }

// what is due: one download, true if another one waits
static bool work() {
  struct tm t;
  const time_t now = time(nullptr);
  if (now < 1700000000 || !getLocalTime(&t, 0)) return false; // no clock yet
  char dates[12];
  bool did = false;
  static String was; // other clubs or competitions picked: everything again
  String is;
  serializeJson(config["football"], is);
  if (is != was) was = is, count = 0, memset(schedAt, 0, sizeof(schedAt)), memset(liveAt, 0, sizeof(liveAt));
  for (int l = 0; l < NL; l++) {
    if (!wanted(l) && !(l < 2 && !config["football"]["teams"].size())) continue; // the two first divisions: the cups need their clubs (not with picked clubs)
    const bool sched = !schedAt[l] || millis() - schedAt[l] >= (schedOk[l] ? SCHED_MS : RETRY_MS);
    bool live = false;
    int ahead = 0;
    for (int i = 0; i < count; i++) live |= matches[i].league == l && running(matches[i], now) && mine(matches[i]), ahead += matches[i].league == l && matches[i].at > now;
    live &= !liveAt[l] || millis() - liveAt[l] >= LIVE_MS;
    if (!sched && !live) continue;
    if (did) return true;
    did = true;
    if (l == NAT) schedOk[l] = fetchNations(), schedAt[l] = liveAt[l] = millis() | 1;
    else if (sched) {
      strftime(dates, sizeof(dates), "%Y%m", &t);
      schedOk[l] = fetch(l, dates), schedAt[l] = millis() | 1;
      ahead = 0;
      for (int i = 0; i < count; i++) ahead += matches[i].league == l && matches[i].at > now;
      if (schedOk[l] && t.tm_mday <= 21) { // the last results are in the month before
        struct tm n = t;
        n.tm_mday = 1, n.tm_mon--, mktime(&n);
        strftime(dates, sizeof(dates), "%Y%m", &n);
        fetch(l, dates);
      }
      if (schedOk[l] && ahead < 4) { // the month is nearly over (or a winter break): the next one too
        struct tm n = t;
        n.tm_mday = 1, n.tm_mon++, mktime(&n);
        strftime(dates, sizeof(dates), "%Y%m", &n);
        fetch(l, dates);
      }
    } else {
      strftime(dates, sizeof(dates), "%Y%m%d", &t);
      fetch(l, dates), liveAt[l] = millis() | 1;
    }
  }
  loaded = true;
  return false;
}

// "heute", "morgen", "Sa 03.01."
static String dayOf(const Match &m, const struct tm &now) {
  struct tm t;
  localtime_r(&m.at, &t);
  static const char *const DAY[][7] = {{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"}, {"So", "Mo", "Di", "Mi", "Do", "Fr", "Sa"}};
  const int days = (t.tm_year - now.tm_year) * 365 + t.tm_yday - now.tm_yday;
  if (days == 0) return L("today", "heute");
  if (days == 1) return L("tomorrow", "morgen");
  if (days == -1) return L("yesterday", "gestern");
  char d[16];
  snprintf(d, sizeof(d), "%s %02d.%02d.", DAY[*L("", "d") ? 1 : 0][t.tm_wday], t.tm_mday, t.tm_mon + 1);
  return d;
}

// One list of all competitions, by time: the day once at the left, kick-off (or the minute, white on black, while it
// runs), the competition as a small sign, the match, the score at the right edge. Small type: "all in one big list"
static void render() {
  const char *const TAG[NL] = {"SA", "BL", "SB", "CL", "EL", "ECL", *L("", "d") ? "LS" : "INT"}; // LS: Länderspiel
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int x, w, lx, lw;
  laySpan(0, 1, x, w, lx, lw);
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND;
  int f = 0, rh = cap(0) + 9; // the readable size where the picked matches fit, the small one where they do not ("alles viel zu klein")
  const time_t now = time(nullptr);
  struct tm tn;
  localtime_r(&now, &tn);
  int y = my, live = 0;
  for (int i = 0; i < count; i++) live += matches[i].state == IN && mine(matches[i]);
  char head[16] = "";
  if (live && !asleep) snprintf(head, sizeof(head), "%d live", live);
  y += layBar(0, 1, y, L("Football", "Fu\xC3\x9F" "ball"), head) + 1;
  // what runs, the next config.football.next (5) matches and the last config.football.past (5) results, over all
  // competitions ("the last five and the coming five, nothing later"); too little height: the farthest ones go
  static int16_t rows[64], next[MAX_MATCHES], past[MAX_MATCHES];
  const int room = 64; // cut to the height below, once the size is known
  int n = 0, b = 0, c = 0;
  for (int i = 0; i < count; i++) {
    const Match &m = matches[i];
    if (!mine(m)) continue;
    if (m.state == IN) { if (n < room) rows[n++] = i; }
    else if (m.state == PRE && m.at > now - RUNS_S) next[b++] = i;
    else if (m.state == POST) past[c++] = i;
  }
  std::sort(next, next + b, [](int16_t p, int16_t q) { return matches[p].at < matches[q].at; });
  std::sort(past, past + c, [](int16_t p, int16_t q) { return matches[p].at > matches[q].at; });
  const int nb = b, nc = c;
  b = constrain((int)(config["football"]["next"] | 5), 0, b), c = constrain((int)(config["football"]["past"] | 5), 0, c); // a negative setting must not become an index
  // config.football.always = ["Inter", "Bayern"]: their next match and their last result are there in any case
  for (JsonVariantConst v : config["football"]["always"].as<JsonArrayConst>()) {
    const char *t = v | "";
    auto has = [&](int i) { return *t == '=' ? !strcasecmp(matches[i].home, t + 1) || !strcasecmp(matches[i].away, t + 1) : strcasestr(matches[i].home, t) || strcasestr(matches[i].away, t); };
    auto add = [&](int16_t *list, int shown, int all) {
      for (int i = 0; i < all; i++)
        if (has(list[i])) {
          bool in = i < shown;
          for (int k = 0; k < n; k++) in |= rows[k] == list[i];
          if (!in && n < room) rows[n++] = list[i];
          return;
        }
    };
    if (*t) add(next, b, nb), add(past, c, nc);
  }
  // config.football.split, a wide part: results (and what runs) left, what comes right ("die bereits stattgefundenen
  // Spiele links und die künftigen rechts"), the day of a coming match on a line of its own
  if ((config["football"]["split"] | false) && w >= 260) {
    static int16_t left[32], right[32];
    int nl = 0, nr = 0;
    for (int i = 0; i < n; i++) { // live ones and the "always" clubs; rows[] holds up to 64, these two 32 each
      if (matches[rows[i]].state == PRE) { if (nr < 32) right[nr++] = rows[i]; }
      else if (nl < 32) left[nl++] = rows[i];
    }
    const int live0 = nl;
    for (int i = 0; i < c && nl < 32; i++) left[nl++] = past[i];
    for (int i = 0; i < b && nr < 32; i++) right[nr++] = next[i];
    std::sort(left + live0, left + nl, [](int16_t p, int16_t q) { return matches[p].at > matches[q].at; }); // ponytail: an "always" result may be in twice if it is also among the last ones; add() checks rows only
    nl = std::unique(left, left + nl) - left;
    std::sort(right, right + nr, [](int16_t p, int16_t q) { return matches[p].at < matches[q].at; });
    nr = std::unique(right, right + nr) - right;
    f = 6, rh = cap(6) + 8; // always the small size: big type left long matches small beside it, and the free rows fill up anyway
    const int fit = max(0, (bottom - y) / rh);
    nl = min(nl, fit), nr = min(nr, fit);
    // room left: older results and later matches fill it ("unten sind noch Zeilen frei")
    for (int i = c; i < nc && nl < min(fit, 32); i++)
      if (std::find(left, left + nl, past[i]) == left + nl) left[nl++] = past[i];
    for (int i = b; i < nb && nr < min(fit, 32); i++)
      if (std::find(right, right + nr, next[i]) == right + nr) right[nr++] = next[i];
    std::sort(left + min(live0, nl), left + nl, [](int16_t p, int16_t q) { return matches[p].at > matches[q].at; });
    std::sort(right, right + nr, [](int16_t p, int16_t q) { return matches[p].at < matches[q].at; });
    const int cw = (w - 16) / 2, rx = x + w - cw;
    auto game = [&](const Match &m, int gx, int gy, int gw) { // a match whole: a size smaller before a name is cut
      char g[48];
      snprintf(g, sizeof(g), "%s - %s", m.home, m.away);
      text(g, textW(g, f) <= gw ? f : 6, gx, gy, gw);
    };
    const int top = y;
    for (int i = 0, ly = y; i < nl; i++, ly += rh) {
      const Match &m = matches[left[i]];
      char score[12];
      if (m.state == POST && m.note[0]) snprintf(score, sizeof(score), "%s", !strncmp(m.note, "Post", 4) ? L("postp.", "verl.") : !strncmp(m.note, "Canc", 4) ? L("canc.", "abg.") : m.note);
      else snprintf(score, sizeof(score), "%d:%d", m.hs, m.as);
      const int sw = textW(score, f) + 6;
      if (m.state == IN && !asleep) { // this one runs: its score white on black
        epd.fillRect(x + cw - sw - 1, ly + 2, sw + 1, rh - 3, BBEP_BLACK);
        ink = BBEP_WHITE, tabular(score, f, x + cw - 3, ly + 4), ink = BBEP_BLACK;
      } else tabular(score, f, x + cw, ly + 4);
      game(m, x, ly + 4, cw - sw - 4);
    }
    int ry = y;
    for (int i = 0; i < nr; i++, ry += rh) { // the day small in brackets behind the match ("keine eigene Zeile für das Datum")
      const Match &m = matches[right[i]];
      char g[48];
      snprintf(g, sizeof(g), "%s - %s", m.home, m.away);
      String day = "(" + dayOf(m, tn) + ")";
      if (textW(g, f) + 6 + textW(day.c_str(), 6) > cw - 4 && day.indexOf(' ') > 0) day = "(" + day.substring(day.indexOf(' ') + 1); // too wide: the date without its weekday
      const int gf = textW(g, f) + 6 + textW(day.c_str(), 6) <= cw - 4 ? f : 6;
      text(g, gf, rx, ry + 4, cw);
      text(day.c_str(), 6, rx + textW(g, gf) + 6, ry + 4 + (cap(gf) - cap(6)) / 2, cw);
    }
    y = max(y + nl * rh, ry);
    if (nl || nr) epd.fillRect(x + cw + 8, top + 2, 1, y - top - 2, BBEP_BLACK);
    else text(loaded ? L("No matches", "Keine Spiele") : L("Loading the matches ...", "Lade die Spiele ..."), 0, x, y + 5, w), y += lineH(0) + 5;
    layEnd(0, 1, y + 1);
    drawFooter();
    show(true);
    return;
  }
  for (int i = 0; i < max(b, c); i++) {
    if (i < b && n < room) rows[n++] = next[i];
    if (i < c && n < room) rows[n++] = past[i];
  }
  if (n > (bottom - y) / rh) f = 6, rh = cap(6) + 8;
  n = min(n, max(0, (bottom - y) / rh)); // the last ones in are the farthest
  std::sort(rows, rows + n, [](int16_t p, int16_t q) { return matches[p].at != matches[q].at ? matches[p].at < matches[q].at : matches[p].league != matches[q].league ? matches[p].league < matches[q].league : p < q; });
  // a narrow column (half the screen): no room for the day beside a match, so the day gets a line of its own and
  // the list loses matches from both ends until days and matches fit
  const bool narrow = w < 260;
  // config.football.pastDays false: results without their day ("bei den vergangenen Spielen benötige ich nicht das Datum")
  const bool pastDays = config["football"]["pastDays"] | true;
  auto dayFor = [&](const Match &m) { return m.state == POST && !pastDays ? String() : dayOf(m, tn); };
  auto days = [&](int from, int n) {
    int d = 0;
    String last;
    for (int i = from; i < from + n; i++)
      if (String day = dayFor(matches[rows[i]]); day != last) d += day.length() > 0, last = day;
    return d;
  };
  int from = 0;
  for (bool end = true; narrow && n > 1 && n + days(from, n) > (bottom - y) / rh; end = !end) end ? n-- : (from++, n--);
  if (from) memmove(rows, rows + from, n * sizeof(rows[0]));
  int dayW = narrow ? -10 : 0;
  for (int i = 0; i < n && !narrow; i++) dayW = max(dayW, textW(dayFor(matches[rows[i]]).c_str(), f));
  // config.football.tags false: no sign for the competition ("irrelevant für mich")
  const bool tags = config["football"]["tags"] | true;
  // config.football.times false: no kick-off times ("benötige ich nicht"); the column stays while a match runs, for its minute
  bool times = config["football"]["times"] | true;
  for (int i = 0; i < n; i++) times |= matches[rows[i]].state == IN;
  const int timeW = times ? textW("00:00", f) : -8, tagW = tags ? textW("ECL", f) + 8 : 0, tx = x + dayW + 10, gx = tx + timeW + 8, nx = gx + (tags ? tagW + 8 : 0);
  int gameW = 0; // the scores stand right behind the longest match, not at the far edge ("nicht so weit rechts")
  for (int i = 0; i < n; i++)
    if (matches[rows[i]].state != PRE) gameW = max(gameW, textW((String(matches[rows[i]].home) + " - " + matches[rows[i]].away).c_str(), f));
  const int sx = min(x + w, nx + gameW + 8 + textW("0:0", f));
  String shown;
  for (int i = 0; i < n; i++) {
    const Match &m = matches[rows[i]];
    const String day = dayFor(m);
    int ty = y + 4;
    if (day != shown) { // a new day: its name once, a line above it
      if (i) layRule(0, 1, y);
      text(day.c_str(), f, x, ty, narrow ? w : dayW), shown = day;
      if (narrow && day.length()) y += rh, ty += rh;
    }
    struct tm t;
    localtime_r(&m.at, &t);
    char clock[10] = "", score[12] = "";
    if (m.state == PRE && !(config["football"]["times"] | true)) ;
    else if (m.state == PRE) snprintf(clock, sizeof(clock), "%02d:%02d", t.tm_hour, t.tm_min);
    else if (m.state == IN) snprintf(clock, sizeof(clock), "%s", asleep ? "live" : !strcmp(m.note, "HT") ? L("HT", "HZ") : m.note);
    if (m.state == IN && !asleep) { // the minute white on black: this one runs
      epd.fillRect(tx - 2, y + 2, timeW + 4, rh - 3, BBEP_BLACK);
      ink = BBEP_WHITE, text(clock, f, tx, ty, timeW), ink = BBEP_BLACK;
    } else if (*clock) tabular(clock, f, tx + timeW, ty);
    if (tags) {
      epd.drawRect(gx, y + 2, tagW, rh - 3, BBEP_BLACK); // the competition: a small sign, the same place in every row
      text(TAG[m.league], f, gx + (tagW - textW(TAG[m.league], f)) / 2, ty, tagW);
    }
    if (m.state == POST && m.note[0]) snprintf(score, sizeof(score), "%s", !strncmp(m.note, "Post", 4) ? L("postp.", "verl.") : !strncmp(m.note, "Canc", 4) ? L("canc.", "abg.") : m.note);
    else if (m.state != PRE) snprintf(score, sizeof(score), "%d:%d", m.hs, m.as);
    const int sw = *score ? tabular(score, f, strlen(score) > 5 ? x + w : sx, ty) + 8 : 0;
    char game[48];
    snprintf(game, sizeof(game), "%s - %s", m.home, m.away);
    text(game, f, nx, ty, (strlen(score) > 5 ? x + w : sx) - sw - nx);
    y += rh;
  }
  if (!n) text(loaded ? L("No matches", "Keine Spiele") : L("Loading the matches ...", "Lade die Spiele ..."), 0, x, y + 5, w), y += lineH(0) + 5;
  layEnd(0, 1, y + 1);
  drawFooter();
  show(true);
}

void footballStart() {
  if (!matches) matches = big<Match>(MAX_MATCHES), got = big<Match>(GOT);
  render();
} // the downloads are big: they come with the ticks, one at a time

uint32_t footballTick() {
  bool more = work();
  while (more && asleep) more = work(); // nobody waits for the frame: all that is due
  render();                             // unchanged frames are skipped
  if (more) return 500;
  const time_t now = time(nullptr);
  for (int i = 0; i < count; i++)
    if (running(matches[i], now) && mine(matches[i])) return 20000;
  return 60000;
}
