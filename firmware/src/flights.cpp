// Flight radar: map background from the browser (/bg/flights.bin), planes from adsb.fi (adsb.lol if
// that fails) on top. Routes from Flightradar24 when there's an API key, else adsbdb.com.
// Positions are fetched every FETCH_MS and dead-reckoned in between, so planes move every tick.
// Projection must match ui/src/web/flights.ts: equirectangular around the center,
// radius km = half the screen height.
//
// config.flights: lat, lon, radius (km), labels ("callsign" | "full" | "none"),
//                 size (0.7 small, 1 medium, 1.4 large), trails, home (you-are-here at the map center + the nearest plane),
//                 fr24Key (Flightradar24 API token, never sent back by /api/config), fr24Budget (credits per day)
#include <HTTPClient.h>
#include <algorithm>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "Fonts/Courier_Prime_10.h"
#include "Fonts/Courier_Prime_16.h"
#include "Fonts/Limelight_10.h"
#include "Fonts/Limelight_16.h"
#include "Fonts/Lora_10.h"
#include "Fonts/Lora_16.h"
#include "Fonts/Roboto_Black_10.h"
#include "Fonts/Roboto_Black_16.h"
#include "Fonts/Roboto_Thin_16.h"
#include "frame.h"
#include "roots.h"

#define FETCH_MS 15000
#define TICK_MS 3000
#define MAX_PLANES 128
#define TRAIL 40 // max trail points, the style picks how many
#define STALE_MS 60000 // dead reckoning stops being honest after a minute
#define KM_PER_DEG 111.32f
// the screen in the current rotation: 800 x 480, or 480 x 800 in portrait (480 px wide buffer rows)
#define SW epd._bbep.width
#define SH epd._bbep.height

struct Plane {
  char hex[7];
  char flight[9];
  char type[5]; // ICAO type, A20N, B738, ...
  float lat, lon, track, gs; // gs in knots
  int alt;                   // ft
  uint32_t at;               // millis() of the position
  int16_t tx[TRAIL], ty[TRAIL]; // trail in screen px, oldest first
  uint8_t trail;
  bool seen;    // in the latest fetch
  bool labeled; // lx/ly hold where its label sat last time
  int16_t lx, ly;
  int16_t x, y, r; // this frame
  int16_t dx, dy, dtrack; // where and how it's drawn: only moves in steps, see render()
  bool drawn;
};

static Plane planes[MAX_PLANES];
static int count = 0;
static uint32_t lastFetch = 0;
static uint32_t retryAt = 0, backoff = 0; // after a failure: 5 s (the first TLS after boot often fails), doubling up to 10 min
static float lat0, lon0, ppk, cx = W / 2, cy = H / 2; // center (geo and px) and px per km
static float iconSize;
static bool trails, home;
static String labels;

// the map style's overlay, from /bg/flights.json (see ui/src/web/styles.ts)
static struct {
  int paper = BBEP_WHITE, ink = BBEP_BLACK;
  String plane = "silhouette", label = "mono", trail = "dots", caption = "none", title;
  bool labelBox = true, upper = false;
  int trailLen = 6;
  float planeScale = 1;
  int ml = 0, mt = 0, mr = 0, mb = 0; // print margins, multiples of 8, restored from the background
} st;
static uint8_t *bg = nullptr; // the background in RAM: re-reading flash every tick is slow

static void project(float lat, float lon, int &x, int &y) {
  x = cx + (lon - lon0) * KM_PER_DEG * cosf(lat0 * DEG_TO_RAD) * ppk;
  y = cy - (lat - lat0) * KM_PER_DEG * ppk;
}

// Position sources, tried in order. Same readsb JSON, different list key. adsb.fi: open data, 1 req/s.
// adsb.lol only as a fallback: 500 requests per IP and day, the radar needs ~5800.
// Flightradar24 positions cost 8 credits per plane and call: the $9 plan would last ~3 days.
static const struct Source {
  const char *name, *url, *list;
} sources[] = {
    {"adsb.fi", "https://opendata.adsb.fi/api/v2/lat/%.4f/lon/%.4f/dist/%d", "aircraft"},
    {"adsb.lol", "https://api.adsb.lol/v2/point/%.4f/%.4f/%d", "ac"},
};

