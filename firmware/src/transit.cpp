// Departure board: next departures for chosen stations, service notices for chosen lines. Departures every 30 s,
// notices every 2 min. Three sources, mixed as you like, the station's number says which. No keys:
//   602xxxxx  Wiener Linien: wienerlinien.at/ogd_realtime, open data (CC BY 4.0)
//   605xxxxx  Linz AG Linien: linzag.at/static, their timetable service (EFA, rapidJSON)
//   others    OeBB (EVA number): fahrplan.oebb.at, the station board of their timetable (HAFAS, XML). Trains only,
//             with planned and live time; `to`: only trains that also stop at one of these
//
// config.transit: stops [{diva, name, lines: ["U1", ...] (empty: all), label: own name, match, to: [{diva, name, match}]}],
//                 info {lines: ["U6", ...] (Vienna), linz: ["1", ...],
//                       kinds: ["stoerungkurz", "stoerunglang", "aufzugsinfo"],
//                       from: ["wl", "linz", "oebb"] (missing: all), brief: true = one line each},
//                 match: the station's name in OeBB's nationwide notices
//                 theme, size, departures, columns: see the drawing part below
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <algorithm>
#include "feeds.h"
#include "frame.h"

#define DEPARTURES_MS 30000
#define INFO_MS 120000
#define MAX_ROWS 100
#define MAX_INFOS 6 // per source
#define TRAINS 14   // at most per OeBB station, as many as there is room for
#define NATION_MS 900000 // OeBB's list of closures and works: 170 kB, takes them 5 s
#define TRAIN 4     // Row.kind
#define NO_LIVE INT16_MIN
#define CANCELLED (INT16_MIN + 1)

struct Row { // one line in one direction at one station
  uint8_t stop;     // index in config.transit.stops
  uint8_t kind;     // 0 metro, 1 tram, 2 bus, 3 other, TRAIN: one row per train
  char line[10], towards[32];
  int8_t mins[3];
  uint8_t n;
  uint32_t at; // millis() when the countdowns came in
  uint8_t dest;     // trains: which of the station's destinations
  time_t dep;       // trains: planned departure
  int16_t late;     // trains: minutes, NO_LIVE or CANCELLED
  char track[10];
};
struct Info {
  uint8_t kind; // 2 long, 3 short disruption, 1 elevator (the API's category ids)
  char lines[24], title[120], brief[200], text[1000]; // the whole reason, never cut
  const char *from; // whose, in front of the title; Vienna: nothing, "U1: " says it
};

static Row rows[MAX_ROWS];
static int rowCount = 0;
static Info infos[4 * MAX_INFOS], nation[MAX_INFOS];
static int infoCount = 0, nationCount = 0;
static uint32_t nationAt = 0;
static uint32_t fetchedAt = 0, infoAt = 0;
static bool departuresOk = false;

static JsonObjectConst cfg() { return config["transit"]; }
static int area(JsonObjectConst stop) { return (stop["diva"] | 0) / 100000; }
static bool isVienna(JsonObjectConst stop) { return area(stop) == 602; }
static bool isLinz(JsonObjectConst stop) { return area(stop) == 605; }
static bool isOebb(JsonObjectConst stop) { return !isVienna(stop) && !isLinz(stop); }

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

static bool getBody(const String &url, String &body) {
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
    if (http.getSize() > 0) body.reserve(http.getSize());
    auto &in = http.getStream();
    for (uint32_t last = millis(); (http.connected() || in.available()) && millis() - last < 8000;) {
      char buf[512];
      int n = in.available() ? in.readBytes(buf, min<int>(in.available(), sizeof(buf))) : 0;
      if (n > 0) body.concat(buf, n), last = millis();
      else delay(5);
    }
  } else Serial.printf("transit -> %d\n", code);
  http.end();
  return code == 200;
}

