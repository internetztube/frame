// Weather for the way to work: bike or walk, and what to wear? Open-Meteo (no key), one call: now, rain of the next
// 2 h in quarters of an hour, the next 12 hours (rain, its probability, temperature), today's span, sunrise and sunset. config.weather = {lat, lon, name}. Every 10 min while live.
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include "frame.h"

#define FETCH_MS 600000
#define WET_MM 0.1f     // per quarter of an hour: that is rain
#define WET_H_MM 0.2f   // per hour
#define SOON 2          // quarters of an hour that have to stay dry for the bike
#define GUST_KMH 55     // above: walk
#define RAIN_PCT 40      // that likely within three hours: take something against rain
static const float COLD_C[] = {0, 6, 12, 17, 22}; // felt temperature: coat with hat and gloves / coat / warm jacket / light jacket / sweater / T-shirt
#define QUARTERS 8
#define HOURS 12

static float uv = 0, uv2 = 0; // today's and tomorrow's highest UV index
static float uvBest = 0; // the highest in the hours ahead: the hour is only said while the day's peak is still to come
static char uvAt[3] = ""; // the hour of today's highest, "" = none in the hours ahead
static float temp, feels, wind, gust, lo, hi, dayMm, q[QUARTERS], h[HOURS], ht[HOURS];
static int code = 0, prob[HOURS];
static bool day = true;
static char qAt[QUARTERS][6], hAt[HOURS][3], rise[6] = "", set[6] = "", stand[6] = "";
static int nq = 0, nh = 0;
static bool have = false;
static float lo2 = 0, hi2 = 0; // tomorrow
static int code2 = -1; // tomorrow's weather code
static int prob2 = -1, aqi = -1; // tomorrow's chance of rain; the European air quality index, -1: none
static uint32_t fetchedAt = 0;