static bool fetchFrom(const Source &s) {
  float radius = config["flights"]["radius"] | 25.0f;
  float nm = sqrtf(sq(radius * SW / SH) + sq(radius)) / 1.852f; // screen diagonal
  char url[96];
  snprintf(url, sizeof(url), s.url, lat0, lon0, (int)ceilf(nm));

  WiFiClientSecure tls;
  tls.setInsecure(); // ponytail: public read-only data, no CA bundle; pin the cert if it ever matters
  HTTPClient http;
  http.begin(tls, url);
  http.setTimeout(8000);
  int code = http.GET();
  netResult(code == 200);
  if (code != 200) {
    Serial.printf("%s -> %d\n", s.name, code);
    http.end();
    return false;
  }
  JsonDocument filter;
  JsonObject f = filter[s.list].add<JsonObject>();
  for (const char *k : {"hex", "flight", "t", "lat", "lon", "track", "gs", "alt_baro", "seen_pos"}) f[k] = true;
  JsonDocument doc;
  // the whole body first (getString() also undoes chunked encoding): parsing the TLS stream ended early
  // ("IncompleteInput", 15.12.2026), and adsb.lol answers HTTP/1.0 with 426
  DeserializationError err = deserializeJson(doc, http.getString(), DeserializationOption::Filter(filter));
  http.end();
  if (err) {
    Serial.printf("%s json: %s\n", s.name, err.c_str());
    return false;
  }

  for (int i = 0; i < count; i++) planes[i].seen = false;
  uint32_t now = millis();
  for (JsonObject a : doc[s.list].as<JsonArray>()) {
    if (!a["lat"].is<float>()) continue; // no position
    // the query is a circle around the screen: corners beyond it would fill the slots (the API sorts
    // by nothing useful, a full list once showed only the western half)
    int x, y;
    project(a["lat"], a["lon"], x, y);
    if (x < -40 || x > SW + 40 || y < -40 || y > SH + 40) continue;
    const char *hex = a["hex"] | "";
    Plane *p = nullptr;
    for (int i = 0; i < count && !p; i++)
      if (!strcmp(planes[i].hex, hex)) p = &planes[i];
    if (!a["alt_baro"].is<int>()) { // "ground": landed, gone right away instead of after STALE_MS
      if (p) p->at = now - STALE_MS - 1;
      continue;
    }
    if (!p) {
      if (count == MAX_PLANES) continue;
      p = &planes[count++];
      memset(p, 0, sizeof(Plane));
      strlcpy(p->hex, hex, sizeof(p->hex));
    }
    strlcpy(p->flight, a["flight"] | "", sizeof(p->flight));
    for (int i = strlen(p->flight) - 1; i >= 0 && p->flight[i] == ' '; i--) p->flight[i] = 0;
    // third-party data that ends up in URLs (adsbdb, FR24 with the key in the header): A-Z 0-9 only
    for (const char *c = p->flight; *c; c++)
      if (!isupper(*c) && !isdigit(*c)) p->flight[0] = 0;
    p->lat = a["lat"];
    p->lon = a["lon"];
    p->track = a["track"] | p->track;
    p->gs = a["gs"] | 0.0f;
    p->alt = a["alt_baro"];
    strlcpy(p->type, a["t"] | "", sizeof(p->type));
    p->at = now - (uint32_t)((a["seen_pos"] | 0.0f) * 1000);
    p->seen = true;
  }
  // drop planes that left. One missing from a single answer (receiver gaps) flies on dead-reckoned
  // until STALE_MS, otherwise planes blink out and lose their trail
  int n = 0;
  for (int i = 0; i < count; i++)
    if (planes[i].seen || now - planes[i].at <= STALE_MS) planes[n++] = planes[i];
  count = n;
  Serial.printf("%s: %d planes\n", s.name, count);
  return true;
}

// false on failure (or while backing off); the caller tries again on a later tick
static bool fetch() {
  if ((int32_t)(millis() - retryAt) < 0) return false;
  for (const Source &s : sources)
    if (fetchFrom(s)) return backoff = 0, true;
  backoff = constrain(backoff * 2, 5000u, 600000u);
  retryAt = millis() + backoff;
  Serial.printf("no position source answered, next try in %us\n", backoff / 1000);
  return false;
}

// position now, dead-reckoned from the last fix
static void current(const Plane &p, int &x, int &y) {
  float km = p.gs * 1.852f * (millis() - p.at) / 3600000.0f;
  float t = p.track * DEG_TO_RAD;
  float lat = p.lat + km * cosf(t) / KM_PER_DEG;
  float lon = p.lon + km * sinf(t) / (KM_PER_DEG * cosf(p.lat * DEG_TO_RAD));
  project(lat, lon, x, y);
}

static void thickLine(float x1, float y1, float x2, float y2, int w, int color) {
  for (int d = -(w / 2); d <= w / 2; d++) {
    epd.drawLine(x1 + d, y1, x2 + d, y2, color);
    epd.drawLine(x1, y1 + d, x2, y2 + d, color);
  }
}

// filled triangle as a fan of lines from the apex: bb_epaper has no fillTriangle
static void fillTri(float ax, float ay, float bx, float by, float cx2, float cy2, int color) {
  int n = max(abs(bx - cx2), abs(by - cy2)) * 2 + 1;
  for (int i = 0; i <= n; i++) epd.drawLine(ax, ay, bx + (cx2 - bx) * i / n, by + (cy2 - by) * i / n, color);
}