static JsonDocument get(const String &url, JsonDocument &filter) {
  JsonDocument doc;
  String body;
  if (!getBody(url, body)) return doc;
  DeserializationError err = deserializeJson(doc, body, DeserializationOption::Filter(filter),
                                            DeserializationOption::NestingLimit(16)); // departures sit 11 deep
  if (err) Serial.printf("transit json: %s after %u bytes\n", err.c_str(), body.length()), doc.clear();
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

static void addDeparture(int stop, uint8_t kind, const char *name, const char *to, int mins) {
  if (!*name || !wanted(cfg()["stops"][stop]["lines"], name)) return;
  char towards[32];
  oneLine(to, towards, sizeof(towards));
  // the same line and direction from two platforms: one row
  Row *r = nullptr;
  for (int i = 0; i < rowCount && !r; i++)
    if (rows[i].stop == stop && !strcmp(rows[i].line, name) && !strcmp(rows[i].towards, towards)) r = &rows[i];
  if (!r) {
    if (rowCount == MAX_ROWS) return;
    r = &rows[rowCount++];
    memset(r, 0, sizeof(Row));
    r->stop = stop, r->kind = kind, r->at = millis();
    strlcpy(r->line, name, sizeof(r->line));
    strlcpy(r->towards, towards, sizeof(r->towards));
  }
  if (mins < 0) return;
  // keep the three soonest
  if (r->n < 3) r->mins[r->n++] = min(mins, 99);
  else if (mins < r->mins[2]) r->mins[2] = mins;
  std::sort(r->mins, r->mins + r->n);
}

// fresh data for some stations is here: their old rows go, the others keep theirs if their call failed
template <typename F> static void dropRows(F of) {
  rowCount = std::remove_if(rows, rows + rowCount, [&](const Row &r) { return of(r.stop); }) - rows;
}

static bool fetchVienna(JsonArrayConst stops) {
  String url = "https://www.wienerlinien.at/ogd_realtime/monitor?";
  for (JsonObjectConst s : stops)
    if (isVienna(s)) url += "diva=" + String((long)(s["diva"] | 0)) + "&";
  JsonDocument filter;
  JsonObject m = filter["data"]["monitors"].add<JsonObject>();
  m["locationStop"]["properties"]["name"] = true; // the DIVA, as a string
  JsonObject l = m["lines"].add<JsonObject>();
  for (const char *k : {"name", "towards", "type"}) l[k] = true;
  l["departures"]["departure"].add<JsonObject>()["departureTime"]["countdown"] = true;
  JsonDocument doc = get(url, filter);
  if (!doc["data"]["monitors"].is<JsonArray>()) return false;

  dropRows([&](int stop) { return isVienna(stops[stop]); });
  for (JsonObject mon : doc["data"]["monitors"].as<JsonArray>()) {
    long diva = atol(mon["locationStop"]["properties"]["name"] | "0");
    int stop = -1;
    for (int i = 0; i < (int)stops.size() && stop < 0; i++)
      if ((long)(stops[i]["diva"] | 0) == diva) stop = i;
    if (stop < 0) continue;
    for (JsonObject line : mon["lines"].as<JsonArray>()) {
      const char *name = line["name"] | "", *to = line["towards"] | "";
      uint8_t kind = kindOf(line["type"] | "");
      addDeparture(stop, kind, name, to, -1); // a line without departures keeps its row
      for (JsonObject d : line["departures"]["departure"].as<JsonArray>())
        if (d["departureTime"]["countdown"].is<int>()) addDeparture(stop, kind, name, to, d["departureTime"]["countdown"]);
    }
  }
  return true;
}

// The routes look: a way with one change ("Kettenbrückengasse, U4, at Karlsplatz to the U2") for people who ride the
// same way every day: when to leave and how much time the change leaves. config.transit.routes:
// [{name, from: {diva, name, line, dir}, ride, via: {diva, name, line, dir}, walk}], Vienna only. dir is the API's
// direction, "H" or "R" (short runs have another destination, never another direction), ride: minutes to the
// change, walk: minutes the change takes.
#define MAX_ROUTES 3
struct Leg {
  int8_t mins[24];
  uint8_t n;
  char towards[32];
};
static Leg legs[MAX_ROUTES][2];
static uint32_t legsAt = 0;
static const char *const LEG[2] = {"from", "via"};
static bool routesLook() { return cfg()["look"] == "routes"; }

static bool fetchRoutes() {
  JsonArrayConst routes = cfg()["routes"];
  const int n = min((int)routes.size(), MAX_ROUTES);
  String url = "https://www.wienerlinien.at/ogd_realtime/monitor?";
  for (int r = 0; r < n; r++)
    for (const char *k : LEG) {
      String d = "diva=" + String((long)(routes[r][k]["diva"] | 0)) + "&";
      if (url.indexOf(d) < 0) url += d;
    }
  JsonDocument filter;
  JsonObject m = filter["data"]["monitors"].add<JsonObject>();
  m["locationStop"]["properties"]["name"] = true; // the DIVA, as a string
  JsonObject l = m["lines"].add<JsonObject>();
  for (const char *k : {"name", "towards", "direction"}) l[k] = true;
  l["departures"]["departure"].add<JsonObject>()["departureTime"]["countdown"] = true;
  JsonDocument doc = get(url, filter);
  if (!n || !doc["data"]["monitors"].is<JsonArray>()) return false;
  memset(legs, 0, sizeof(legs));
  for (JsonObject mon : doc["data"]["monitors"].as<JsonArray>()) {
    long diva = atol(mon["locationStop"]["properties"]["name"] | "0");
    for (JsonObject line : mon["lines"].as<JsonArray>())
      for (int r = 0; r < n; r++)
        for (int k = 0; k < 2; k++) {
          JsonObjectConst want = routes[r][LEG[k]];
          if ((long)(want["diva"] | 0) != diva || strcmp(want["line"] | "", line["name"] | "") || strcmp(want["dir"] | "", line["direction"] | "")) continue;
          Leg &g = legs[r][k];
          if (!*g.towards) oneLine(line["towards"] | "", g.towards, sizeof(g.towards));
          for (JsonObject d : line["departures"]["departure"].as<JsonArray>())
            if (d["departureTime"]["countdown"].is<int>() && g.n < 24) g.mins[g.n++] = min((int)d["departureTime"]["countdown"], 99);
          std::sort(g.mins, g.mins + g.n);
        }
  }
  legsAt = fetchedAt = millis();
  Serial.printf("transit: %d routes, %d + %d departures on the first\n", n, legs[0][0].n, legs[0][1].n);
  return true;
}

static bool fetchLinz(JsonArrayConst stops, int stop) {
  // one list by time for all lines of the stop: at the Hauptbahnhof in the rush hour 40 are only the next 14 min,
  // 100 (110 kB) are 40 min. The C6 has no room for that
  String url = "https://www.linzag.at/static/XML_DM_REQUEST?outputFormat=rapidJSON&locationServerActive=1&stateless=1&type_dm=any"
               "&mode=direct&useRealtime=1&limit=" + String(psramFound() ? 100 : 40) + "&name_dm=" + String((long)(stops[stop]["diva"] | 0));
  JsonDocument filter;
  filter["locations"][0]["id"] = true;
  JsonObject e = filter["stopEvents"].add<JsonObject>();
  for (const char *k : {"departureTimePlanned", "departureTimeEstimated", "isCancelled", "realtimeStatus"}) e[k] = true;
  e["transportation"]["number"] = true;
  e["transportation"]["product"]["class"] = true;
  e["transportation"]["destination"]["name"] = true;
  JsonDocument doc = get(url, filter);
  time_t now = time(nullptr);
  // no stopEvents = nothing leaves for now; without a location it is no answer
  if (doc["locations"].size() == 0 || now < 1700000000) return false;

  dropRows([&](int s) { return s == stop; });
  for (JsonObject d : doc["stopEvents"].as<JsonArray>()) {
    bool cancelled = d["isCancelled"] | false;
    for (JsonVariantConst s : d["realtimeStatus"].as<JsonArrayConst>()) cancelled |= strstr(str(s), "CANCEL") != nullptr;
    const char *planned = d["departureTimePlanned"] | "";
    int mins = utcMinutes(d["departureTimeEstimated"] | planned) - now / 60;
    if (cancelled || mins < -1 || mins > 99) continue; // like in Vienna: what leaves in hours isn't listed
    JsonObject t = d["transportation"];
    int c = t["product"]["class"] | 0;
    addDeparture(stop, c == 4 ? 1 : c == 5 ? 2 : 3, t["number"] | "", t["destination"]["name"] | "", max(mins, 0));
  }
  return true;
}

// OeBB's station board, XML: <Journey fpTime="23:19" fpDate="16.12.2026" delay="+ 85" e_delay="86" platform="9A-B"
// targetLoc=".." hafasname="IC 406" class="4"><HIMMessage header=".." lead=".." /></Journey>. dirInput keeps the trains
// that stop there later on, so no changing. productsFilter: trains and their replacement buses, WESTbahn included
static bool oebbBoard(JsonObjectConst stop, int dest, String &xml) { // dest: which of its destinations
  // stop.products: another filter, "0000001000000" = the regional buses only (a bus stop; no editor for it yet)
  String url = String("https://fahrplan.oebb.at/bin/stboard.exe/dn?L=vs_java3&boardType=dep&productsFilter=") + (stop["products"] | "1111110000001") +
               "&start=yes&maxJourneys=20&evaId=" + String((long)(stop["diva"] | 0));
  long to = stop["to"][dest]["diva"] | 0;
  if (to) url += "&dirInput=" + String(to);
  return getBody(url, xml) && xml.indexOf("</StationTable>") > 0;
}
// they only take one destination per call. None picked: one call for all trains
static int calls(JsonObjectConst stop) { return max(1, (int)stop["to"].size()); }
static const char *nextTrain(const char *p) { return strstr(p, "<Journey "); }
static time_t plannedAt(const char *train) {
  char d[12], t[8];
  struct tm tm = {};
  if (!attr(train, "fpDate", d, sizeof(d)) || !attr(train, "fpTime", t, sizeof(t))) return 0;
  if (sscanf(d, "%d.%d.%d", &tm.tm_mday, &tm.tm_mon, &tm.tm_year) != 3 || sscanf(t, "%d:%d", &tm.tm_hour, &tm.tm_min) != 2) return 0;
  tm.tm_mon--, tm.tm_year -= 1900, tm.tm_isdst = -1;
  return mktime(&tm); // Vienna time, like the board's
}
static time_t leaves(const Row &r) { return r.dep + (r.late > CANCELLED ? r.late * 60 : 0); }

static bool fetchOebb(JsonArrayConst stops, int stop) {
  time_t now = time(nullptr);
  if (now < 1700000000) return false;
  bool ok = true;
  for (int dest = 0; dest < calls(stops[stop]); dest++) { // each destination has its own block on the panel
    String xml;
    if (!oebbBoard(stops[stop], dest, xml)) {
      ok = false;
      continue;
    }
    rowCount = std::remove_if(rows, rows + rowCount, [&](const Row &r) { return r.stop == stop && r.dest == dest; }) - rows;
    const int first = rowCount;
    for (const char *p = nextTrain(xml.c_str()); p && rowCount < min(first + TRAINS, MAX_ROWS); p = nextTrain(p + 1)) {
      Row r = {};
      char v[120], t[120];
      r.stop = stop, r.dest = dest, r.kind = TRAIN, r.dep = plannedAt(p);
      if (!r.dep) continue;
      // delay: "-" unknown, "0", "+ 5" (rounded), a word when cancelled; e_delay: the exact minutes
      attr(p, "delay", v, sizeof(v));
      r.late = isalpha((uint8_t)v[0]) ? CANCELLED : attr(p, "e_delay", v, sizeof(v)) ? atoi(v) : NO_LIVE;
      if (leaves(r) < now - 59) continue;
      attr(p, "platform", r.track, sizeof(r.track));
      attr(p, "hafasname", v, sizeof(v));
      if (!strncmp(v, "Bus", 3) && v[3] != ' ') v[3] = 0; // "BusSV113" replaces a train; "Bus 690" is a line
      strlcpy(r.line, v, sizeof(r.line));
      attr(p, "targetLoc", v, sizeof(v));
      plain(v, t, sizeof(t));
      shortStation(t);
      oneLine(t, r.towards, sizeof(r.towards));
      // One train is listed several times: its through coaches have numbers of their own, often without a platform.
      // Never the same: WESTbahn and OeBB
      Row *same = nullptr;
      for (int i = first; i < rowCount && !same; i++) {
        Row &o = rows[i];
        if (o.dep != r.dep || !strncmp(o.line, "WB", 2) != !strncmp(r.line, "WB", 2)) continue;
        if (*o.track && *r.track ? !strcmp(o.track, r.track) : !strcmp(o.towards, r.towards)) same = &o;
      }
      if (!same) rows[rowCount++] = r;
      else if (!*same->track && *r.track) { // the one with the platform is the train itself
        if (r.late == NO_LIVE) r.late = same->late;
        *same = r;
      } else if (same->late == NO_LIVE) same->late = r.late;
    }
  }
  return ok;
}

// the station search of the web UI: OeBB has no CORS, so the board asks for it. JSON, UTF-8
String oebbStations(const String &q) {
  String url = "https://fahrplan.oebb.at/bin/ajax-getstop.exe/dn?REQ0JourneyStopsS0A=1&REQ0JourneyStopsB=12&js=false&S=", body, out;
  char hex[4];
  for (char c : q) snprintf(hex, sizeof(hex), "%%%02X", (uint8_t)c), url += hex;
  if (!getBody(url + "%3F", body)) return ""; // "?": also what only starts like this
  int from = body.indexOf('{'), to = body.lastIndexOf('}');
  for (int i = from; from >= 0 && i <= to; i++) { // Latin-1
    uint8_t c = body[i];
    if (c < 0x80) out += (char)c;
    else out += (char)(0xC0 | c >> 6), out += (char)(0x80 | (c & 0x3F));
  }
  return out;
}

static bool fetchDepartures() {
  JsonArrayConst stops = cfg()["stops"];
  if (stops.size() == 0) return false;
  bool ok = true, vienna = false;
  for (int i = 0; i < (int)stops.size(); i++)
    if (isLinz(stops[i])) ok &= fetchLinz(stops, i);
    else if (isOebb(stops[i])) ok &= fetchOebb(stops, i);
    else vienna = true;
  if (vienna) ok &= fetchVienna(stops);
  // station by station in config order, then U-Bahn, tram, bus, then the line number
  std::sort(rows, rows + rowCount, [](const Row &a, const Row &b) {
    if (a.stop != b.stop) return a.stop < b.stop;
    if (a.dest != b.dest) return a.dest < b.dest;
    if (a.kind != b.kind) return a.kind < b.kind;
    if (a.kind == TRAIN) return leaves(a) != leaves(b) ? leaves(a) < leaves(b) : a.dep != b.dep ? a.dep < b.dep : strcmp(a.line, b.line) < 0; // by live time
    int na = atoi(a.line + (a.kind == 0)), nb = atoi(b.line + (b.kind == 0));
    if (na != nb) return na < nb;
    int c = strcmp(a.line, b.line);
    return c ? c < 0 : strcmp(a.towards, b.towards) < 0;
  });
  fetchedAt = millis();
  Serial.printf("transit: %d departure rows%s\n", rowCount, ok ? "" : ", a fetch failed");
  return ok;
}

static void viennaInfos() {
  JsonArrayConst lines = cfg()["info"]["lines"];
  JsonArrayConst kinds = cfg()["info"]["kinds"];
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
}

// Linz: one list for the whole network. Priority "low" is a moved stop or a timetable change ("stoerunglang" in the
// UI), anything above affects the line itself: diversions, disruptions, no service ("stoerungkurz")
static void linzInfos() {
  JsonArrayConst lines = cfg()["info"]["linz"], kinds = cfg()["info"]["kinds"];
  const int first = infoCount;
  if (lines.size() == 0 || kinds.size() == 0) return;
  JsonDocument filter;
  JsonObject t = filter["infos"]["current"].add<JsonObject>();
  t["priority"] = true;
  t["timestamps"]["validity"][0]["from"] = true;
  for (const char *k : {"subtitle", "content", "smsText"}) t["infoLinks"][0][k] = true;
  t["affected"]["lines"][0]["number"] = true;
  JsonDocument doc = get("https://www.linzag.at/static/XML_ADDINFO_REQUEST?outputFormat=rapidJSON&filterPublicationStatus=current", filter);
  for (bool low : {false, true}) {
    if (!wanted(kinds, low ? "stoerunglang" : "stoerungkurz")) continue;
    for (JsonObject i : doc["infos"]["current"].as<JsonArray>()) {
      if (infoCount - first == MAX_INFOS) return;
      if (!strcmp(i["priority"] | "", "low") != low) continue;
      if (utcMinutes(i["timestamps"]["validity"][0]["from"] | "") > time(nullptr) / 60) continue; // announced, not yet
      bool ours = false;
      for (JsonObject l : i["affected"]["lines"].as<JsonArray>()) ours |= wanted(lines, l["number"] | "");
      if (!ours) continue;
      Info &n = infos[infoCount++];
      memset(&n, 0, sizeof(Info)); // lines stay empty: the titles name them ("L 41,71: ...")
      n.kind = low ? 2 : 3, n.from = "Linz AG: "; // Vienna has a 1 and a 2 as well
      JsonObject link = i["infoLinks"][0];
      oneLine(link["subtitle"] | "", n.title, sizeof(n.title));
      // the whole text with its reason; their short version (a text message) for when there is no room for that
      oneLine(link["smsText"] | "", n.brief, sizeof(n.brief));
      if (!plain(link["content"] | "", n.text, sizeof(n.text))) strlcpy(n.text, n.brief, sizeof(n.text));
    }
  }
}

static void trainNotice(Info &n, int kind, const char *title, const char *text) { // text: plain
  memset(&n, 0, sizeof(Info));
  n.kind = kind, n.from = "ÖBB: ";
  oneLine(title, n.title, sizeof(n.title));
  firstSentence(text, n.brief, sizeof(n.brief));
  strlcpy(n.text, strlen(text) < sizeof(n.text) ? text : n.brief, sizeof(n.text));
}

// what OeBB says about the very trains on the panel
static void oebbInfos(JsonArrayConst stops) {
  if (!wanted(cfg()["info"]["kinds"], "stoerungkurz")) return;
  static char raw[3000], html[3000], text[3000];
  const int first = infoCount;
  for (int s = 0; s < (int)stops.size(); s++) {
    for (int dest = 0; isOebb(stops[s]) && dest < calls(stops[s]); dest++) {
      String xml;
      if (!oebbBoard(stops[s], dest, xml)) continue;
      for (const char *p = nextTrain(xml.c_str()), *next; p; p = next) {
        next = nextTrain(p + 1);
        const char *him = strstr(p, "<HIMMessage ");
        if (!him) break;
        time_t dep = plannedAt(p);
        bool ours = false;
        for (int i = 0; i < rowCount; i++) ours |= rows[i].stop == s && rows[i].dep == dep;
        for (; ours && him && (!next || him < next); him = strstr(him + 1, "<HIMMessage ")) {
          if (infoCount - first == MAX_INFOS) return;
          char title[160], head[120];
          attr(p, "hafasname", head, sizeof(head));
          int n = snprintf(title, sizeof(title), "%s: ", head);
          attr(him, "header", raw, sizeof(raw));
          plain(raw, title + n, sizeof(title) - n);
          // HTML, escaped once more for the XML
          bool whole = attr(him, "lead", raw, sizeof(raw)) && plain(raw, html, sizeof(html)) && plain(html, text, sizeof(text));
          trainNotice(infos[infoCount], 3, title, whole ? text : "");
          bool dup = false;
          for (int k = first; k < infoCount; k++) dup |= !strcmp(infos[k].title, infos[infoCount].title);
          if (!dup) infoCount++;
        }
      }
    }
  }
}

// closures, works and broken lifts from OeBB's nationwide list (RSS), those that name one of the stations.
// ponytail: by name only, a closure between two other stations on the way isn't found; the trains it hits
// carry their own notices and delays
static void fetchNation(JsonArrayConst stops) {
  nationAt = millis();
  JsonArrayConst kinds = cfg()["info"]["kinds"];
  String xml;
  if (kinds.size() == 0 || !psramFound() || !getBody("https://fahrplan.oebb.at/bin/help.exe/dn?tpl=rss_WI_oebb", xml)) return;
  nationCount = 0;
  static char raw[3000], text[3000];
  auto cdata = [](const char *item, const char *end, const char *tag) { // into raw
    const char *from = strstr(item, tag), *to = from ? strstr(from, "]]>") : nullptr;
    raw[0] = 0;
    if (!to || to > end || !(from = strstr(from, "<![CDATA[")) || (size_t)(to - from) >= sizeof(raw)) return false;
    memcpy(raw, from + 9, to - from - 9), raw[to - from - 9] = 0;
    return true;
  };
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  const long today = (lt.tm_year + 1900) * 10000L + (lt.tm_mon + 1) * 100 + lt.tm_mday;
  for (const char *p = strstr(xml.c_str(), "<item>"), *end; p && (end = strstr(p, "</item>")) && nationCount < MAX_INFOS; p = strstr(end, "<item>")) {
    char title[240];
    if (!cdata(p, end, "<title>")) continue;
    plain(raw, title, sizeof(title));
    bool ours = false;
    for (JsonObjectConst s : stops)
      for (int k = -1; k < (int)s["to"].size(); k++) {
        const char *m = k < 0 ? str(s["match"]) : str(s["to"][k]["match"]);
        ours |= isOebb(s) && strlen(m) > 2 && strstr(title, m);
      }
    int kind = strstr(title, "lift") || strstr(title, "Aufzug") ? 1 : strstr(title, "auarbeiten") ? 2 : 3;
    if (!ours || !wanted(kinds, kind == 1 ? "aufzugsinfo" : kind == 2 ? "stoerunglang" : "stoerungkurz")) continue;
    int d, m, y; // "16.12.2026 - 17.12.2026<br/>..."
    if (!cdata(p, end, "<description>") || sscanf(raw, "%d.%d.%d", &d, &m, &y) != 3 || y * 10000L + m * 100 + d > today) continue;
    plain(raw, text, sizeof(text));
    const char *head = !strncmp(title, "Update ", 7) && strstr(title, ") ") ? strstr(title, ") ") + 2 : title; // "Update 1 (16.12.2026 22:38) "
    for (char *t : {title, text}) removeAll(t, " (U)"), removeAll(t, "/Donau");
    removeAll(title, " Bahnhof"), removeAll(title, " Bahnhst"); // not in the text: "im Bahnhof"
    const char *body = strlen(text) > 24 && text[11] == '-' ? text + 24 : text;                                // after the dates
    placeFirst((char *)head);
    trainNotice(nation[nationCount++], kind, head, body);
  }
  Serial.printf("transit: %d of OeBB's nationwide notices\n", nationCount);
}

static bool noticesFrom(const char *source) {
  JsonArrayConst from = cfg()["info"]["from"];
  return from.isNull() || (from.size() && wanted(from, source)); // an empty list is none here, not all
}

static void fetchInfos() {
  infoAt = millis();
  infoCount = 0;
  if (noticesFrom("wl")) viennaInfos();
  if (noticesFrom("linz")) linzInfos();
  if (noticesFrom("oebb") && cfg()["info"]["kinds"].size()) {
    oebbInfos(cfg()["stops"]);
    for (int i = 0; i < nationCount; i++) infos[infoCount++] = nation[i];
  }
  // what is going on now first, then works, then lifts: when the room runs out, the end goes
  auto rank = [](const Info &n) { return n.kind == 3 ? 0 : n.kind == 2 ? 1 : 2; };
  std::stable_sort(infos, infos + infoCount, [&](const Info &a, const Info &b) { return rank(a) < rank(b); });
  Serial.printf("transit: %d notices\n", infoCount);
}

// --- drawing ------------------------------------------------------------------------------------
// A departure board in a bold sans (Inter, OFL, converted with bb_epaper's fontconvert, Latin-1 so
// umlauts are real glyphs). Countdowns sit in fixed fields: nothing jumps when 9 becomes 10.
// Everything in the panel's current orientation (sw x sh), so portrait works too.
//
// config.transit: look ("board": everything, "calm": few departures, big, see renderCalm(), "routes": ways with a change, see renderRoutes(), "clean": the first board, see renderClean()), theme ("dark": white on black | "light"), size (0 auto | 3 small | 4 medium |
//                 5 large), departures (1-3 per row), trains (per OeBB station and destination, 0: as many as fit), columns (1-3)
#include <Group5.h> // BB_FONT: the font file layout
#include "fonts/Inter_Bold_9.h"
#include "fonts/Inter_Bold_11.h"
#include "fonts/Inter_Bold_14.h"
#include "fonts/Inter_Bold_17.h"
#include "fonts/Inter_Bold_20.h"
#include "fonts/Inter_Bold_24.h"
#include "fonts/Inter_Bold_6.h"
#include "fonts/Inter_Bold_40.h" // figures only ("*" to "H")
#include "fonts/Inter_Bold_60.h"
#include "fonts/Inter_Bold_7.h" // 9, 10: the steps between 6 and 0 (made like the others, with bb_epaper's fontconvert from Inter Bold)
#include "fonts/Inter_Bold_8.h"

const uint8_t *const SANS[11] = {Inter_Bold_9, Inter_Bold_11, Inter_Bold_14, Inter_Bold_17, Inter_Bold_20, Inter_Bold_24, Inter_Bold_6, Inter_Bold_40, Inter_Bold_60, Inter_Bold_7, Inter_Bold_8};
#define MARGIN LAY_MARGIN
#define COL_GAP LAY_GAP
#define SMALL 1 // station names
#define NOTE 6  // notices: the smallest, after the sizes 0-5, which are in order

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
// the fonts have no arrows: two unused codes, drawn by text()
#define ARROW 0x80  // →
#define ARROWS 0x81 // ↔
static int adv(int f, uint8_t c) {
  int a, t;
  if (c == ARROW || c == ARROWS) return glyph(f, 'H', a, t), t * 5 / 4;
  glyph(f, c, a, t);
  return a;
}
int cap(int f) { // height of a capital
  int a, t;
  glyph(f, 'H', a, t);
  return t;
}
int lineH(int f) { return cap(f) * 3 / 2 + (f == NOTE ? 3 : 6); } // descenders and some air

// UTF-8 -> Latin-1, what the fonts have (32..255): dashes and quotes simplified, anything else dropped
static int latin1(const char *in, uint8_t *out, int max) {
  int n = 0;
  for (const uint8_t *s = (const uint8_t *)in; *s && n < max; s++) {
    uint8_t c = 0;
    if (!strncmp((const char *)s, "<=>", 3)) c = ARROWS, s += 2; // how OeBB writes them
    else if (!strncmp((const char *)s, "=>", 2)) c = ARROW, s++;
    else if (*s == 0xE2 && s[1] == 0x86 && s[2]) c = s[2] == 0x92 ? ARROW : s[2] == 0x94 ? ARROWS : 0, s += 2;
    else if (*s < 0x80) c = *s == '\n' || *s == '\r' ? ' ' : *s;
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
  int n = latin1(s, a, sizeof(a) - 1), w = 0, k = 0, from = 0; // from: where the text in u starts
  auto flush = [&]() {
    u[k] = 0;
    if (draw && k) {
      epd.setFont(SANS[f]);
      epd.setTextColor(ink, BBEP_TRANSPARENT);
      epd.setCursor(x + from, y + cap(f));
      epd.print(u);
    }
    k = 0;
  };
  for (int i = 0; i < n; i++) {
    int d = adv(f, a[i]);
    if (w + d > maxW) break;
    if (a[i] == ARROW || a[i] == ARROWS) {
      flush();
      const int head = cap(f) / 3, t = f == NOTE ? 1 : 2, l = x + w, r = l + d - 1, mid = y + cap(f) / 2; // t: stroke
      if (draw) epd.fillRect(l, mid, d, t, ink);
      for (int h = 0; draw && h <= head; h++)
        for (int side : {-h, h}) {
          epd.fillRect(r - h - t + 1, mid + side, t, t, ink);
          if (a[i] == ARROWS) epd.fillRect(l + h, mid + side, t, t, ink);
        }
      from = w + d;
    } else if (a[i] < 0x80) u[k++] = a[i];
    else u[k++] = 0xC0 | a[i] >> 6, u[k++] = 0x80 | (a[i] & 0x3F); // print() wants UTF-8 back
    w += d;
  }
  flush();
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
      const char *end = q; // a piece ends at a space, or after a "/" ("Schienenersatzverkehr/geänderte" in a narrow column)
      while (*end && *end != ' ' && !(end > q && end[-1] == '/')) end++;
      snprintf(t, sizeof(t), "%.*s%s", (int)(end - p), p, last && *end ? "..." : ""); // the last line keeps room for "..."
      if (textW(t, f) > maxW) break;
      cut = end;
      if (!*end) break;
      q = *end == ' ' ? end + 1 : end;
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

// between the rows of a station. To the panel's edge, under the passepartout, like the bars and lines
static void hairline(int x, int y, int w) { epd.fillRect(x, y, w, 1, ink); }
void dither(int x, int y, int w, int h) {
  for (int j = y; j < y + h; j++)
    for (int i = x + ((x + j) & 1); i < x + w; i += 2) epd.drawPixel(i, j, ink);
}

static int minutes(const Row &r, int k) { return constrain(r.mins[k] - (int)((millis() - r.at) / 60000), 0, 99); }

// Tabular figures, right edge at `right`: every digit (and the "*") centred in a cell as wide as the widest
// digit, so a 1 doesn't hug the right edge, tens and units stand under each other and a ticking clock doesn't
// shift (Inter's own digits are proportional). Returns the width.
int tabular(const char *s, int f, int right, int y, bool draw) {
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

// trains to a picked destination: the bar names it, so "RJX 69" and the two times are enough, two trains side by side
static bool compact(const Row &r) { return r.kind == TRAIN && cfg()["stops"][r.stop]["to"].size(); }
static int clockW(int f) { return tabular("00:00", f, 0, 0, false); }
// a train's times: when it leaves, and small before it, struck through, the planned time if that's another one
static int timesW(int f) { return clockW(f) + cap(f) / 3 + 2 + clockW(NOTE); }
struct Pair {
  int f, nameF, per, w; // fonts of the time and of "RJX 69", trains per line, width of one
};
static int pairPer = 2; // 1: one train per line and the connections below one another, for bigger type (see render())
static Pair pairs(int f, int colW) {
  for (int per = pairPer; per; per--)
    for (int s = f; s >= 0; s--) {
      // big (pairPer 1): the live time alone must fit, the planned one beside it only where there is room (trainAt())
      int w = (colW - (per - 1) * 16) / per, name = w - (pairPer == 1 ? clockW(s) + cap(s) : timesW(s)) - cap(s) / 2; // + cap: air, the name mustn't touch the time
      if (textW("RJX 888", s) <= name) return {s, s, per, w};
      if (!s && textW("EN 40406", NOTE) <= name) return {s, NOTE, per, w}; // rather a small name than one train per line
    }
  return {0, NOTE, 1, colW};
}

// fixed fields of a row in font f: line, then the countdowns right-aligned, two digits wide each
struct Fields {
  int line, dep, digit, dest; // dest: room for the destination
};
static Fields fields(int f, int deps, int colW, bool train = false) {
  int digit = 0;
  for (char c = '0'; c <= '9'; c++) digit = max(digit, adv(f, c));
  Fields fl = {0, 2 * digit + cap(f), digit, 0};
  for (int i = 0; i < rowCount; i++)
    if (!compact(rows[i])) fl.line = max(fl.line, textW(rows[i].line, f)); // as wide as the lines on the panel need it
  fl.line += cap(f);
  if (train) { // two clock times instead: planned, live
    fl.dest = colW - fl.line - timesW(f) - cap(f) / 2;
    return fl;
  }
  // asleep: the interval instead of countdowns (those would be stale)
  fl.dest = colW - fl.line - (asleep ? textW("alle 9 min", f) + cap(f) / 2 : deps * fl.dep - cap(f) / 2); // two-digit intervals use up the gap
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

// trains beyond what there is room for; a station's rows are sorted by time
static int perStop = TRAINS; // and destination
static bool hidden(int i) { return rows[i].kind == TRAIN && i >= perStop && rows[i - perStop].stop == rows[i].stop && rows[i - perStop].dest == rows[i].dest; }

// how many destinations don't fit in full at font f? Cut names are hard to read
static int cut(int f, int deps, int colW) {
  int n = 0;
  for (int i = 0; i < rowCount; i++) {
    if (hidden(i) || compact(rows[i])) continue;
    int room = fields(f, deps, colW, rows[i].kind == TRAIN).dest;
    n += textW(dest(rows[i], f, room), f) > room;
  }
  return n;
}
static bool whole(int f, int deps, int colW) { return !cut(f, deps, colW); }

// "Hütteldorf → Linz", or with the name given in the web UI
static void stationName(JsonObjectConst stop, int dest, char *out, size_t size) {
  char to[48];
  const char *own = stop["label"] | "";
  strlcpy(out, *own ? own : stop["name"] | "", size);
  strlcpy(to, stop["to"][dest]["name"] | "", sizeof(to));
  if (!*own && isOebb(stop)) sayName(out);
  if (!*to) return;
  sayName(to);
  strlcat(out, " → ", size), strlcat(out, to, size);
}

// the departures, flowing down the columns; with several stations their name heads their rows.
// draw = false: only check whether all rows fit (for the auto size)
static bool rows_(int f, int deps, int cols, int colW, int top, int bottom, bool draw) {
  JsonArrayConst stops = cfg()["stops"];
  const bool single = stops.size() == 1; // its name is the title
  int mx, my;
  matInset(mx, my);
  const int margin = MARGIN + mx, gap = COL_GAP;
  const Fields both[] = {fields(f, deps, colW), fields(f, deps, colW, true)};
  const int barH = cap(0) + 10, stopH = barH + 7, stopGap = BAND - 4; // the station's name on a bar, then air
  int col = 0, y = top, lastStop = -1, lastDest = -1;
  const Pair pr = pairs(f, colW);
  auto times = [&](const Row &r, int f, int right, int y, bool both = true, int nameW = 0) { // returns the width they take; both: the planned one too
    char plan[8], live[8];
    struct tm lt;
    time_t at = r.dep;
    strftime(plan, sizeof(plan), "%H:%M", localtime_r(&at, &lt));
    at = leaves(r);
    strftime(live, sizeof(live), "%H:%M", localtime_r(&at, &lt));
    const bool gone = r.late == CANCELLED;
    if (!both && !gone && !asleep && strcmp(plan, live)) { // late and no room for the planned time: "+6" before it, or at least white on black
      char by[8];
      snprintf(by, sizeof(by), "+%d", (int)((leaves(r) - r.dep + 30) / 60));
      const int bw = textW(by, NOTE) + cap(f) / 3;
      if (nameW + cap(f) / 2 + clockW(f) + bw <= pr.w) {
        tabular(live, f, right, y);
        text(by, NOTE, right - clockW(f) - bw, y + cap(f) - cap(NOTE), bw);
        return clockW(f) + bw;
      }
      epd.fillRect(right - clockW(f) - 3, y - 3, clockW(f) + 5, cap(f) + 6, ink);
      std::swap(ink, paper);
      tabular(live, f, right, y);
      std::swap(ink, paper);
      return clockW(f) + 3;
    }
    if (gone) {
      int s = f;
      while (s > 0 && textW("Ausfall", s) > clockW(f)) s--;
      if (textW("Ausfall", s) > clockW(f)) s = NOTE;
      text("Ausfall", s, right - textW("Ausfall", s), y + cap(f) - cap(s), colW);
    } else tabular(asleep ? plan : live, f, right, y); // asleep the live time would be up to an hour old
    if (!both || (!gone && (asleep || !strcmp(plan, live)))) return clockW(f);
    const int px = right - timesW(f) + clockW(NOTE), py = y + cap(f) - cap(NOTE); // no longer true: struck through
    const int w = tabular(plan, NOTE, px, py);
    epd.fillRect(px - w - 1, py + cap(NOTE) / 2, w + 2, 1, ink);
    return timesW(f);
  };
  auto trainAt = [&](const Row &r, int x, int y) {
    const bool both = textW(r.line, pr.nameF) + cap(pr.f) / 2 + timesW(pr.f) <= pr.w;
    const int room = pr.w - times(r, pr.f, x + pr.w, y, both, textW(r.line, pr.nameF)) - cap(pr.f) / 2, nf = textW(r.line, pr.nameF) <= room ? pr.nameF : NOTE;
    text(r.line, nf, x, y + cap(pr.f) - cap(nf), room);
  };
  auto bar = [&](const Row &r, int x, int y, int room) {
    char name[96];
    stationName(stops[r.stop], r.dest, name, sizeof(name));
    const int nf = textW(name, 0) <= room ? 0 : NOTE;
    std::swap(ink, paper);
    text(name, nf, x, y + 5 + (cap(0) - cap(nf)) / 2, room);
    std::swap(ink, paper);
  };
  auto close = [&]() { // the line under a station's last row and the band below it
    if (!draw || y == top) return;
    const int x = margin + col * (colW + gap), lx = col ? x - gap / 2 : 0, lw = (col == cols - 1 ? sw : x + colW + gap / 2) - lx;
    hairline(lx, y - 5, lw);
    dither(lx, y - 4, lw, BAND);
  };
  auto blockEnd = [&](int from) { // the trains from one station to one destination
    int e = from;
    while (e < rowCount && rows[e].stop == rows[from].stop && rows[e].dest == rows[from].dest) e++;
    return e;
  };
  for (int i = 0; i < rowCount; i++) {
    const Row &r = rows[i];
    if (hidden(i)) continue;
    const bool train = r.kind == TRAIN, pair = compact(r);
    const int rowH = cap(pair ? pr.f : f) * 3 / 2 + 4;
    const Fields &fl = both[train];
    bool header = (train || !single) && // trains: the bar says where they go
                  (r.stop != lastStop || r.dest != lastDest || y == top); // station name, again at a column's top
    bool next = lastStop >= 0 && r.stop != lastStop && (int)stops.size() <= cols; // each station its own column, if there are enough
    if (pair) { // two connections side by side, the trains of each below one another; a last single one takes both halves
      const int b = blockEnd(i), a = min(perStop, b - i);
      const bool two = pr.per == 2 && b < rowCount && compact(rows[b]) && (cols == 1 || (int)stops.size() > cols);
      const int end = two ? blockEnd(b) : b, n = two ? min(perStop, end - b) : 0;
      const int lines = two ? max(a, n) : (a + pr.per - 1) / pr.per, h = stopH + lines * rowH;
      if (next || y + (y == top ? 0 : stopGap) + h > bottom) {
        close();
        if (++col == cols) return false;
        y = top;
      } else if (y != top) close(), y += stopGap;
      if (draw) {
        const int x = margin + col * (colW + gap), right = x + colW - pr.w, y0 = y + stopH;
        const int lx = col ? x - gap / 2 : 0, lw = (col == cols - 1 ? sw : x + colW + gap / 2) - lx;
        epd.fillRect(lx, y, lw, barH, ink);
        bar(r, x, y, two ? pr.w : colW);
        if (two) bar(rows[b], right, y, pr.w), epd.fillRect(x + colW / 2, y, 1, barH, paper);
        for (int k = 1; k < lines; k++) hairline(lx, y0 + k * rowH - 5, lw);
        for (int k = 0; k < a; k++) trainAt(rows[i + k], k < lines ? x : right, y0 + k % lines * rowH);
        for (int k = 0; k < n; k++) trainAt(rows[b + k], right, y0 + k * rowH);
        if (pr.per == 2) epd.fillRect(x + colW / 2, y + barH, 1, h - barH - 5, ink);
      }
      y += h, i = end - 1;
      lastStop = rows[i].stop, lastDest = rows[i].dest;
      continue;
    }
    int need = (header ? stopH + (y == top ? 0 : stopGap) : 0) + rowH;
    if (next || y + need > bottom) { // column full: next one
      close();
      if (++col == cols) return false;
      y = top, header = train || !single;
    }
    int x = margin + col * (colW + gap);
    const int lx = col ? x - gap / 2 : 0, lw = (col == cols - 1 ? sw : x + colW + gap / 2) - lx; // separators
    if (header) {
      if (y != top) close(), y += stopGap;
      if (draw) {
        epd.fillRect(lx, y, lw, barH, ink);
        bar(r, x, y, colW);
      }
      y += stopH;
    }
    if (draw && !header && y != top) hairline(lx, y - 5, lw);
    lastStop = r.stop, lastDest = r.dest;
    if (draw) {
      text(r.line, f, x, y, fl.line - cap(f) / 2);
      int right = x + colW;
      if (train) {
        times(r, f, right, y);
      } else if (asleep && r.n >= 2) { // the interval from the next departures
        char t[16];
        snprintf(t, sizeof(t), "alle %d min", max(1, (r.mins[r.n - 1] - r.mins[0] + (r.n - 1) / 2) / (r.n - 1)));
        text(t, f, right - textW(t, f), y, right - x);
      }
      for (int k = 0; k < (asleep || train ? 0 : min((int)r.n, deps)); k++) {
        char m[4];
        int v = minutes(r, k);
        snprintf(m, sizeof(m), v ? "%d" : "*", v); // * = leaving now, like on the platform
        int fieldR = right - (deps - 1 - k) * fl.dep; // right edge of field k
        tabular(m, f, fieldR, y);
      }
      text(dest(r, f, fl.dest), f, x + fl.line, y, fl.dest);
    }
    y += rowH;
  }
  close();
  return true;
}

// a notice's headline, whose it is in front
static void headline(const Info &n, char *out, size_t size) {
  char first[8] = "";
  sscanf(n.lines, "%7s", first);
  size_t fl = strlen(first); // titles often start with the lines already ("1: Gleisbauarbeiten")
  bool named = fl && !strncmp(n.title, first, fl) && n.title[fl] && strchr(":, ", n.title[fl]);
  if (named || !fl) snprintf(out, size, "%s%s", n.from ? n.from : "", n.title);
  else snprintf(out, size, "%s: %s", n.lines, n.title);
}

// The calm look, for two or three stations: the line as a sign, where it goes, and the next departure as a huge number;
// the ones after it small below. One row per line and direction, or per destination of a train station
static void renderCalm() {
  JsonArrayConst stops = cfg()["stops"];
  int mx, my;
  matInset(mx, my);
  const int L = mx + MARGIN, notes = min(infoCount, 2), noteH = notes ? notes * (cap(NOTE) + 10) + 8 : 0;
  const int top = my + 2, bottom = sh - my - FOOTER_H - reserveH() - noteH - 6;
  // what there is to show: the first row of each block
  static int item[MAX_ROWS];
  int n = 0;
  for (int i = 0; i < rowCount; i++)
    if (rows[i].kind != TRAIN || !i || rows[i - 1].stop != rows[i].stop || rows[i - 1].dest != rows[i].dest) item[n++] = i;
  auto groups = [&]() {
    int g = 0;
    for (int k = 0; k < n; k++) g += !k || rows[item[k]].stop != rows[item[k - 1]].stop;
    return g;
  };
  // landscape: the stations side by side
  const int cols = sw > sh ? constrain(groups(), 1, 2) : 1, gap = 40, w = (sw - 2 * L - gap * (cols - 1)) / cols;
  const int HEAD = 2, headH = cap(HEAD) + 22, stopGap = 16, MIN_ROW = 56; // bold name, thick rule: the brand's signature
  // column and height: a station that starts past half of the rows goes right
  int colOf[8] = {}, rowsIn[2] = {}, stopsIn[2] = {};
  auto place = [&]() {
    memset(rowsIn, 0, sizeof(rowsIn)), memset(stopsIn, 0, sizeof(stopsIn));
    int col = 0;
    for (int k = 0; k < n; k++) {
      if (!k || rows[item[k]].stop != rows[item[k - 1]].stop) col = cols == 2 && k && (k * 2 >= n || rows[item[n - 1]].stop == rows[item[k]].stop), stopsIn[col]++;
      colOf[rows[item[k]].stop & 7] = col, rowsIn[col]++;
    }
    int h = 1000;
    for (int c = 0; c < cols; c++)
      if (rowsIn[c]) h = min(h, (bottom - top - stopsIn[c] * headH - (stopsIn[c] - 1) * stopGap) / rowsIn[c]);
    return h;
  };
  int rowH = place();
  while (rowH < MIN_ROW && n > 1) n--, rowH = place(); // ponytail: too much picked for this look, the end goes
  rowH = min(rowH, 140);

  int signW = 0;
  auto sign = [&](const Row &r, char *out, size_t size) { // "U4"; a train: "RJX"
    strlcpy(out, r.line, size);
    if (r.kind == TRAIN) out[strcspn(out, " ")] = 0;
  };
  char s[12];
  for (int k = 0; k < n; k++) sign(rows[item[k]], s, sizeof(s)), signW = max(signW, textW(s, 3) + 20);
  const int unit = textW("min", 0) + 8, tx = signW + 14;
  auto goes = [&](const Row &r, char *out, size_t size) {
    strlcpy(out, r.towards, size);
    if (compact(r)) strlcpy(out, stops[r.stop]["to"][r.dest]["name"] | "", size), sayName(out);
    if (char *dash = strstr(out, " - ")) *dash = 0; // "Michelbeuern - AKH"
  };
  // the biggest number that leaves room for where it goes
  auto numberW = [&](const Row &r, int f) { return r.kind == TRAIN ? textW("00:00", f) : textW("00", f) + unit; };
  auto trainF = [&](int f) { return f == 8 ? 7 : f; }; // a time is five characters
  int big = 8;
  for (; big > 5; big--) {
    if (big == 6) continue; // that's the smallest font
    bool ok = rowH >= cap(big) + 22;
    for (int k = 0; ok && k < n; k++) {
      const Row &r = rows[item[k]];
      char to[48];
      goes(r, to, sizeof(to));
      ok = textW(to, 2) <= w - tx - 10 - numberW(r, r.kind == TRAIN ? trainF(big) : big);
    }
    if (ok) break;
  }

  char clock[8] = "";
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  if (lt.tm_year > 120) strftime(clock, sizeof(clock), "%H:%M", &lt); // no seconds: calm
  tabular(clock, HEAD, sw - L, top);
  int y[2] = {top, top};
  for (int k = 0; k < n; k++) {
    const Row &r = rows[item[k]];
    const int col = colOf[r.stop & 7], x = L + col * (w + gap), right = x + w;
    int &cy = y[col];
    if (!k || rows[item[k - 1]].stop != r.stop) {
      if (cy != top) cy += stopGap;
      char name[64];
      const char *own = stops[r.stop]["label"] | "";
      strlcpy(name, *own ? own : stops[r.stop]["name"] | "", sizeof(name));
      if (!*own && isOebb(stops[r.stop])) sayName(name);
      text(name, HEAD, x, cy, w - (cy == top ? textW("00:00", HEAD) + 20 : 0));
      epd.fillRect(col ? x : 0, cy + cap(HEAD) + 9, col ? sw - x : cols == 1 ? sw : right, 3, ink);
      cy += headH;
    }
    const int f = r.kind == TRAIN ? trainF(big) : big, ch = cap(big), ny = cy + (rowH - ch) / 2; // the number's top
    // the sign
    const int sh_ = cap(3) + 18;
    sign(r, s, sizeof(s));
    epd.fillRoundRect(x, ny + (ch - sh_) / 2, signW, sh_, 6, ink);
    std::swap(ink, paper);
    text(s, 3, x + (signW - textW(s, 3)) / 2, ny + (ch - cap(3)) / 2, signW);
    std::swap(ink, paper);
    // the number
    char num[16] = "", more[64] = "";
    int numW = 0;
    const int base = ny + ch;
    auto hm = [&](time_t t, char *out) { strftime(out, 8, "%H:%M", localtime_r(&t, &lt)); };
    if (r.kind == TRAIN) {
      char t[8];
      hm(asleep || r.late == CANCELLED ? r.dep : leaves(r), num);
      if (r.late == CANCELLED) snprintf(more, sizeof(more), "%s fällt aus", r.line);
      else strlcpy(more, r.line, sizeof(more));
      if (r.late != CANCELLED && !asleep && leaves(r) != r.dep) hm(r.dep, t), strlcat(more, " statt ", sizeof(more)), strlcat(more, t, sizeof(more));
      for (int i = item[k] + 1, m = 0; compact(r) && i < rowCount && rows[i].stop == r.stop && rows[i].dest == r.dest && m < 2; i++) {
        if (rows[i].late == CANCELLED) continue;
        hm(asleep ? rows[i].dep : leaves(rows[i]), t);
        strlcat(more, m++ ? ", " : ", dann ", sizeof(more)), strlcat(more, t, sizeof(more));
      }
      numW = textW(num, f);
      text(num, f, right - numW, base - cap(f), numW + 4);
    } else {
      const int v = minutes(r, 0);
      if (asleep && r.n >= 2) { // an interval can't go stale
        snprintf(num, sizeof(num), "%d", max(1, (r.mins[r.n - 1] - r.mins[0] + (r.n - 1) / 2) / (r.n - 1)));
      } else if (v && !asleep) snprintf(num, sizeof(num), "%d", v);
      if (*num) {
        numW = textW(num, f) + unit;
        text(num, f, right - numW, ny, numW);
        text("min", 0, right - unit + 8, base - cap(0), unit);
        if (asleep) numW += unit, text("alle", 0, right - numW, base - cap(0), unit); // "alle 4 min"
      } else if (!asleep) {
        const int jf = cols > 1 ? 2 : 4;
        numW = textW("jetzt", jf), text("jetzt", jf, right - numW, ny + (ch - cap(jf)) / 2, numW + 4);
      }
      for (int m = 1; !asleep && m < r.n; m++) snprintf(more + strlen(more), sizeof(more) - strlen(more), m > 1 ? ", %d" : "dann %d", minutes(r, m));
      if (*more) strlcat(more, " min", sizeof(more));
    }
    // where it goes, and what comes after
    char to[48];
    goes(r, to, sizeof(to));
    const int room = w - tx - numW - 10;
    for (char *comma; textW(more, NOTE) > room && (comma = strrchr(more, ','));) { // fewer of the later ones before cutting one
      *comma = 0;
      if (r.kind != TRAIN) strlcat(more, " min", sizeof(more));
    }
    int tf = big > 6 ? 4 : 3;
    while (tf > 0 && textW(to, tf) > room) tf--;
    if (*more) {
      const int mf = textW(more, 0) <= room ? 0 : NOTE, h = cap(tf) + 12 + cap(mf), t0 = ny + (ch - h) / 2;
      text(to, tf, x + tx, t0, room);
      text(more, mf, x + tx, t0 + h - cap(mf), room);
    } else text(to, tf, x + tx, ny + (ch - cap(tf)) / 2, room);
    cy += rowH;
  }
  if (!n) text(!stops.size() ? "Station im Control Panel wählen" : departuresOk ? "Gerade keine Abfahrten" : "Warte auf Echtzeitdaten ...", SMALL, L, top + headH, sw - 2 * L);

  for (int i = 0, ny = sh - my - FOOTER_H - reserveH() - noteH; i < notes; i++, ny += cap(NOTE) + 10) {
    if (!i) epd.fillRect(0, ny, sw, 1, ink);
    char head[180];
    headline(infos[i], head, sizeof(head));
    text(head, NOTE, L, ny + 9, sw - 2 * L);
  }
  drawFooter();
  show(true);
}

// minutes from now to the leg's departures that haven't left; returns how many
static int ahead(const Leg &g, int *out) {
  int n = 0;
  for (int i = 0; i < g.n; i++) {
    const int m = g.mins[i] - (int)((millis() - legsAt) / 60000);
    if (m >= 0) out[n++] = m;
  }
  return n;
}
static int every(const int *m, int n) { return n < 2 ? 0 : max(1, (m[n - 1] - m[0] + (n - 1) / 2) / (n - 1)); } // the interval

static void renderRoutes() {
  JsonArrayConst routes = cfg()["routes"];
  const int n = min((int)routes.size(), MAX_ROUTES);
  int mx, my;
  matInset(mx, my);
  const int L = mx + MARGIN, R = sw - L, top = my + 2, bottom = sh - my - FOOTER_H - reserveH() - 6;
  auto sign = [&](const char *s, int f, int x, int y) { // a line's sign in font f, returns its width
    const int w = textW(s, f) + (f > 1 ? 18 : 10), h = cap(f) + (f > 1 ? 16 : 10);
    epd.fillRoundRect(x, y, w, h, f > 1 ? 6 : 4, ink);
    std::swap(ink, paper), text(s, f, x + (w - textW(s, f)) / 2, y + (h - cap(f)) / 2, w), std::swap(ink, paper);
    return w;
  };
  // the station and the time
  const int HEAD = 2, headH = cap(HEAD) + 13;
  char clock[8] = "";
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  if (lt.tm_year > 120) strftime(clock, sizeof(clock), "%H:%M", &lt);
  tabular(clock, HEAD, R, top);
  text(routes[0]["from"]["name"] | "", HEAD, L, top, R - L - textW("00:00", HEAD) - 20);
  epd.fillRect(0, top + cap(HEAD) + 10, sw, 3, ink);

  // A route: the line here and its next three departures, and under each of them the minutes the change leaves.
  // Three columns, one per departure, the first one bigger; a change that is only just enough: white on black
  const int BIG = 7, MID = 5, nameH = cap(4) + 22, r1 = cap(BIG) + 22, viaH = cap(1) + 26, r2 = cap(MID) + 20, blockH = nameH + r1 + viaH + r2;
  const int spare = bottom - top - headH - n * blockH, pad = constrain(infoCount ? 12 : spare / max(2 * n, 1), 6, 30); // air above and below a route
  const int colW = (R - L) / 3;
  auto fig = [&](int v, int f, int x, int y, bool box) { // "3 min", the unit small
    char num[8];
    snprintf(num, sizeof(num), "%d", v);
    const int w = textW(num, f);
    if (box) epd.fillRect(x - 6, y - 6, w + 12, cap(f) + 12, ink), std::swap(ink, paper);
    text(num, f, x, y, w + 4);
    if (box) std::swap(ink, paper);
    text("min", 0, x + w + (box ? 12 : 6), y + cap(f) - cap(0), 40);
  };
  bool brief = false; // one long name: the short word everywhere
  for (int r = 0; r < n; r++) brief |= textW(routes[r]["via"]["name"] | "", 1) + textW(routes[r]["name"] | "", 1) + textW("Umsteigezeit", 0) + 110 > R - L;
  int y = top + headH;
  for (int r = 0; r < n; r++) {
    JsonObjectConst route = routes[r];
    const Leg &a = legs[r][0], &b = legs[r][1];
    const int ride = route["ride"] | 3, walk = route["walk"] | 2;
    int da[24], db[24];
    const int na = ahead(a, da), nb = ahead(b, db);
    if (r) epd.fillRect(0, y, sw, 3, ink);
    y += pad;
    char s[96];
    // here: the line, where it goes, when
    int tx = L + sign(route["from"]["line"] | "", 3, L, y) + 12;
    const char *what = asleep ? "fährt alle" : ""; // awake it is a departure board, that needs no words
    text(a.towards, 4, tx, y + (cap(3) + 16 - cap(4)) / 2, R - tx - textW(what, 0) - 12);
    text(what, 0, R - textW(what, 0), y + (cap(3) + 16 - cap(0)) / 2, 200);
    y += nameH;
    if (asleep) {
      if (every(da, na)) fig(every(da, na), BIG, L, y, false);
    } else
      for (int i = 0; i < min(na, 3); i++) fig(da[i], i ? MID : BIG, L + i * colW, y + (i ? cap(BIG) - cap(MID) : 0), false);
    y += r1;
    // there: the other line, where the route ends, and the time each departure above leaves for the change
    tx = L + sign(route["via"]["line"] | "", 1, L, y) + 8;
    what = asleep ? "fährt alle" : brief ? "Umstieg" : "Umsteigezeit";
    snprintf(s, sizeof(s), "%s \xE2\x86\x92 %s", route["via"]["name"] | "", route["name"] | "");
    text(s, 1, tx, y + 5, R - tx - textW(what, 0) - 12);
    text(what, 0, R - textW(what, 0), y + 5 + cap(1) - cap(0), 200);
    y += viaH;
    if (asleep) {
      if (every(db, nb)) fig(every(db, nb), MID, L, y, false);
    } else
      for (int i = 0; i < min(na, 3); i++) {
        int next = -1; // the train to change to: the first one after the ride and the way to it
        for (int j = 0; j < nb && next < 0; j++)
          if (db[j] >= da[i] + ride + walk) next = db[j];
        const int has = next - da[i] - ride, f = i ? 3 : MID;
        if (next >= 0) fig(has, f, L + i * colW + (has <= walk ? 6 : 0), y + cap(MID) - cap(f), has <= walk);
      }
    y += r2 + pad;
  }
  if (!n) text("Route im Control Panel wählen", SMALL, L, y, R - L);
  else if (!legsAt) text("Warte auf Echtzeitdaten ...", 0, L, bottom - cap(0), R - L);

  // the notices get what is left, in a size one can read
  for (int i = 0; i < infoCount && y + 10 + lineH(1) + lineH(0) <= bottom; i++) {
    epd.fillRect(0, y, sw, i ? 1 : 3, ink);
    y += 12;
    char head[180];
    headline(infos[i], head, sizeof(head));
    y += wrap(head, 1, L, y, R - L, 2, true) * lineH(1);
    const char *body = *infos[i].brief ? infos[i].brief : infos[i].text;
    const int room = (bottom - y) / lineH(0);
    if (*body && strcmp(body, infos[i].title) && room > 0) y += wrap(body, 0, L, y, R - L, min(room, 6), true) * lineH(0);
    y += 6;
  }
  drawFooter();
  show(true);
}

// The clean look: the board as it first was. No bars, no bands: the station's name small with a dotted line, air
// between the rows, type as big as the picked stations allow. Wiener Linien and Linz only (trains have other rows)
static Fields cleanFields(int f, int deps, int colW) {
  int digit = 0;
  for (char c = '0'; c <= '9'; c++) digit = max(digit, adv(f, c));
  Fields fl = {0, 2 * digit + cap(f), digit, 0};
  for (int i = 0; i < rowCount; i++) fl.line = max(fl.line, textW(rows[i].line, f)); // as wide as the lines on the panel need it
  fl.line += cap(f);
  fl.dest = colW - fl.line - (asleep ? textW("alle 9 min", f) + cap(f) / 2 : deps * fl.dep - cap(f) / 2); // asleep: the interval
  return fl;
}
static int cleanCut(int f, int deps, int colW) { // destinations that don't fit in full
  int room = cleanFields(f, deps, colW).dest, n = 0;
  for (int i = 0; i < rowCount; i++) n += rows[i].kind != TRAIN && textW(dest(rows[i], f, room), f) > room - 4; // text() cuts at the edge
  return n;
}
// draw = false: only check whether all rows fit
static bool cleanRows(int f, int deps, int cols, int colW, int top, int bottom, bool draw) {
  JsonArrayConst stops = cfg()["stops"];
  bool single = stops.size() == 1;
  int mx, my;
  matInset(mx, my);
  const int margin = mx + 12, gap = 32; // some air to the passepartout
  const int rowH = lineH(f) + cap(f) / 4;
  const Fields fl = cleanFields(f, deps, colW);
  const int stopH = cap(SMALL) + 14, stopGap = 18; // air above a station that follows another
  int col = 0, y = top, lastStop = -1;
  for (int i = 0; i < rowCount; i++) {
    const Row &r = rows[i];
    if (r.kind == TRAIN) continue;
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
        const char *own = stops[r.stop]["label"] | "";
        int nw = text(*own ? own : stops[r.stop]["name"] | "", SMALL, x, y, colW);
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
        int v = minutes(r, k);
        snprintf(m, sizeof(m), v ? "%d" : "*", v); // * = leaving now, like on the platform
        tabular(m, f, right - (deps - 1 - k) * fl.dep, y);
      }
      text(dest(r, f, fl.dest), f, x + fl.line, y, fl.dest);
    }
    y += rowH;
  }
  return true;
}

static void renderClean() {
  JsonObjectConst c = cfg();
  int cols = constrain((int)(c["columns"] | 1), 1, 3), deps = constrain((int)(c["departures"] | 2), 1, 3);
  const int size = constrain((int)(c["size"] | 0), 0, 5); // 0: auto
  JsonArrayConst stops = c["stops"];
  int mx, my;
  matInset(mx, my);
  const int margin = mx + 12, gap = 32; // some air to the passepartout

  // header: station (or "Abfahrten") and clock, as big as the station's name allows
  time_t tt = time(nullptr);
  struct tm lt;
  localtime_r(&tt, &lt);
  char clock[12] = "", title[64];
  if (lt.tm_year > 120) strftime(clock, sizeof(clock), asleep ? "%H:%M" : "%H:%M:%S", &lt);
  oneLine(stops.size() == 1 ? (stops[0]["name"] | "") : "Abfahrten", title, sizeof(title));
  int hf = 5;
  while (hf > 2 && textW(title, hf) + tabular(clock, hf, 0, 0, false) + 2 * cap(hf) > sw - 2 * margin) hf--;
  int cw = tabular(clock, hf, sw - margin, 20 + my);
  text(title, hf, margin, 20 + my, sw - 2 * margin - cw - cap(hf));
  int top = 20 + my + cap(hf) + 18;
  divider(margin, top - 6, sw - 2 * margin);
  top += 12;

  // notices at the bottom, whole: the title and under it the complete reason. Readable (Inter 9) if they all fit
  // into half the height that way, else small; one that doesn't fit whole is left out
  const int bottom = sh - my - FOOTER_H - reserveH() - 6, budget = sh / 2;
  int nf = 0;
  auto note = [&](const Info &n, int y, bool draw) { // its height
    char head[180];
    headline(n, head, sizeof(head));
    int l = wrap(head, nf, margin, y, sw - 2 * margin, 9, draw), indent = 2 * cap(nf);
    if (n.text[0]) l += wrap(n.text, nf, margin + indent, y + lineH(nf) * l, sw - 2 * margin - indent, 40, draw);
    return lineH(nf) * l + 6;
  };
  auto height = [&](int count) { // of the first `count` notices, divider included
    int h = count ? 12 : 0;
    for (int i = 0; i < count; i++) h += note(infos[i], 0, false);
    return h;
  };
  if (height(infoCount) > budget) nf = NOTE;
  int shown = 0;
  while (shown < infoCount && height(shown + 1) <= budget) shown++;

  // size: picked (a maximum) or auto = the biggest where all departures fit with whole destinations, the fewer
  // stations the bigger. The picked columns are a maximum too. Departures come first: notices give way
  auto colW = [&](int n) { return (sw - 2 * margin - gap * (n - 1)) / n; };
  auto fits = [&](int s, int n, int notices) { return cleanRows(s, deps, n, colW(n), top, bottom - height(notices) - 4, false); };
  int f = size == 3 ? 2 : size == 4 ? 3 : size ? 4 : 5;
  if (!size) {
    int best = -1, bestCols = cols;
    for (int n = cols; n >= 1; n--) {
      int s = 5;
      while (s >= 2 && !(fits(s, n, shown) && !cleanCut(s, deps, colW(n)))) s--;
      if (s > best) best = s, bestCols = n;
    }
    cols = bestCols, f = max(best, 2);
  }
  while (shown && !fits(f, cols, shown)) shown--;
  while (f > 0 && !fits(f, cols, shown)) f--; // rather small than missing
  int infoTop = bottom - height(shown);
  if (shown) {
    divider(margin, infoTop, sw - 2 * margin);
    int y = infoTop + 12;
    for (int i = 0; i < shown; i++) y += note(infos[i], y, true);
  }
  if (!rowCount) text(!stops.size() ? "Station im Control Panel wählen" : departuresOk ? "Gerade keine Abfahrten" : "Warte auf Echtzeitdaten ...", SMALL, margin, top, sw - 2 * margin);
  cleanRows(f, deps, cols, colW(cols), top, infoTop - 4, true);
  drawFooter();
  show(true);
}

static void render() {
  sw = epd._bbep.width, sh = epd._bbep.height;
  JsonObjectConst c = cfg();
  bool light = c["theme"] == "light";
  ink = light ? BBEP_BLACK : BBEP_WHITE, paper = light ? BBEP_WHITE : BBEP_BLACK;
  int cols = constrain((int)(c["columns"] | 1), 1, 3), deps = constrain((int)(c["departures"] | 2), 1, 3);
  int size = constrain((int)(c["size"] | 0), 0, 5); // 0: auto
  epd.fillScreen(paper);
  JsonArrayConst stops = c["stops"];
  // trains that have left since the last fetch
  rowCount = std::remove_if(rows, rows + rowCount, [](const Row &r) { return r.kind == TRAIN && leaves(r) < time(nullptr) - 59; }) - rows;
  if (routesLook()) return renderRoutes();
  if (c["look"] == "clean") return renderClean();
  if (c["look"] == "calm") return renderCalm();
  int mx, my;
  matInset(mx, my);
  const int margin = MARGIN + mx, gap = COL_GAP;
  int colW = (sw - 2 * margin - gap * (cols - 1)) / cols;
  const bool tall = sh > sw;

  // header: station (or "Abfahrten") and clock, as big as the station's name allows
  time_t tt = time(nullptr);
  struct tm lt;
  localtime_r(&tt, &lt);
  char clock[12] = "", title[96]; // with seconds: also shows how fresh the frame is (redrawn every 10 s)
  if (lt.tm_year > 120) strftime(clock, sizeof(clock), asleep ? "%H:%M" : "%H:%M:%S", &lt); // asleep: when the data is from
  if (stops.size() == 1 && !isOebb(stops[0])) stationName(stops[0], 0, title, sizeof(title));
  else strlcpy(title, "Abfahrten", sizeof(title));
  int hf = 1; // the departures matter, not the title
  while (hf > 0 && textW(title, hf) + tabular(clock, hf, 0, 0, false) + 2 * cap(hf) > sw - 2 * margin) hf--;
  const int headY = my + 1;
  int top = headY + cap(hf) + 7;
  if (reserveH()) top = my + layBar(0, 1, my, title, clock) - 4; // other apps on the screen: the same head as theirs, level with it
  else {
    int cw = tabular(clock, hf, sw - margin, headY);
    text(title, hf, margin, headY, sw - 2 * margin - cw - cap(hf));
    epd.fillRect(0, top, sw, 2, ink);
  }
  const int headRule = top;
  const bool bars = rowCount && (stops.size() > 1 || rows[0].kind == TRAIN);
  top += bars ? 0 : 10; // a station's bar starts right at the line

  // notices at the bottom: small (Inter 9) but whole, the title and under it the complete reason.
  // 27.11.2026: "ich will den kompletten Grund sehen immer"). At most half the height; one that doesn't
  // fit whole is left out
  const int bottom = sh - my - FOOTER_H - reserveH() - 1;
  const int trainsWanted = constrain((int)(c["trains"] | 0), 0, TRAINS);
  perStop = trainsWanted ? trainsWanted : stops.size() > 1 ? 4 : 6; // 0: more if there is room left at the end
  const int lh = lineH(NOTE);
  const int budget = sh / 2;
  int brevity = c["info"]["brief"] | false ? 3 : 0; // 0 the whole text, 1 the short version, 2 only the headline, 3 its first line
  auto note = [&](const Info &n, int y, bool draw) { // its height
    const char *body = brevity >= 2 ? "" : brevity && n.brief[0] ? n.brief : n.text;
    static char head[180];
    headline(n, head, sizeof(head));
    if (brevity == 3) return text(head, NOTE, margin, y, sw - 2 * margin, draw), lh + 5;
    int l = wrap(head, NOTE, margin, y, sw - 2 * margin, 9, draw), indent = 2 * cap(NOTE);
    if (body[0]) l += wrap(body, NOTE, margin + indent, y + lh * l, sw - 2 * margin - indent, 40, draw);
    return lh * l + 5;
  };
  auto height = [&](int count) { // of the first `count` notices, divider included
    int h = count ? 8 : 0;
    for (int i = 0; i < count; i++) h += note(infos[i], 0, false);
    return h;
  };
  // A picked number of trains that also fits one per line in a readable size: that, it is much bigger than two
  // side by side. "As many as fit" stays side by side, there the number counts
  pairPer = 1;
  if (!trainsWanted || !rows_(2, deps, cols, colW, top, bottom - 4, false)) pairPer = 2;
  bool trains = false, others = !rowCount;
  for (int i = 0; i < rowCount; i++) if (!compact(rows[i])) (rows[i].kind == TRAIN ? trains : others) = true;
  auto wide = [&](int s) {
    return (!others || fields(s, deps, colW).dest >= 8 * adv(s, 'e')) && (!trains || fields(s, deps, colW, true).dest >= 8 * adv(s, 'e'));
  };
  // the picked columns are a maximum: fewer if they cut many names, like two in portrait ("Hei", "Hü")
  while (cols > 1 && cut(0, deps, colW) * 3 > rowCount) {
    const int w = (sw - 2 * margin - gap * (cols - 2)) / (cols - 1);
    if (!rows_(0, deps, cols - 1, w, top, bottom - 4, false)) break;
    cols--, colW = w;
  }
  // not all of them fit in full next to the departures: shorter ones before leaving any out
  int smallest = size ? constrain(size - 1, 2, 4) : 2;
  auto fewestCuts = [&](int f) { // a picked size is the most it may be: smaller if that cuts fewer names
    for (int s = f - 1; s >= (cols > 1 ? 0 : 1); s--)
      if (cut(s, deps, colW) < cut(f, deps, colW)) f = s;
    return f;
  };
  while (smallest > 0 && !wide(smallest)) smallest--;
  smallest = fewestCuts(smallest);
  while (smallest > 0 && !rows_(smallest, deps, cols, colW, top, bottom - 4, false)) smallest--;
  while (brevity < 3 && (height(infoCount) > budget || !rows_(smallest, deps, cols, colW, top, bottom - height(infoCount) - 4, false))) brevity++;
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
      int w = (sw - 2 * margin - gap * (n - 1)) / n, s = 5;
      while (s >= 2 && !(rows_(s, deps, n, w, top, bottom - height(shown) - 4, false) && whole(s, deps, w))) s--;
      if (s >= 2 && s > best) best = s, bestCols = n;
      // nothing fits whole anywhere (one long name is enough): the layout that cuts the fewest
      if (best < 0 && rows_(2, deps, n, w, top, bottom - 4, false) && cut(2, deps, w) < least) least = cut(2, deps, w), bestCols = n;
    }
    cols = bestCols, colW = (sw - 2 * margin - gap * (cols - 1)) / cols;
  }
  int f = size == 3 ? 2 : size == 4 ? 3 : size ? 4 : 5; // small, medium, large; auto: a size bigger when few stations leave the room
  while (f > 0 && !wide(f)) f--;
  auto fits = [&](int s, int notices) { return rows_(s, deps, cols, colW, top, bottom - height(notices) - 4, false); };
  if (!size) {
    int floor = min(f, 2);
    while (f > floor && !(fits(f, shown) && whole(f, deps, colW))) f--;
  }
  f = fewestCuts(f);
  while (f > 0 && !fits(f, 0)) f--; // rather small than missing
  while (perStop > 1 && !fits(f, 0)) perStop--; // rather fewer trains than a station missing
  int fewer = shown; // notices only give way when that gets every departure on the panel
  while (fewer && !fits(f, fewer)) fewer--;
  if (fits(f, fewer)) shown = fewer;
  for (const int cuts = cut(f, deps, colW); !trainsWanted && perStop < TRAINS;) {
    perStop++;
    if (fits(f, shown) && cut(f, deps, colW) <= cuts) continue;
    perStop--;
    break;
  }
  int infoTop = bottom - height(shown);
  if (shown) {
    epd.fillRect(0, infoTop, sw, 2, ink);
    int y = infoTop + 8;
    for (int i = 0; i < shown; i++) {
      if (i) hairline(0, y - 6, sw);
      y += note(infos[i], y, true);
    }
  }
  if (!rowCount) text(!stops.size() ? "Station im Control Panel wählen" : departuresOk ? "Gerade keine Abfahrten" : "Warte auf Echtzeitdaten ...", SMALL, margin, top, sw - 2 * margin);
  rows_(f, deps, cols, colW, top, infoTop - 4, true);
  for (int i = 1; i < cols; i++) epd.fillRect(margin + i * (colW + gap) - gap / 2, headRule, 1, infoTop - headRule, ink);

  drawFooter();
  show(true);
}

void transitStart() {
  for (JsonObject s : config["transit"]["stops"].as<JsonArray>())
    if (s["to"].is<JsonObject>()) { // a web page from before there could be several
      JsonDocument one;
      one.add(s["to"]);
      s["to"] = one;
    }
  rowCount = infoCount = nationCount = 0;
  nationAt = 0; // other stations maybe: again, but after the first picture, it takes a while
  legsAt = 0;
  departuresOk = routesLook() ? fetchRoutes() : fetchDepartures();
  fetchInfos();
  render();
}

uint32_t transitTick() {
  if (millis() - fetchedAt >= DEPARTURES_MS || !departuresOk) departuresOk = routesLook() ? fetchRoutes() : fetchDepartures();
  bool oebb = false;
  for (JsonObjectConst s : cfg()["stops"].as<JsonArrayConst>()) oebb |= isOebb(s);
  oebb = oebb && noticesFrom("oebb");
  const bool nationDue = oebb && (!nationAt || millis() - nationAt >= NATION_MS);
  if (nationDue) fetchNation(cfg()["stops"]);
  if (nationDue || millis() - infoAt >= INFO_MS) fetchInfos(); // all: after a sleep all are due
  render(); // the clock and the countdowns age between fetches; unchanged frames are skipped
  return 10000;
}