// config.weather.holidays "be": the next public holiday of Belgium that falls on a working day (Monday to Friday), after
// today ("der nächste Feiertag, der auf einen Werktag fällt"). Fixed dates and the three that move with Easter
// brief: the name shortened, for a line that would not fit otherwise
static String nextHoliday(bool brief = false) {
  const char *lands = config["weather"]["holidays"] | ""; // "be", "at" or "be,at": whose public holidays
  const bool be = strstr(lands, "be"), at = strstr(lands, "at");
  if (!be && !at) return "";
  const time_t now = time(nullptr) + 86400L * (config["weather"]["ahead"] | 0); // config.weather.ahead: days from now, to look at a long name
  struct tm t;
  localtime_r(&now, &t);
  if (t.tm_year < 120) return ""; // no clock yet
  static const char *const WD[2][7] = {{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"}, {"So.", "Mo.", "Di.", "Mi.", "Do.", "Fr.", "Sa."}};
  for (int d = 1; d < 370; d++) {
    struct tm c = t;
    c.tm_mday += d, c.tm_hour = 12, c.tm_isdst = -1;
    mktime(&c); // normalises the date, sets the weekday
    if (c.tm_wday == 0 || c.tm_wday == 6) continue;
    const int y = c.tm_year + 1900, a = y % 19, b = y / 100, k = y % 100, h = (19 * a + b - b / 4 - (b - (b + 8) / 25 + 1) / 3 + 15) % 30,
              i = (32 + 2 * (b % 4) + 2 * (k / 4) - h - k % 4) % 7, m = (a + 11 * h + 22 * i) / 451, em = (h + i - 7 * m + 114) / 31, ed = (h + i - 7 * m + 114) % 31 + 1;
    struct tm e = {};
    e.tm_year = c.tm_year, e.tm_mon = em - 1, e.tm_mday = ed, e.tm_hour = 12;
    const int since = c.tm_yday - (mktime(&e), e.tm_yday); // days after Easter Sunday
    const int md = (c.tm_mon + 1) * 100 + c.tm_mday;
    // both countries: New Year, Easter Monday, 1 May, Ascension, Whit Monday, 15 August, All Saints, Christmas
    const char *name = md == 101 ? L("New Year", "Neujahr") : since == 1 ? (brief ? L("Easter Mon.", "Ostermo.") : L("Easter Monday", "Ostermontag"))
                     : md == 501 ? (brief ? L("1 May", "1. Mai") : L("Labour Day", "Tag der Arbeit")) : since == 39 ? (brief ? L("Ascens.", "Himmelf.") : L("Ascension", "Himmelfahrt"))
                     : since == 50 ? (brief ? L("Whit Mon.", "Pfingstmo.") : L("Whit Monday", "Pfingstmontag"))
                     : md == 815 ? (brief ? L("Assumpt.", "M. Himmelf.") : L("Assumption", "Mari\xC3\xA4 Himmelfahrt")) : md == 1101 ? (brief ? L("All Saints", "Allerheil.") : L("All Saints", "Allerheiligen"))
                     : md == 1225 ? (brief ? L("Xmas", "Weihn.") : L("Christmas", "Weihnachten"))
                     : md == 509 ? (brief ? L("Europe Day", "Europat.") : L("Europe Day", "Europatag")) : nullptr; // asked for; a day off at the EU institutions
    const char *land = ""; // not said whose holiday it is ("das in Klammer AT braucht man nicht")
    if (name && !be) { if (md == 501) name = brief ? L("1 May", "1. Mai") : L("State Holiday", "Staatsfeiertag"); }
    if (!name && be) {
      name = md == 721 ? (brief ? L("Nat. Day", "Nat.-Ftg.") : L("National Day", "Nationalfeiertag")) : md == 1111 ? (brief ? L("Armistice", "Waffenst.") : L("Armistice Day", "Waffenstillstand")) : nullptr;
    }
    if (!name && at) {
      name = md == 106 ? (brief ? L("Epiphany", "Hl. 3 K\xC3\xB6n.") : L("Epiphany", "Hl. Drei K\xC3\xB6nige")) : since == 60 ? (brief ? L("Corpus Chr.", "Fronl.") : L("Corpus Christi", "Fronleichnam"))
           : md == 1026 ? (brief ? L("Nat. Day", "Nat.-Ftg.") : L("National Day", "Nationalfeiertag")) : md == 1208 ? (brief ? L("Imm. Conc.", "M. Empf.") : L("Imm. Conception", "Mari\xC3\xA4 Empf\xC3\xA4ngnis"))
           : md == 1226 ? (brief ? L("St Stephen", "Stefanit.") : L("St Stephen", "Stefanitag")) : nullptr;
    }
    if (!name) continue;
    char out[64];
    snprintf(out, sizeof(out), *L("", "d") ? "%s %d.%d. %s%s" : "%s %d/%d %s%s", WD[*L("", "d") ? 1 : 0][c.tm_wday], *L("", "d") ? c.tm_mday : c.tm_mon + 1, *L("", "d") ? c.tm_mon + 1 : c.tm_mday, name, land);
    return out;
  }
  return "";
}
// config.weather.euco: the day of the next European Council, extraordinary or informal meetings of the heads of state
// and government included ("ER: 21.1."), from the Council's feed of meetings (22 kB, see council.cpp), every 6 hours
static char euco[12] = "";
static void fetchEuco(WiFiClientSecure &tls) {
  static uint32_t at = 0;
  if (!(config["weather"]["euco"] | false) || (at && millis() - at < 6 * 3600000UL)) return;
  HTTPClient http;
  http.begin(tls, "https://www.consilium.europa.eu/de/rss/meetings.ashx?cat=euco");
  http.setTimeout(8000);
  const int status = http.GET();
  const String xml = status == 200 ? http.getString() : "";
  netResult(status == 200);
  http.end();
  if (status != 200) return (void)Serial.printf("weather: euco -> %d\n", status);
  const time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  const int today = (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
  int best = 0;
  for (int a = xml.indexOf("<item>"), b; a >= 0 && (b = xml.indexOf("</item>", a)) > a; a = xml.indexOf("<item>", b)) {
    const String item = xml.substring(a, b);
    const int u = item.indexOf("<a10:updated>");
    int y, m, d;
    if (u < 0 || sscanf(item.c_str() + u + 13, "%d-%d-%d", &y, &m, &d) != 3) continue;
    if (item.indexOf("Sozialgipfel") >= 0) continue; // the social summit is not a meeting of the heads of state
    const int day = y * 10000 + m * 100 + d;
    if (day >= today && (!best || day < best)) best = day;
  }
  if (best) snprintf(euco, sizeof(euco), "%d.%d.", best % 100, best / 100 % 100), at = millis();
  Serial.printf("weather: euco -> %d, next %d\n", status, best);
}
static char alert[48] = ""; // the official warning for the place, as the panel says it; "": none
// Official weather warnings: MeteoAlarm's feed of a country (Atom, no key; Belgium is 1 kB without warnings).
// config.weather.alerts = {country: "belgium", area: "Bru"}: the entries whose area has `area` in its name; the worst one
// that has not expired is shown. ponytail: the whole body in a String, fine for a small country; Germany's feed is
// 1.1 MB and would need the stream reader of news.cpp
static void fetchAlert(WiFiClientSecure &tls) {
  const char *country = config["weather"]["alerts"]["country"] | "", *area = config["weather"]["alerts"]["area"] | "";
  if (!*country) return;
  HTTPClient http;
  http.begin(tls, String("https://feeds.meteoalarm.org/feeds/meteoalarm-legacy-atom-") + country);
  http.setTimeout(8000);
  const int status = http.GET();
  const String body = status == 200 ? http.getString() : "";
  netResult(status == 200);
  http.end();
  if (status != 200) return (void)Serial.printf("weather: alerts -> %d\n", status);
  const time_t now = time(nullptr);
  struct tm g, l;
  gmtime_r(&now, &g), localtime_r(&now, &l);
  g.tm_isdst = l.tm_isdst;
  const long off = now - mktime(&g); // local time minus UTC
  auto when = [&](const String &e, const char *tag) -> time_t { // "<cap:expires>2026-12-25T23:00:00+00:00"
    const int i = e.indexOf(tag);
    struct tm t = {};
    if (i < 0 || sscanf(e.c_str() + i + strlen(tag), "%d-%d-%dT%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min) != 5) return 0;
    t.tm_year -= 1900, t.tm_mon -= 1, t.tm_isdst = l.tm_isdst;
    return mktime(&t) + off;
  };
  int worst = 0, seen = 0;
  alert[0] = 0;
  for (int a = body.indexOf("<entry>"), b; a >= 0 && (b = body.indexOf("</entry>", a)) > a; a = body.indexOf("<entry>", b)) {
    const String e = body.substring(a, b);
    seen++;
    const int ad = e.indexOf("<cap:areaDesc>");
    if (ad < 0 || !strcasestr(e.substring(ad + 14, e.indexOf('<', ad + 14)).c_str(), area)) continue;
    const time_t until = when(e, "<cap:expires>"), from = when(e, "<cap:onset>");
    if (until && until < now) continue;
    const int level = e.indexOf("<cap:severity>Extreme") >= 0 ? 3 : e.indexOf("<cap:severity>Severe") >= 0 ? 2 : e.indexOf("<cap:severity>Moderate") >= 0 ? 1 : 0;
    if (level <= worst) continue;
    worst = level;
    const int ti = e.indexOf("<title>");
    const String title = ti < 0 ? String() : e.substring(ti + 7, e.indexOf('<', ti + 7)); // "Orange Rain Warning issued for ..."
    auto has = [&](const char *w) { return strcasestr(title.c_str(), w) != nullptr; };
    const char *what = has("thunder") ? L("Storm", "Gewitter") : has("wind") ? L("Wind", "Sturm") : has("snow") || has("ice") ? L("Snow, ice", "Schnee, Eis") : has("rain") ? L("Rain", "Regen")
                     : has("fog") ? L("Fog", "Nebel") : has("high") ? L("Heat", "Hitze") : has("low") ? L("Cold", "K\xC3\xA4lte") : has("flood") ? L("Flood", "Hochwasser") : L("Weather", "Unwetter");
    const char *colour = level == 3 ? L("Red", "Rot") : level == 2 ? "Orange" : L("Yellow", "Gelb");
    const bool later = from > now;
    const time_t at = later ? from : until;
    struct tm t;
    localtime_r(&at, &t);
    char hour[24] = "";
    if (at && t.tm_yday == l.tm_yday) snprintf(hour, sizeof(hour), L(" %s %02d:00", " %s %d Uhr"), later ? L("from", "ab") : L("until", "bis"), t.tm_hour);
    else if (at) snprintf(hour, sizeof(hour), L(" %s %d/%d", " %s %d.%d."), later ? L("from", "ab") : L("until", "bis"), *L("", "d") ? t.tm_mday : t.tm_mon + 1, *L("", "d") ? t.tm_mon + 1 : t.tm_mday);
    snprintf(alert, sizeof(alert), "%s: %s%s", colour, what, hour);
  }
  Serial.printf("weather: alerts -> %d, %d entries, \"%s\"\n", status, seen, alert);
}

static bool fetch() {
  char url[520];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,apparent_temperature,"
           "wind_speed_10m,wind_gusts_10m,weather_code,is_day&minutely_15=precipitation&forecast_minutely_15=%d"
           "&hourly=precipitation,precipitation_probability,temperature_2m,uv_index&forecast_hours=%d"
           "&daily=uv_index_max,weather_code,sunrise,sunset,temperature_2m_max,temperature_2m_min,precipitation_sum,precipitation_probability_max&forecast_days=2&timezone=auto",
           (float)(config["weather"]["lat"] | 50.8275f), (float)(config["weather"]["lon"] | 4.372f), QUARTERS, HOURS);
  WiFiClientSecure tls;
  tls.setInsecure(); // public read-only data
  HTTPClient http;
  http.begin(tls, url);
  http.setTimeout(8000);
  int status = http.GET();
  String body = status == 200 ? http.getString() : "";
  netResult(status == 200);
  http.end();
  JsonDocument doc;
  if (status != 200 || deserializeJson(doc, body)) return Serial.printf("weather -> %d\n", status), false;
  JsonObjectConst c = doc["current"];
  temp = c["temperature_2m"] | 0.0f, feels = c["apparent_temperature"] | temp;
  wind = c["wind_speed_10m"] | 0.0f, gust = c["wind_gusts_10m"] | 0.0f;
  code = c["weather_code"] | 0, day = (c["is_day"] | 1) != 0;
  dayMm = doc["daily"]["precipitation_sum"][0] | 0.0f;
  uv = doc["daily"]["uv_index_max"][0] | 0.0f, uv2 = doc["daily"]["uv_index_max"][1] | 0.0f, uvAt[0] = 0;
  float best = 0; // the hour of the highest UV index in the hours ahead (none at night)
  uvBest = 0;
  for (int i = 0; i < HOURS; i++)
    if (float u = doc["hourly"]["uv_index"][i] | 0.0f; u > best) uvBest = best = u, snprintf(uvAt, sizeof(uvAt), "%.2s", (doc["hourly"]["time"][i] | "") + 11);
  lo2 = doc["daily"]["temperature_2m_min"][1] | 0.0f, hi2 = doc["daily"]["temperature_2m_max"][1] | 0.0f;
  prob2 = doc["daily"]["precipitation_probability_max"][1] | -1, code2 = doc["daily"]["weather_code"][1] | -1;
  lo = doc["daily"]["temperature_2m_min"][0] | temp, hi = doc["daily"]["temperature_2m_max"][0] | temp;
  auto clock = [](const char *iso, char *out, int n) { snprintf(out, n, "%s", strlen(iso) >= 16 ? iso + 11 : ""); }; // "2026-12-21T18:45"
  nq = nh = 0;
  for (JsonVariantConst v : doc["minutely_15"]["precipitation"].as<JsonArrayConst>())
    if (nq < QUARTERS) clock(doc["minutely_15"]["time"][nq] | "", qAt[nq], 6), q[nq++] = v | 0.0f;
  for (JsonVariantConst v : doc["hourly"]["precipitation"].as<JsonArrayConst>())
    if (nh < HOURS) {
      clock(doc["hourly"]["time"][nh] | "", hAt[nh], 3);
      prob[nh] = doc["hourly"]["precipitation_probability"][nh] | 0, ht[nh] = doc["hourly"]["temperature_2m"][nh] | temp;
      h[nh++] = v | 0.0f;
    }
  clock(doc["daily"]["sunrise"][0] | "", rise, 6), clock(doc["daily"]["sunset"][0] | "", set, 6);
  clock(c["time"] | "", stand, 6);
  have = nq && nh;
  if (config["weather"]["air"] | false) { // config.weather.air: the air quality, a second small call (the weather counts without it)
    snprintf(url, sizeof(url), "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f&longitude=%.4f&current=european_aqi",
             (float)(config["weather"]["lat"] | 50.8275f), (float)(config["weather"]["lon"] | 4.372f));
    http.begin(tls, url);
    http.setTimeout(8000);
    status = http.GET();
    body = status == 200 ? http.getString() : "";
    netResult(status == 200);
    http.end();
    JsonDocument air;
    if (status == 200 && !deserializeJson(air, body)) aqi = air["current"]["european_aqi"] | -1;
    Serial.printf("weather: air -> %d, index %d\n", status, aqi);
  }
  fetchAlert(tls);
  fetchEuco(tls);
  Serial.printf("weather: %.1f C, gusts %.0f, %d quarters, %d hours\n", temp, gust, nq, nh);
  return have;
}

// "Rain from 08:45", "Dry until 14:00": the next change, first by quarters of an hour, then by hours
static String outlook(bool &bike) {
  bool wet = q[0] >= WET_MM;
  bike = !wet && gust < GUST_KMH;
  for (int i = 1; i < nq; i++) {
    if (i <= SOON && q[i] >= WET_MM) bike = false;
    if ((q[i] >= WET_MM) != wet) return String(wet ? L("Rain until ", "Regen bis ") : L("Rain from ", "Regen ab ")) + qAt[i];
  }
  for (int i = 2; i < nh; i++)
    if ((h[i] >= WET_H_MM) != wet) return String(wet ? L("Rain until ", "Regen bis ") : L("Dry until ", "Trocken bis ")) + hAt[i] + ":00";
  return wet ? L("Rain for hours", "Regen für Stunden") : L("Dry for 12 hours", "12 Stunden trocken");
}

// the sky in a word or two (WMO weather codes)
static const char *skyOf(int code, bool day) {
  switch (code) {
    case 0: return day ? L("Sunny", "Sonnig") : L("Clear", "Klar");
    case 1: return L("Mostly clear", "Meist klar");
    case 2: return L("Partly cloudy", "Teils bewölkt");
    case 3: return L("Overcast", "Bedeckt");
    case 45: case 48: return L("Fog", "Nebel");
    case 51: case 53: case 55: return L("Drizzle", "Nieselregen");
    case 56: case 57: case 66: case 67: return L("Freezing rain", "Eisregen");
    case 61: case 80: return L("Light rain", "Leichter Regen");
    case 63: case 81: return L("Rain", "Regen");
    case 65: case 82: return L("Heavy rain", "Starker Regen");
    case 71: case 85: return L("Light snow", "Leichter Schnee");
    case 73: case 75: case 77: case 86: return L("Snow", "Schnee");
    default: return code >= 95 ? L("Thunderstorm", "Gewitter") : "";
  }
}
// the same in a word, for a line that must not get smaller type ("dann kürze eben diese Spezifizierung ab")
static const char *skyBrief(int code) {
  switch (code) {
    case 1: return L("Clear", "Klar");
    case 2: return L("Cloudy", "Wolkig");
    case 51: case 53: case 55: return L("Drizzle", "Niesel");
    case 61: case 80: case 63: case 81: case 65: case 82: return L("Rain", "Regen");
    case 71: case 85: case 73: case 75: case 77: case 86: return L("Snow", "Schnee");
    default: return skyOf(code, true);
  }
}
static const char *sky() { return skyOf(config["weather"]["test"] | code, day); } // config.weather.test: a weather code to look at its words on the panel

// what to put on: by how it feels, plus rain within the next two hours, plus the dark
static String wear(bool bike) {
  bool rain = false;
  for (int i = 0; i < nq; i++) rain |= q[i] >= WET_MM;
  for (int i = 0; i < min(nh, 3); i++) rain |= prob[i] >= RAIN_PCT;
  String s = feels < COLD_C[0] ? L("Winter coat, hat, gloves", "Wintermantel, Haube, Handschuhe") : feels < COLD_C[1] ? L("Winter coat, gloves", "Wintermantel, Handschuhe")
           : feels < COLD_C[2] ? L("Warm jacket", "Warme Jacke") : feels < COLD_C[3] ? L("Light jacket", "Leichte Jacke") : feels < COLD_C[4] ? L("Sweater", "Pullover") : "T-shirt";
  if (rain) s += bike ? L(", rain jacket", ", Regenjacke") : L(", umbrella", ", Schirm");
  if (bike && !day) s += L(", lights", ", Licht");
  return s;
}

static void render() {
  int sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  int x, w, lx, lw;
  laySpan(0, 1, x, w, lx, lw);
  w -= partStepW; // an L-shaped card: its head is narrower, see below
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND;
  int y = my, headEnd = 0, lineY = 0; // headEnd: where the date and time end, lineY: where the lines below the figure start
  y += layBar(0, 1, y, config["weather"]["name"] | L("Weather", "Wetter"), stand) + 10;
  const char *title = config["weather"]["title"] | "";
  if (*title) { // config.weather.title: a small line right at the top, its last word ("live") smaller; the time then stands beside the temperature
    String t = title;
    const int sp = t.lastIndexOf(' ');
    const String head = sp < 0 ? t : t.substring(0, sp);
    const String tail = sp < 0 ? String() : t.substring(sp + 1);
    auto headFits = [&](int c) { return textW(head.c_str(), c) + 6 + textW(tail.c_str(), 6) <= w; };
    const int hf = headFits(1) ? 1 : 0; // "schreibe Place Flagey größer" (26.12., was size 0 in the L-shaped card) // an L-shaped card: the title small, the date below it bigger ("Place Flagey kleiner und die zweite Zeile größer") // bigger where it fits; an L-shaped card: title and date fill its head
    // the place white on black, like a line's sign ("Place Flagey weiße Schrift auf schwarzem Hintergrund")
    const int ty = y - 7, hw = textW(head.c_str(), hf) + 10;
    epd.fillRect(x, ty - 4, hw, cap(hf) + 10, BBEP_BLACK);
    ink = BBEP_WHITE, text(head.c_str(), hf, x + 5, ty, w), ink = BBEP_BLACK;
    if (sp >= 0) text(tail.c_str(), 6, x + hw + 6, ty + cap(hf) - cap(6), w - hw - 6);
    y = ty + cap(hf) + 8;
    struct tm now;
    if (getLocalTime(&now, 0)) { // second line: weekday, date and (not asleep: it would stand still) the time
      static const char *const DAYS[2][7] = {{"Sun,", "Mon,", "Tue,", "Wed,", "Thu,", "Fri,", "Sat,"}, {"So.,", "Mo.,", "Di.,", "Mi.,", "Do.,", "Fr.,", "Sa.,"}};
      char date[40];
      int n = snprintf(date, sizeof(date), "%s %d.%d.", DAYS[*L("", "d") ? 1 : 0][now.tm_wday], now.tm_mday, now.tm_mon + 1);
      char clock[8] = ""; // the time apart: bigger, further right, no dash ("entferne den Bindestrich ... rücke die Uhrzeit weiter nach rechts und mache sie größer")
      if (!asleep) strftime(clock, sizeof(clock), "%H:%M", &now);
      (void)n;
      // one size for every day: the biggest in which the longest weekday still fits the line ("niemals ein Zeilenumbruch")
      int df = 6;
      int tf = 2; // the time's size: the date as big as it gets first, then the biggest time beside it ("Uhrzeit größer")
      for (int t : {5, 4, 3, 2}) { // the time as big as it gets, then the biggest date beside it ("Uhrzeit größer")
        bool found = false;
        for (int c : {1, 0}) {
          bool fits = true;
          for (int d = 0; d < 7 && fits; d++) { // every weekday, or the sizes change with the day
            char probe[40];
            snprintf(probe, sizeof(probe), "%s 30.12.", DAYS[*L("", "d") ? 1 : 0][d]);
            fits = textW(probe, c) + (asleep ? 0 : (partStepW ? 0 : 6) /* the L-shaped card: the time stands lower than the date, they may come close */ + textW("00:00", t)) <= w - 12; // the time stays clear of the frame
          }
          if (fits) { df = c, tf = t, found = true; break; }
        }
        if (found) break;
      }
      int dy = partStepW ? 3 : 0; // the L-shaped card: the date a little lower ("Datum bisschen weiter unten")
      headEnd = y + cap(df);
      if (*clock) { // a size bigger than the date, on its baseline, at the right edge of the head
        const int cf = tf,
           cx = x + w - 12 - textW(clock, cf) /* clear of the frame */, cy = !partStepW ? y + cap(df) - cap(cf) + 17
           // the L-shaped card: the same air between the title, the time, the figure and the lines below it ("immer gleicher
           // Abstand zwischen live und Uhrzeit sowie Uhrzeit und Temperatur"); 58: the figure's height
           : ty + cap(hf) + (max(y + cap(df) + 14, partStepY + 2) + cap(8) + 12 - ty - cap(hf) - cap(cf) - 58) / 3;
        text(clock, cf, cx, cy, textW(clock, cf) + 4), text(clock, cf, cx + 1, cy, textW(clock, cf) + 4);
        headEnd = cy + cap(cf);
        if (partStepW) dy = cy + (cap(cf) - cap(df)) / 2 - y; // at half the height of the time ("Datum auf mittiger Höhe der Uhrzeit")
      }
      text(date, df, x, y + dy, w + 6), text(date, df, x + 1, y + dy, w + 6);
      y += cap(df) + 14; // twice, a pixel apart: heavier ("größer und fetter"; there is one weight only) // a little air above the figure
    }
  }
  // an L-shaped card: the figure and all below start under the bend, where the card is wide ("dass die Temperaturanzeige
  // und bedeckt etc. vollständig unter die Rundung des Ls passen")
  if (partStepW) y = max(y, partStepY + 2), w += partStepW; // close under the bend: less air between the date and the figure
  if (!have) text(L("Waiting for the weather ...", "Warte auf das Wetter ..."), 2, x, y, w);
  else {
    bool bike;
    String next = outlook(bike);
    char line[100];
    // a line of text if it still fits the height, in the biggest of the sizes that fits the width
    auto say = [&](const char *s, std::initializer_list<int> sizes, int gap) {
      int f = *(sizes.end() - 1);
      for (int c : sizes)
        if (textW(s, c) <= w) { f = c; break; }
      int used = wrap(s, f, x, y, w, 2, false);
      if (y + used * lineH(f) > bottom) return;
      y += wrap(s, f, x, y, w, 2) * lineH(f) + gap;
    };
    // the temperature huge, beside it the sky and today's span, the answer as a sign at the right edge
    char t[8];
    snprintf(t, sizeof(t), "%d", (int)lroundf(config["weather"]["testT"] | temp)); // config.weather.testT: a temperature to look at
    const char *sign = bike ? L("BIKE", "RAD") : L("WALK", "GEHEN");
    int f = 8, sf = 4, pad = 10;
    bool narrow = textW(t, f) + 190 + textW(sign, sf) + 2 * pad > w; // no room beside the number: the sky goes below
    if (textW(t, f) + 20 + textW(sign, sf) + 2 * pad + 12 > w) f = 7, sf = 2, pad = 7;
    // the L-shaped card: the lines below never move, whatever the figure's size (33 is wider than 10 and gets the smaller one:
    // "egal, welche Temperatur"), and the figure stands half way between the time and them ("immer gleich viel Abstand")
    if (partStepW) lineY = y + cap(8) + 8, y = headEnd ? headEnd + (lineY + 4 - headEnd - (f == 8 ? 58 : 54) /* the figures' height as measured on the panel, cap() is off for these two */) / 2 : lineY - 8 - cap(f);
    const int fy = y;
    int tw = text(t, f, x, fy, w), r = max(3, cap(f) / 9);
    epd.drawCircle(x + tw + r - 4, fy + r, r, ink), epd.drawCircle(x + tw + r - 4, fy + r, r - 1, ink); // the fonts have no degree sign
    if (f == 8) epd.drawCircle(x + tw + r - 4, fy + r, r - 2, ink);
    int sw = textW(sign, sf) + 2 * pad, shh = cap(sf) + 2 * pad;
    if (*title) { // the sky in words right of the temperature, as big as fits
      const int sx = x + tw + 2 * r + 14, room = x + w - sx;
      // one word: the biggest size in which it fits; two words ("Leichter Regen", "Teils bewölkt"): one below the
      // other, so the type stays big ("ich möchte nicht, dass die Schrift zu klein wird")
      // config.weather.feels false: no line with the felt temperature and the span, today's high tiny at the figure's foot
      // instead ("ganz klein, rechts neben der großen Temperaturanzeige, die Höchsttemperatur")
      const bool top = !(config["weather"]["feels"] | true);
      const int high = top ? cap(0) + 14 : 0, avail = cap(f) - high;
      if (top) {
        char m[16];
        snprintf(m, sizeof(m), "max. %d\xC2\xB0", (int)lroundf(hi));
        text(m, 0, x + tw + 5, y + cap(f) - cap(0) - 7, x + w - (x + tw + 5)); // close to the figure, a little above its foot ("mehr bei der großen Temperaturanzeige")
      }
      String one = sky(), two;
      if (const int sp = one.indexOf(' '); sp > 0) two = one.substring(sp + 1), one = one.substring(0, sp);
      int kf = 6;
      for (int c : {2, 1, 0, 10, 9})
        if (max(textW(one.c_str(), c), textW(two.c_str(), c)) <= room && (!two.length() || 2 * cap(c) + 8 <= avail)) { kf = c; break; }
      const int th = two.length() ? 2 * cap(kf) + 8 : cap(kf), ky = y + max(0, (avail - th) / 2) + 3; // at half the height of the figure (of what the high leaves)
      text(one.c_str(), kf, sx, ky, room);
      if (two.length()) text(two.c_str(), kf, sx, ky + cap(kf) + 8, room);
    }
    if (config["weather"]["sign"] | true) { // config.weather.sign false: no BIKE / WALK ("den Zusatz Rad kannst du weggeben")
      epd.fillRect(x + w - sw, y, sw, shh, BBEP_BLACK);
      ink = BBEP_WHITE, text(sign, sf, x + w - sw + pad, y + pad, sw), ink = BBEP_BLACK;
    }
    snprintf(line, sizeof(line), L("Feels %d\xC2\xB0, today %d\xC2\xB0 to %d\xC2\xB0", "Gefühlt %d\xC2\xB0, %d\xC2\xB0 - %d\xC2\xB0"), (int)lroundf(feels), (int)lroundf(lo), (int)lroundf(hi));
    if (!narrow) {
      int tx = x + tw + 2 * r + 22, tw2 = x + w - sw - 12 - tx;
      text(sky(), textW(sky(), 3) <= tw2 ? 3 : 2, tx, y + 2, tw2);
      wrap(line, 0, tx, y + cap(3) + 16, tw2, 2);
    }
    y = lineY ? lineY : y + max(cap(f), shh) + 8;
    if (narrow && !*title) say(sky(), {2, 1}, 0);
    const bool wearing = config["weather"]["wear"] | true;
    if (narrow && wearing) say(line, {0, 6}, 4);
    if (config["weather"]["next"] | true) say(next.c_str(), {3, 2, 1, 0}, 2); // config.weather.next false: no "12 hours dry" / "rain from ..." line
    // config.weather.wear false: the wind instead of what to wear ("brauche ich nicht, die Windgeschwindigkeit wäre interessant")
    // and no gusts but the hour with the most rain of the next twelve ("nimm Böen raus, um welche Uhrzeit am meisten Regen zu erwarten ist")
    char most[40] = "";
    int peak = 0;
    for (int i = 1; i < nh; i++)
      if (h[i] > h[peak]) peak = i;
    if (nh && h[peak] <= 0) // no amount in any hour: the hour with the highest chance ("sobald mehr als 0 %, fehlt die Uhrzeit")
      for (int i = 1; i < nh; i++)
        if (prob[i] > prob[peak]) peak = i;
    if (nh && (h[peak] > 0 || prob[peak] > 0)) snprintf(most, sizeof(most), L(" %s:00,", " %s Uhr,"), hAt[peak]); // goes into the rain line ("61 %, 22 Uhr, 0,9 mm")
    if (config["weather"]["wear"] | true) say(wear(bike).c_str(), {2, 1, 0, 6}, 2);
    else {
      char sun[40]; // the sun right below the felt temperature ("direkt unter jene Zeile")
      snprintf(sun, sizeof(sun), L("Sun %s - %s", "Sonne %s - %s"), rise, set); // a dash, not "bis" (asked for)
      if (partStepW) y += 4; // the L-shaped card ends with its neighbours: the lines stand nearer its foot ("vergrößere den Abstand zwischen der Temperatur und den Zeilen")
      char risk[64]; // the highest chance of rain of the next twelve hours ("Regenrisiko in Prozent")
      int top = 0;
      for (int i = 0; i < nh; i++) top = max(top, prob[i]);
      // rain and wind as pictograms, no gusts, both in one line ("ersetze das Wort Regen durch ein Regensymbol ... streiche
      // Böen ... nimm den Wind rauf in die Zeile zum Regen"): \x01 = a drop, \x02 = wind
      snprintf(risk, sizeof(risk), "\x01 %d %%,%s %.1f mm  \x02 %d %s", top, most, dayMm, (int)lroundf(wind), L("km/h", "kmh")); // the whole day's amount
      if (*L("", "d")) for (char *c = strrchr(risk, ','); c && (c = strchr(c, '.'));) *c = ','; // decimal comma (after the last comma: the amount)
      // no chance of rain at all: the UV index and the hour of its peak instead, no amount ("dann bitte die UV-Belastung
      // angeben mit der Uhrzeit, wann sie am höchsten ist"); config.weather.dry: as if, to look at it
      const bool dry = config["weather"]["dry"] | false;
      if (top == 0 || dry) {
        char at[16] = "";
        if (*uvAt && uvBest >= uv - 0.5f) snprintf(at, sizeof(at), L(", %s:00", ", %s Uhr"), uvAt);
        snprintf(risk, sizeof(risk), "UV %d%s  \x02 %d %s", (int)lroundf(uv), at, (int)lroundf(wind), L("km/h", "kmh"));
      }
      // a line with pictograms in it: its width, drawn if asked
      auto rich = [&](const char *t, int f, int px, int py, bool draw) {
        const int hh = cap(f), x0 = px;
        char seg[48];
        for (const char *c = t; *c;) {
          if (*c == 1) { // an umbrella ("als Regensymbol einen Regenschirm"): a dome, a stick, a hook
            const int rr = hh / 2 + 1, cx = px + rr, top = py - 1, bot = py + hh;
            if (draw) {
              for (int i = 0; i <= rr; i++) { // the upper half of a circle
                const int half = (int)lroundf(sqrtf((float)(rr * rr - (rr - i) * (rr - i))));
                epd.drawLine(cx - half, top + i, cx + half, top + i, ink);
              }
              epd.fillRect(cx, top + rr, 2, bot - top - rr, ink);
              epd.fillRect(cx - 2, bot - 1, 3, 2, ink), epd.fillRect(cx - 3, bot - 3, 2, 3, ink);
            }
            px += 2 * rr + 2, c++;
          } else if (*c == 2) { // a wind turbine ("als Windsymbol ein Windrad"): a mast, three blades
            const int len = hh / 2 + 3, cx = px + len, cy = py + len - 4, bot = py + hh + 1; // a little taller than the letters, or nobody sees what it is
            if (draw) {
              epd.fillRect(cx, cy, 2, bot - cy + 1, ink);
              epd.fillCircle(cx, cy, 2, ink);
              for (int k = 0; k < 3; k++) {
                const float ang = (-90 + 120 * k) * 0.0174533f;
                const int ex = cx + (int)lroundf(cosf(ang) * len), ey = cy + (int)lroundf(sinf(ang) * len);
                epd.drawLine(cx, cy, ex, ey, ink), epd.drawLine(cx + 1, cy, ex + 1, ey, ink), epd.drawLine(cx, cy + 1, ex, ey + 1, ink);
                epd.drawLine(cx + 1, cy + 1, ex + 1, ey + 1, ink);
              }
            }
            px += 2 * len + 3, c++;
          } else {
            int n = 0;
            while (*c && *c != 1 && *c != 2 && n < 47) seg[n++] = *c++;
            seg[n] = 0;
            if (draw) text(seg, f, px, py, 400);
            px += textW(seg, f);
          }
        }
        return px - x0;
      };
      auto put = [&](const char *t, int f) { // one line, if the height still has it
        if (y + cap(f) + 4 > bottom) return;
        rich(t, f, x, y, true), y += cap(f) + 7;
      };
      const bool feel = config["weather"]["feels"] | true, sunny = config["weather"]["sun"] | true; // both lines can go ("brauche ich nicht")
      int lf = 6; // the lines in one size: the biggest in which none of them breaks
      for (int c : {0, 10, 9})
        if (c == 0 && partStepW) continue; // the L-shaped card: never the big size, its height must not change with the words (a short line made the row taller and the headlines smaller)
        else if (max(max(feel ? textW(line, c) : 0, sunny ? textW(sun, c) : 0), rich(risk, c, 0, 0, false)) <= w) { lf = c; break; }
      if (narrow && feel) put(line, lf);
      put(risk, lf);
      if (sunny) put(sun, lf);
      // config.weather.tomorrow: tomorrow in one line; config.weather.air: the air in a word (European index: up to 20 good,
      // 40 fair, 60 moderate, 80 poor, 100 very poor). Both a size smaller rather than broken
      auto fit = [&](const char *t) {
        int c = lf;
        for (int k : {lf, 9, 6})
          if (rich(t, k, 0, 0, false) <= w) { c = k; break; }
        put(t, c), y += cap(lf) - cap(c); // a line in smaller type takes the same height: the card must not change with the words ("dass die Beschreibung die Fenstergröße nicht beeinflusst")
      };
      char more[96];
      if ((config["weather"]["air"] | false) && aqi >= 0) {
        snprintf(more, sizeof(more), L("Air %s (index %d)", "Luft %s (Index %d)"), aqi <= 20 ? L("good", "gut") : aqi <= 40 ? L("fair", "ordentlich") : aqi <= 60 ? L("moderate", "m\xC3\xA4\xC3\x9Fig") : aqi <= 80 ? L("poor", "schlecht") : L("very poor", "sehr schlecht"), aqi);
        fit(more);
      }
      if ((config["weather"]["tomorrow"] | false) || *(config["weather"]["holidays"] | "")) y += 2; // air between today and what comes ("größerer Abstand")
      if ((config["weather"]["tomorrow"] | false) && prob2 >= 0) {
        // tomorrow's sky in words too ("wie das Wetter beschrieben wird"); config.weather.test2: a code to look at
        const int c2 = config["weather"]["test2"] | code2;
        for (int v = 0; v < 2; v++) { // in the size of the lines above, whatever the words: too long -> one word for it
          const char *sky2 = v ? skyBrief(c2) : skyOf(c2, true);
          if (prob2 == 0 || (config["weather"]["dry"] | false)) // no rain tomorrow: its UV index instead
            snprintf(more, sizeof(more), L("Tomorrow: %d\xC2\xB0, UV %d%s%s", "Morgen: %d\xC2\xB0, UV %d%s%s"), (int)lroundf(hi2), (int)lroundf(uv2), *sky2 ? ", " : "", sky2);
          else snprintf(more, sizeof(more), L("Tomorrow: %d\xC2\xB0, \x01 %d %%%s%s", "Morgen: %d\xC2\xB0, \x01 %d %%%s%s"), (int)lroundf(hi2), prob2, *sky2 ? ", " : "", sky2);
          if (rich(more, lf, 0, 0, false) <= w) break;
        }
        fit(more);
      }
      // "Fr. 1.1. Neujahr | Gipfel: 21.1.", always one line: a long holiday gets its short name, then the summit becomes
      // "ER" ("wenn es wirklich nicht anders geht"), and only then the tiny type
      // config.weather.foot (landscape): this line goes into the footer at the very bottom instead ("in die ganz unterste Zeile, wo jetzt auch die Uhrzeit steht")
      const bool foot = (config["weather"]["foot"] | false) && (int)(config["rotation"] | 270) % 180 == 0;
      String free;
      for (int v = 0, done = 0; v < 3 && !done; v++) { // a size smaller comes before a shorter word
        free = nextHoliday(v > 0);
        if (*euco) free += String(free.length() ? " | " : "") + (v == 2 ? L("EC: ", "ER: ") : L("Summit: ", "Gipfel: ")) + euco;
        done = !free.length() || (foot ? textW(free.c_str(), 6) <= 330 : textW(free.c_str(), 9) <= w);
      }
      snprintf(footNote, sizeof(footNote), "%s", foot ? free.c_str() : "");
      if (free.length() && !foot) fit(free.c_str());
      if (*alert) { // an official warning: white on black, it must be seen
        int c = 6;
        for (int k : {lf, 9})
          if (textW(alert, k) + 10 <= w) { c = k; break; }
        if (y + cap(c) + 12 <= bottom) {
          epd.fillRect(x, y + 3, w, cap(c) + 9, BBEP_BLACK);
          ink = BBEP_WHITE, text(alert, c, x + 5, y + 7, w - 10), ink = BBEP_BLACK;
          y += cap(c) + 14;
        }
      }
    }
    snprintf(line, sizeof(line), L("Wind %d km/h, gusts %d, sun %s to %s", "Wind %d km/h, Böen %d, Sonne %s bis %s"), (int)lroundf(wind), (int)lroundf(gust), rise, set);
    if (textW(line, 6) > w) snprintf(line, sizeof(line), L("Sun %s to %s", "Sonne %s bis %s"), rise, set); // the narrow column: the sun, people asked for it
    if (!(config["weather"]["wear"] | true)) ; // said above
    else if (narrow) say(line, {6}, 0); // small: it must not be the line that falls out
    else say(line, {0, 6}, 0);
    // the next 12 hours: how likely rain is, a bar per hour (solid: it does rain), hour and temperature below every third
    const int labelH = 2 * cap(6) + 12, headH = lineH(6), room = bottom - y - labelH - headH - 12, bh = min(60, room);
    if (bh >= 16 && (config["weather"]["chart"] | true)) { // config.weather.chart false: no bars ("das Regenrisiko raus")
      int top = 0;
      float mm = 0;
      for (int i = 0; i < nh; i++) top = max(top, prob[i]), mm += h[i];
      snprintf(line, sizeof(line), L("Chance of rain, next %d hours: up to %d %%, %.1f mm", "Regenrisiko, nächste %d Stunden: bis %d %%, %.1f mm"), nh, top, mm);
      text(textW(line, 6) <= w ? line : L("Chance of rain", "Regenrisiko"), 6, x, y + 4, w);
      y += headH + 6;
      const int cw = w / nh, base = y + bh;
      layRule(0, 1, base);
      for (int i = 0; i < nh; i++) {
        int hgt = prob[i] <= 0 ? 0 : max(3, prob[i] * bh / 100), bx = x + i * cw + 2;
        if (hgt && h[i] >= WET_H_MM) epd.fillRect(bx, base - hgt, cw - 4, hgt, BBEP_BLACK);
        else if (hgt) epd.drawRect(bx, base - hgt, cw - 4, hgt, BBEP_BLACK); // possible, hardly any
        if (i % 3) continue;
        char d[8];
        snprintf(d, sizeof(d), "%d\xC2\xB0", (int)lroundf(ht[i]));
        text(hAt[i], 6, bx, base + 5, cw * 3), text(d, 6, bx, base + cap(6) + 10, cw * 3);
      }
      y = base + labelH;
    }
  }
  layEnd(0, 1, reserveH() && !cardLook() ? bottom + 2 : y + 2); // cards: where the content ends, the card beside it may end there too // above another row: at the bottom of its cell, level with its neighbour
  drawFooter();
  show(true);
}

void weatherStart() { // a restart for another layout doesn't fetch again
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : 0;
  render();
}

uint32_t weatherTick() {
  if (!fetchedAt || millis() - fetchedAt >= FETCH_MS) fetchedAt = fetch() ? millis() : fetchedAt;
  render(); // unchanged frames are skipped
  return 60000;
}