// the plane symbol of the style, nose along the track; returns its radius (for labels)
static int drawPlane(int x, int y, float track, float s) {
  float t = track * DEG_TO_RAD, dx = sinf(t), dy = -cosf(t); // screen: y down
  float px = -dy, py = dx;                                   // perpendicular
  auto P = [&](float along, float across, float &ox, float &oy) {
    ox = x + (dx * along + px * across) * s;
    oy = y + (dy * along + py * across) * s;
  };
  int w = max(2, (int)roundf(3 * s)), r = 14 * s;
  float ax, ay, bx, by, qx, qy;
  if (st.plane == "dot") {
    r = 7 * s;
    epd.fillCircle(x, y, r, st.paper);
    epd.fillCircle(x, y, 4 * s, st.ink);
    return r;
  }
  if (st.plane == "blip") { // radar blip: dot with a heading tick, ring around
    r = 12 * s;
    epd.fillCircle(x, y, r, st.paper);
    epd.drawCircle(x, y, 9 * s, st.ink);
    epd.fillCircle(x, y, 3 * s, st.ink);
    P(4, 0, ax, ay), P(16, 0, bx, by), thickLine(ax, ay, bx, by, 2, st.ink);
    return r;
  }
  if (st.plane == "cross") { // a star-like cross, slightly rotated with the track
    r = 10 * s;
    epd.fillCircle(x, y, r, st.paper);
    P(9, 0, ax, ay), P(-9, 0, bx, by), thickLine(ax, ay, bx, by, 2, st.ink);
    P(0, 9, ax, ay), P(0, -9, bx, by), thickLine(ax, ay, bx, by, 2, st.ink);
    epd.fillCircle(x, y, 2, st.ink);
    return r;
  }
  if (st.plane == "triangle") { // a clean arrowhead
    r = 12 * s;
    epd.fillCircle(x, y, r, st.paper);
    P(11, 0, ax, ay), P(-8, -7, bx, by), P(-8, 7, qx, qy);
    fillTri(ax, ay, bx, by, qx, qy, st.ink);
    return r;
  }
  epd.fillCircle(x, y, r, st.paper); // silhouette: halo so planes stay readable on roads and hatching
  P(13, 0, ax, ay), P(-11, 0, bx, by), thickLine(ax, ay, bx, by, w, st.ink);
  for (int side : {-1, 1}) { // swept wings and tailplane, so it reads as a plane and not as an X
    P(4, 0, ax, ay), P(-3, 12 * side, bx, by), thickLine(ax, ay, bx, by, w, st.ink);
    P(-8, 0, ax, ay), P(-11, 5 * side, bx, by), thickLine(ax, ay, bx, by, max(2, w - 1), st.ink);
  }
  return r;
}

// A contrail: one thin line, solid at the plane, dissolving towards its tail. 1 bit can't fade, so
// it dithers: a pixel stays when a hash of its screen position is below the density there. Hash by
// position, not by index along the trail, so a pixel that stays keeps staying (no partial-refresh
// shimmer); only the tail end changes as the plane moves on.
#define CONTRAIL 12 // points, ~8 px apart: ~100 px of trail, whatever the style asks for
static void drawTrail(const Plane &p) {
  if (st.trail == "none") return;
  int from = max(0, p.trail - min(st.trailLen, CONTRAIL)), n = p.trail - from;
  for (int k = from + 1; k < p.trail; k++) {
    int x0 = p.tx[k - 1], y0 = p.ty[k - 1], dx = p.tx[k] - x0, dy = p.ty[k] - y0;
    int steps = max(max(abs(dx), abs(dy)), 1);
    for (int s = 0; s < steps; s++) {
      float f = (k - 1 - from + (float)s / steps) / (n - 1); // 0 at the tail, 1 at the plane
      int x = x0 + dx * s / steps, y = y0 + dy * s / steps;
      uint32_t h = (x * 73856093u) ^ (y * 19349663u);
      h ^= h >> 13, h *= 0x5bd1e995u, h ^= h >> 15;
      if ((h & 255) < f * f * 256) epd.drawPixel(x, y, st.ink);
    }
  }
}

// --- routes: callsign AUA69 -> "OS69 VIE>RAK" via adsbdb.com, cached (also misses) -------------
// adsbdb's routes come from a static callsign table and are often stale (EWG1NT "DUS>TFS" while
// circling Vienna, EXS23R "LCA>MAN" landing in Vienna from Manchester). A route only counts when it fits
// the plane: the detour via its position at most 15% + 150 km, below 15000 ft (climbing or descending)
// close enough to one end to get there at ~3 NM per 1000 ft, above that heading roughly for the
// destination. Catches most wrong ones, not all.

struct Route {
  char callsign[9];
  char text[24]; // empty: unknown, show the callsign
};
#define ROUTES 160
static Route routes[ROUTES];
static int routeCount = 0, routeNext = 0; // ring buffer once full

static const Route *routeFor(const char *callsign) {
  for (int i = 0; i < routeCount; i++)
    if (!strcmp(routes[i].callsign, callsign)) return &routes[i];
  return nullptr;
}

static float km(float la1, float lo1, float la2, float lo2) { // great circle
  float a = sq(sinf((la2 - la1) * DEG_TO_RAD / 2)) + cosf(la1 * DEG_TO_RAD) * cosf(la2 * DEG_TO_RAD) * sq(sinf((lo2 - lo1) * DEG_TO_RAD / 2));
  return 2 * 6371 * asinf(sqrtf(min(a, 1.0f)));
}

static float bearing(float la1, float lo1, float la2, float lo2) {
  float y = sinf((lo2 - lo1) * DEG_TO_RAD) * cosf(la2 * DEG_TO_RAD);
  float x = cosf(la1 * DEG_TO_RAD) * sinf(la2 * DEG_TO_RAD) - sinf(la1 * DEG_TO_RAD) * cosf(la2 * DEG_TO_RAD) * cosf((lo2 - lo1) * DEG_TO_RAD);
  return atan2f(y, x) * RAD_TO_DEG;
}

// why a route doesn't fit the plane, nullptr when it does
static const char *misfit(const Plane &p, float oLat, float oLon, float dLat, float dLon) {
  float fromO = km(oLat, oLon, p.lat, p.lon), toD = km(p.lat, p.lon, dLat, dLon);
  if (fromO + toD > km(oLat, oLon, dLat, dLon) * 1.15f + 150) return "not on the way";
  if (p.alt < 15000) return min(fromO, toD) > p.alt / 1000.0f * 3 * 1.852f * 1.5f + 30 ? "too low for that far out" : nullptr;
  float off = fabsf(fmodf(bearing(p.lat, p.lon, dLat, dLon) - p.track + 540, 360) - 180);
  return off > 60 ? "heading elsewhere" : nullptr;
}

static Route &newRoute(const char *callsign) {
  Route &r = routes[routeNext];
  routeNext = (routeNext + 1) % ROUTES;
  routeCount = min(routeCount + 1, ROUTES);
  strlcpy(r.callsign, callsign, sizeof(r.callsign));
  r.text[0] = 0;
  return r;
}

// Flightradar24 "flight summary": filed routes, right where adsbdb guesses. Up to 15 callsigns per
// call, 2 credits per returned flight (1 when nothing comes back). Explorer plan: 30000 credits a
// month, 10 calls a minute. A daily budget keeps it inside the plan; past it adsbdb takes over.
static int fr24Used = 0, fr24Day = -1;
static uint32_t fr24Last = 0, fr24Pause = 0;
static bool fr24Off = false; // key rejected or out of credits: until the config changes

static bool fr24Routes() {
  const char *key = config["flights"]["fr24Key"] | "";
  int budget = config["flights"]["fr24Budget"] | 900;
  time_t now = time(nullptr);
  struct tm t;
  gmtime_r(&now, &t);
  if (!*key || fr24Off || t.tm_year < 120) return false; // no key, or no clock yet (the query needs one)
  if (t.tm_yday != fr24Day) fr24Day = t.tm_yday, fr24Used = 0;
  if (fr24Used + 30 > budget) return false;
  if ((int32_t)(millis() - fr24Pause) < 0) return false; // it failed a moment ago: adsbdb meanwhile
  if (millis() - fr24Last < 7000) return true; // 10 calls a minute; adsbdb waits too
  // the callsigns without a route, up to 15
  const char *batch[15];
  int n = 0;
  for (int i = 0; i < count && n < 15; i++) {
    const char *cs = planes[i].flight;
    bool dup = false;
    for (int k = 0; k < n && !dup; k++) dup = !strcmp(batch[k], cs);
    if (cs[0] && !dup && !routeFor(cs)) batch[n++] = cs;
  }
  if (!n) return true;
  fr24Last = millis();
  // charge before asking: a failed parse or a dropped connection may still have cost credits.
  // Each callsign can come back with earlier legs too; the extra gets added once it's known.
  fr24Used += n * 2;

  char from[24], to[24];
  time_t start = now - 14 * 3600; // long-haul flights took off up to ~14 h ago
  struct tm ts;
  strftime(from, sizeof(from), "%Y-%m-%dT%H:%M:%S", gmtime_r(&start, &ts));
  strftime(to, sizeof(to), "%Y-%m-%dT%H:%M:%S", &t);
  String url = String("https://fr24api.flightradar24.com/api/flight-summary/full?flight_datetime_from=") + from +
               "&flight_datetime_to=" + to + "&callsigns=";
  for (int k = 0; k < n; k++) url += (k ? "," : "") + String(batch[k]);

  WiFiClientSecure tls;
  tls.setCACert(FR24_ROOTS); // the key goes along: verify who we talk to
  HTTPClient http;
  http.begin(tls, url);
  http.setTimeout(8000);
  http.addHeader("Accept", "application/json");
  http.addHeader("Accept-Version", "v1");
  http.addHeader("Authorization", String("Bearer ") + key);
  int code = http.GET();
  if (code != 200) {
    http.end();
    Serial.printf("fr24 -> %d%s\n", code, code == 401 || code == 402 ? ", off until the config changes (key or credits)" : "");
    if (code == 401 || code == 402) fr24Off = true;
    fr24Pause = millis() + 300000; // 5 min, not the same batch again every 7 s
    return false; // adsbdb this tick
  }
  JsonDocument filter;
  JsonObject f = filter["data"].add<JsonObject>();
  for (const char *k : {"flight", "callsign", "orig_iata", "dest_iata", "dest_iata_actual", "flight_ended"}) f[k] = true;
  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, http.getString(), DeserializationOption::Filter(filter));
  http.end();
  if (err) {
    Serial.printf("fr24 json: %s\n", err.c_str());
    fr24Pause = millis() + 300000;
    return false;
  }
  JsonArray data = doc["data"];
  fr24Used += max((int)data.size() - n, 0) * 2; // earlier legs beyond the n already charged
  // every asked callsign gets an entry, also the ones FR24 doesn't know (GA, military): no asking again
  for (int k = 0; k < n; k++) {
    Route &r = newRoute(batch[k]);
    for (JsonObject d : data) {
      if (strcmp(d["callsign"] | "", batch[k]) || (d["flight_ended"] | false)) continue; // an earlier leg
      // dest_iata_actual: where it's really going after a diversion
      const char *no = d["flight"] | "", *o = d["orig_iata"] | "", *de = d["dest_iata_actual"] | (d["dest_iata"] | "");
      if (*o && *de) snprintf(r.text, sizeof(r.text), "%s %s>%s", *no ? no : batch[k], o, de);
      else if (*no) strlcpy(r.text, no, sizeof(r.text));
    }
    Serial.printf("route %s: %s (fr24)\n", batch[k], r.text[0] ? r.text : "unknown");
  }
  Serial.printf("fr24: %d credits today of %d\n", fr24Used, budget);
  return true;
}

int fr24CreditsToday() { return fr24Used; } // for /api/status

// one lookup per call: every TLS handshake blocks the loop for ~1 s
static void lookupOneRoute() {
  if (fr24Routes()) return;
  const Plane *p = nullptr;
  for (int i = 0; i < count && !p; i++)
    if (planes[i].flight[0] && !routeFor(planes[i].flight)) p = &planes[i];
  if (!p) return;
  const char *cs = p->flight;
  Route &r = newRoute(cs);

  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data, see fetch()
  HTTPClient http;
  http.begin(tls, String("https://api.adsbdb.com/v0/callsign/") + cs);
  http.setTimeout(5000);
  if (http.GET() == 200) {
    JsonDocument filter;
    JsonObject fr = filter["response"]["flightroute"].to<JsonObject>();
    fr["callsign_iata"] = true;
    for (const char *end : {"origin", "destination"})
      for (const char *k : {"iata_code", "latitude", "longitude"}) fr[end][k] = true;
    JsonDocument doc;
    if (!deserializeJson(doc, http.getString(), DeserializationOption::Filter(filter))) {
      JsonObject f = doc["response"]["flightroute"], o = f["origin"], d = f["destination"];
      // a flight number is digits (OS69); "EW1NT" is just the callsign with the IATA prefix, keep EWG1NT
      const char *no = f["callsign_iata"] | "";
      bool digits = strlen(no) > 2 && !(isdigit(no[0]) && isdigit(no[1])); // airline prefix: W6, U2, OS, never 16
      for (const char *c = no + 2; *c && digits; c++) digits = isdigit(*c);
      if (!digits) no = cs;
      const char *from = o["iata_code"] | "", *to = d["iata_code"] | "";
      const char *why = *from && *to ? misfit(*p, o["latitude"], o["longitude"], d["latitude"], d["longitude"]) : "no airports";
      if (!why) snprintf(r.text, sizeof(r.text), "%s %s>%s", no, from, to);
      else if (digits) strlcpy(r.text, no, sizeof(r.text));
      if (*from && *to && why) Serial.printf("route %s: %s>%s %s at %d ft, dropped\n", cs, from, to, why, p->alt);
    }
  }
  http.end();
  Serial.printf("route %s: %s\n", cs, r.text[0] ? r.text : "unknown");
}

// flight number + route when known, else the callsign
static const char *labelId(const Plane &p) {
  const Route *r = routeFor(p.flight);
  return r && r->text[0] ? r->text : p.flight;
}

struct Rect {
  int x, y, w, h;
  bool hits(const Rect &o) const { return x < o.x + o.w && o.x < x + w && y < o.y + o.h && o.y < y + h; }
};

// font by role and name: small for labels, big for the caption. "tiny" is the built-in 8x8 pixel font
static void setFont(const String &name, bool big) {
  if (name == "tiny") return (void)epd.setFont(FONT_8x8);
  if (name == "serif") return (void)epd.setFont(big ? Lora_16 : Lora_10);
  if (name == "sans") return (void)epd.setFont(big ? Roboto_Black_16 : Roboto_Black_10);
  if (name == "thin") return (void)epd.setFont(big ? Roboto_Thin_16 : Roboto_Black_10);
  if (name == "deco") return (void)epd.setFont(big ? Limelight_16 : Limelight_10);
  epd.setFont(big ? Courier_Prime_16 : Courier_Prime_10);
}

static void textBox(const String &font, const char *s, BB_RECT &r) {
  if (font == "tiny") r = {0, 0, (int)strlen(s) * 8, 8};
  else epd.getStringBox(s, &r);
}

static String styled(const char *s) {
  String t = s;
  if (st.upper) t.toUpperCase();
  return t;
}

// one line in the board's 6x8 font, the same for every plane: "OS69 MUC>VIE", "FL340" appended with "full"
static void labelText(const Plane &p, char *text) {
  int n = snprintf(text, 32, "%s", styled(labelId(p)).c_str());
  if (labels == "full")
    snprintf(text + n, 32 - n, p.alt >= 10000 ? " FL%d" : " %dft", p.alt >= 10000 ? (p.alt + 50) / 100 : p.alt);
}

// Labels stay where they are as long as their plane is close and nothing overlaps: unchanged pixels
// don't flicker in a partial refresh. Otherwise the first free spot of 8 around the plane wins.
static void placeLabels(Rect *placed, int &n, const Rect &area) {
  // nearest to the center first: when it gets crowded, the outer ones go without
  int order[MAX_PLANES];
  for (int i = 0; i < count; i++) order[i] = i;
  auto d2 = [](const Plane &p) { return sq(p.x - cx) + sq(p.y - cy); };
  std::sort(order, order + count, [&](int a, int b) { return d2(planes[a]) < d2(planes[b]); });
  for (int oi = 0; oi < count; oi++) {
    Plane &p = planes[order[oi]];
    if (p.r == 0 || !p.flight[0] || labels == "none" || st.label == "none") {
      p.labeled = false;
      continue;
    }
    char text[32];
    labelText(p, text);
    int w = strlen(text) * 6 + 4, h = 12; // 2 px air around the 6x8 cell
    int g = p.r + 1;
    Rect cand[9] = {
        {p.lx, p.ly, w, h},                        // where it was
        {p.x + g, p.y - h / 2, w, h},              // right
        {p.x - g - w, p.y - h / 2, w, h},          // left
        {p.x + g - 6, p.y - g - h + 6, w, h},      // top right
        {p.x + g - 6, p.y + g - 6, w, h},          // bottom right
        {p.x - g - w + 6, p.y - g - h + 6, w, h},  // top left
        {p.x - g - w + 6, p.y + g - 6, w, h},      // bottom left
        {p.x - w / 2, p.y - g - h, w, h},          // above
        {p.x - w / 2, p.y + g, w, h},              // below
    };
    bool found = false;
    for (int c = p.labeled ? 0 : 1; c < 9 && !found; c++) {
      Rect r = cand[c];
      if (r.x < area.x || r.y < area.y || r.x + r.w > area.x + area.w || r.y + r.h > area.y + area.h) continue;
      // the old spot only while the plane is still next to it
      int dx = max(max(r.x - p.x, 0), p.x - (r.x + r.w)), dy = max(max(r.y - p.y, 0), p.y - (r.y + r.h));
      if (c == 0 && dx * dx + dy * dy > (g + 10) * (g + 10)) continue;
      bool free = true;
      for (int k = 0; k < n && free; k++) free = !r.hits(placed[k]);
      for (int k = 0; k < count && free; k++)
        if (planes[k].r) free = !r.hits({planes[k].x - planes[k].r, planes[k].y - planes[k].r, 2 * planes[k].r, 2 * planes[k].r});
      if (!free) continue;
      found = true;
      placed[n++] = r;
      p.lx = r.x, p.ly = r.y;
      if (st.labelBox) epd.fillRect(r.x, r.y, r.w, r.h, st.paper);
      epd.setFont(FONT_6x8); // built-in: draws from the top
      epd.setTextColor(st.ink, st.labelBox ? st.paper : BBEP_TRANSPARENT);
      epd.setCursor(r.x + 2, r.y + 2);
      epd.print(text);
    }
    p.labeled = found; // no free spot: no label this frame, better than a pile-up
  }
}

// You are here (the map center) and the nearest plane: dotted line to it, a box with what it is.
// The box is reserved before the labels, so they keep out of it.
static void drawHome(Rect *placed, int &n, const Rect &area) {
  Plane *near = nullptr;
  float best = 1e9;
  for (int i = 0; i < count; i++) {
    float d = hypotf(planes[i].x - cx, planes[i].y - cy);
    if (planes[i].r && d < best) best = d, near = &planes[i];
  }
  if (near) {
    float dx = near->x - cx, dy = near->y - cy, len = max(best, 1.0f);
    for (float t = 8; t < len - near->r - 2; t += 3) epd.drawPixel(cx + dx * t / len, cy + dy * t / len, st.ink);
  }
  // you are here: a small dot with a halo, so it reads over roads
  epd.fillCircle(cx, cy, 5, st.paper);
  epd.fillCircle(cx, cy, 3, st.ink);
  placed[n++] = {(int)cx - 6, (int)cy - 6, 12, 12};
  if (!near) return;

  char l1[32], l2[32];
  snprintf(l1, sizeof(l1), "%s", styled(labelId(*near)).c_str());
  float km = best / ppk;
  int fl = (near->alt + 50) / 100;
  snprintf(l2, sizeof(l2), near->alt >= 10000 ? "%s FL%d %.*f km" : "%s %d ft %.*f km", near->type[0] ? near->type : "?",
           near->alt >= 10000 ? fl : near->alt, km < 10 ? 1 : 0, km);
  Rect r = {area.x + 8, area.y + 8, (int)max(strlen(l1), strlen(l2)) * 8 + 12, 40};
  epd.fillRect(r.x, r.y, r.w, r.h, st.paper);
  epd.drawRect(r.x, r.y, r.w, r.h, st.ink);
  epd.setFont(FONT_6x8);
  epd.setTextColor(st.ink, st.paper);
  epd.setCursor(r.x + 6, r.y + 5);
  epd.print("NEAREST");
  epd.setFont(FONT_8x8);
  epd.setCursor(r.x + 6, r.y + 16);
  epd.print(l1);
  epd.setCursor(r.x + 6, r.y + 27);
  epd.print(l2);
  placed[n++] = r;
}

// copy the margins back from the background: planes and labels never spill over the print's edge
static void restoreMargins() {
  uint8_t *buf = (uint8_t *)epd.getBuffer();
  const int pitch = SW / 8;
  for (int y = 0; y < SH; y++) {
    uint8_t *d = buf + y * pitch, *s = bg + y * pitch;
    if (y < st.mt || y >= SH - st.mb) memcpy(d, s, pitch);
    else {
      memcpy(d, s, st.ml / 8);
      memcpy(d + pitch - st.mr / 8, s + pitch - st.mr / 8, st.mr / 8);
    }
  }
}

// "Vienna · 23:41 · 9 aircraft" in the bottom margin, the settings address small on the right
static void drawCaption(int visible) {
  int mx, my;
  matInset(mx, my);
  if (st.caption == "none" || st.mb - my < 32) return drawFooter();
  char clock[8] = "";
  struct tm t;
  if (getLocalTime(&t, 0)) strftime(clock, sizeof(clock), "%H:%M", &t);
  // the built-in pixel font and the mono one have no middle dot
  const char *sep = st.caption == "tiny" || st.caption == "mono" ? "  /  " : "  \xC2\xB7  ";
  // the margins include the passepartout's black (see flightsStart), the caption sits in the style's part
  int mid = SH - my - (st.mb - my) / 2, left = max(st.ml, mx + 10), right = max(st.mr, mx + 10); // borderless styles: keep off the edge
  setFont(st.caption, false); // the 16 pt fonts render ~30 px: too loud for a caption
  epd.setTextColor(st.ink, BBEP_TRANSPARENT);
  String s;
  BB_RECT cap;
  for (int drop = 0; drop < 3; drop++) { // a narrow area: without the place, then without the time, never cut
    s = drop ? "" : st.title;
    if (clock[0] && drop < 2) s += (s.length() ? sep : "") + String(clock);
    s += (s.length() ? sep : "") + String(visible) + " aircraft";
    s = styled(s.c_str());
    textBox(st.caption, s.c_str(), cap);
    if (left + cap.w <= SW - right) break;
  }
  if (left + cap.w > SW - right) return;
  epd.setCursor(left, st.caption == "tiny" ? mid - 4 : mid + 6);
  epd.print(s.c_str());
  String f = footerNote();
  int b = drawBattery(0, 0, false), gap = b ? 16 : 0;
  if (left + cap.w + 16 + b + gap + (int)f.length() * 8 > SW - right) f = footerNote(true); // portrait: no room
  if (left + cap.w + 16 + b + gap + (int)f.length() * 8 > SW - right) f = "", gap = 0;
  if (left + cap.w + 16 + b > SW - right) return;
  int x = SW - right - f.length() * 8;
  epd.setFont(FONT_8x8);
  epd.setCursor(x, mid - 4);
  epd.print(f.c_str());
  drawBattery(x - gap - b, mid - 4, true, st.ink);
}

static void render(bool partial) {
  if (bg) memcpy(epd.getBuffer(), bg, FRAME_BYTES);
  else {
    epd.fillScreen(BBEP_WHITE);
    epd.setFont(Courier_Prime_10);
    epd.setTextColor(BBEP_BLACK, BBEP_WHITE);
    epd.setCursor(40, 60);
    epd.print("No map for this size yet.");
    epd.setCursor(40, 84);
    epd.print("Open the control panel and send one.");
  }
  if (trails)
    for (int i = 0; i < count; i++) drawTrail(planes[i]);
  Rect area = {st.ml, st.mt, SW - st.ml - st.mr, SH - st.mt - st.mb};
  int visible = 0;
  for (int i = 0; i < count; i++) {
    Plane &p = planes[i];
    int x, y;
    p.x = p.y = p.r = 0;
    if (millis() - p.at > STALE_MS) continue; // no fresh fix (fetches failing): don't guess further
    current(p, x, y);
    // e-ink: redraw a plane only once it moved 4 px or turned past a 15 degree step. Fewer changed
    // pixels per partial refresh = less flicker and ghosting; unchanged frames get skipped entirely
    int track = ((int)roundf(p.track / 15) * 15) % 360;
    if (!p.drawn || abs(x - p.dx) + abs(y - p.dy) >= 4 || track != p.dtrack) p.dx = x, p.dy = y, p.dtrack = track, p.drawn = true;
    x = p.dx, y = p.dy;
    p.x = x, p.y = y;
    if (x < area.x - 20 || x > area.x + area.w + 20 || y < area.y - 20 || y > area.y + area.h + 20) continue;
    visible += x >= area.x && x < area.x + area.w && y >= area.y && y < area.y + area.h;
    p.r = drawPlane(x, y, p.dtrack, iconSize * st.planeScale);
    // remember the spot for the trail, but only every ~8 px so the dots don't clump
    int last = p.trail - 1;
    if (p.trail == 0 || abs(p.tx[last] - x) + abs(p.ty[last] - y) > 8) {
      if (p.trail == TRAIL) {
        memmove(p.tx, p.tx + 1, sizeof(int16_t) * (TRAIL - 1));
        memmove(p.ty, p.ty + 1, sizeof(int16_t) * (TRAIL - 1));
        p.trail--;
      }
      p.tx[p.trail] = x, p.ty[p.trail] = y, p.trail++;
    }
  }
  Rect placed[MAX_PLANES + 3]; // footer strip + home marker + nearest box + at most one label per plane
  int n = 0;
  int mx, my;
  matInset(mx, my);
  if (st.mb - my < 32) placed[n++] = {0, SH - my - 32, SW, 32}; // no caption margin: keep the footer strip free
  if (home) drawHome(placed, n, area);
  placeLabels(placed, n, area);
  if (bg && (st.ml || st.mt || st.mr || st.mb)) restoreMargins();
  drawCaption(visible);
  show(partial);
}

static float num(float v, float lo, float hi, float fallback) { return isfinite(v) ? constrain(v, lo, hi) : fallback; }

void flightsStart() {
  JsonObjectConst c = config["flights"];
  // projection from the map that's actually on the panel (/bg/flights.json, written with the upload),
  // the config only as a fallback: config and map can disagree, e.g. after a stale browser tab saved
  JsonDocument meta;
  File f = LittleFS.open("/bg/flights.json");
  if (!f || deserializeJson(meta, f)) meta = c;
  // everything below comes from uploads anyone on the Wi-Fi can make: clamp, NaN/inf included
  float lat = num(meta["lat"] | 48.2082f, -85, 85, 48.2082f), lon = num(meta["lon"] | 16.3738f, -180, 180, 16.3738f);
  float radius = num(meta["radius"] | 25.0f, 1, 2000, 25);
  Serial.printf("flights: %.4f %.4f r=%.1f km (from %s)\n", lat, lon, radius, f ? "map" : "config");
  float ncx = num(meta["cx"] | SW / 2.0f, 0, SW, SW / 2.0f), ncy = num(meta["cy"] | SH / 2.0f, 0, SH, SH / 2.0f);
  int ix, iy; // passepartout: the radius reaches the window's edge, not the panel's
  matInset(ix, iy);
  float nppk = (SH - 2 * iy) / 2.0f / radius;
  bool moved = lat != lat0 || lon != lon0 || nppk != ppk || ncx != cx || ncy != cy;
  lat0 = lat, lon0 = lon, ppk = nppk, cx = ncx, cy = ncy;

  JsonObjectConst o = meta["overlay"], m = meta["margin"];
  bool black = o["paper"] == "black";
  st.paper = black ? BBEP_BLACK : BBEP_WHITE, st.ink = black ? BBEP_WHITE : BBEP_BLACK;
  st.plane = o["plane"] | "silhouette";
  st.label = o["label"] | "mono";
  st.labelBox = o["labelBox"] | true;
  st.trail = o["trail"] | "dots";
  st.trailLen = constrain(o["trailLen"] | 6, 1, TRAIL);
  st.caption = o["caption"] | "none";
  st.upper = o["upper"] | false;
  st.planeScale = num(o["planeScale"] | 1.0f, 0.3f, 3, 1); // drawing loops scale with it
  st.title = meta["title"] | "";
  // the caption gets measured with getStringBox(): 80 byte stack buffer inside, keep the title well below
  if (st.title.length() > 40) {
    int n = 40;
    while (n && ((uint8_t)st.title[n] & 0xC0) == 0x80) n--; // not inside a UTF-8 character
    st.title = st.title.substring(0, n);
  }
  // from an upload anyone on the Wi-Fi can make: clamp, restoreMargins() memcpy()s with these
  st.ml = constrain((int)(m["l"] | 0), 0, SW / 4) & ~7, st.mr = constrain((int)(m["r"] | 0), 0, SW / 4) & ~7;
  st.mt = constrain((int)(m["t"] | 0), 0, SH / 4), st.mb = constrain((int)(m["b"] | 0), 0, SH / 4);
  // passepartout: the map was rendered inside it (ui orientation.ts), its black counts as margin
  int mx, my;
  matInset(mx, my);
  st.ml = (st.ml + mx) & ~7, st.mr = (st.mr + mx) & ~7, st.mt += my, st.mb += my;
  // a map rendered for the other orientation would come out as noise: wait for the UI to send a new one
  bool fits = (int)(meta["w"] | W) == SW && (int)(meta["h"] | SH) == SH; // or for another area of the screen
  if (!fits) Serial.printf("flights: the map is %d x %d, the area %d x %d\n", (int)(meta["w"] | 0), (int)(meta["h"] | 0), SW, SH);
  if (!bg) bg = (uint8_t *)heap_caps_malloc_prefer(FRAME_BYTES, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT); // the C6 board has no PSRAM
  if (bg && (!fits || !loadBackground("flights"))) free(bg), bg = nullptr;
  else if (bg) memcpy(bg, epd.getBuffer(), FRAME_BYTES);
  iconSize = num(c["size"] | 1.0f, 0.3f, 3, 1);
  trails = c["trails"] | true;
  home = c["home"] | false;
  labels = c["labels"] | "callsign";
  fr24Off = false; // a new key (or more credits) gets its chance
  // other area, or the app was off for a while: old positions and trails are meaningless
  if (moved || !lastFetch || millis() - lastFetch > FETCH_MS) count = 0, lastFetch = 0;
  if (!lastFetch) lastFetch = fetch() ? millis() : 0;
  render(true); // a full refresh only comes with an app switch (see show())
}

uint32_t flightsTick() {
  if (!lastFetch || millis() - lastFetch >= FETCH_MS) lastFetch = fetch() ? millis() : 0;
  else lookupOneRoute(); // not in the same tick as a fetch, keeps the tick short
  render(true);
  return TICK_MS;
}
