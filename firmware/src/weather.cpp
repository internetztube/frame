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

static float temp, feels, wind, gust, lo, hi, q[QUARTERS], h[HOURS], ht[HOURS];
static int code = 0, prob[HOURS];
static bool day = true;
static char qAt[QUARTERS][6], hAt[HOURS][3], rise[6] = "", set[6] = "", stand[6] = "";
static int nq = 0, nh = 0;
static bool have = false;
static uint32_t fetchedAt = 0;

static bool fetch() {
  char url[520];
  snprintf(url, sizeof(url),
           "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f&current=temperature_2m,apparent_temperature,"
           "wind_speed_10m,wind_gusts_10m,weather_code,is_day&minutely_15=precipitation&forecast_minutely_15=%d"
           "&hourly=precipitation,precipitation_probability,temperature_2m&forecast_hours=%d"
           "&daily=sunrise,sunset,temperature_2m_max,temperature_2m_min&forecast_days=1&timezone=auto",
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
static const char *sky() {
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
  const int bottom = sh - my - FOOTER_H - reserveH() - 8 - BAND;
  int y = my;
  y += layBar(0, 1, y, config["weather"]["name"] | L("Weather", "Wetter"), stand) + 10;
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
    snprintf(t, sizeof(t), "%d", (int)lroundf(temp));
    const char *sign = bike ? L("BIKE", "RAD") : L("WALK", "GEHEN");
    int f = 8, sf = 4, pad = 10;
    bool narrow = textW(t, f) + 190 + textW(sign, sf) + 2 * pad > w; // no room beside the number: the sky goes below
    if (textW(t, f) + 20 + textW(sign, sf) + 2 * pad + 12 > w) f = 7, sf = 2, pad = 7;
    int tw = text(t, f, x, y, w), r = max(3, cap(f) / 9);
    epd.drawCircle(x + tw + r + 4, y + r, r, ink), epd.drawCircle(x + tw + r + 4, y + r, r - 1, ink); // the fonts have no degree sign
    if (f == 8) epd.drawCircle(x + tw + r + 4, y + r, r - 2, ink);
    int sw = textW(sign, sf) + 2 * pad, shh = cap(sf) + 2 * pad;
    epd.fillRect(x + w - sw, y, sw, shh, BBEP_BLACK);
    ink = BBEP_WHITE, text(sign, sf, x + w - sw + pad, y + pad, sw), ink = BBEP_BLACK;
    snprintf(line, sizeof(line), L("Feels %d\xC2\xB0, today %d\xC2\xB0 to %d\xC2\xB0", "Gefühlt %d\xC2\xB0, heute %d\xC2\xB0 bis %d\xC2\xB0"), (int)lroundf(feels), (int)lroundf(lo), (int)lroundf(hi));
    if (!narrow) {
      int tx = x + tw + 2 * r + 22, tw2 = x + w - sw - 12 - tx;
      text(sky(), textW(sky(), 3) <= tw2 ? 3 : 2, tx, y + 2, tw2);
      wrap(line, 0, tx, y + cap(3) + 16, tw2, 2);
    }
    y += max(cap(f), shh) + 8;
    if (narrow) say(sky(), {2, 1}, 0), say(line, {0, 6}, 4);
    say(next.c_str(), {3, 2, 1}, 0);
    // config.weather.wear false: the wind instead of what to wear ("brauche ich nicht, die Windgeschwindigkeit wäre interessant")
    char windy[40];
    snprintf(windy, sizeof(windy), L("Wind %d, gusts %d km/h", "Wind %d, B\xC3\xB6" "en %d km/h"), (int)lroundf(wind), (int)lroundf(gust));
    say((config["weather"]["wear"] | true) ? wear(bike).c_str() : windy, {2, 1, 0, 6}, 2);
    snprintf(line, sizeof(line), L("Wind %d km/h, gusts %d, sun %s to %s", "Wind %d km/h, Böen %d, Sonne %s bis %s"), (int)lroundf(wind), (int)lroundf(gust), rise, set);
    if (textW(line, 6) > w) snprintf(line, sizeof(line), L("Sun %s to %s", "Sonne %s bis %s"), rise, set); // the narrow column: the sun, people asked for it
    if (narrow) say(line, {6}, 0); // small: it must not be the line that falls out
    else say(line, {0, 6}, 0);
    // the next 12 hours: how likely rain is, a bar per hour (solid: it does rain), hour and temperature below every third
    const int labelH = 2 * cap(6) + 12, headH = lineH(6), room = bottom - y - labelH - headH - 12, bh = min(60, room);
    if (bh >= 16) {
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
  layEnd(0, 1, reserveH() ? bottom + 2 : y + 2); // above another row: at the bottom of its cell, level with its neighbour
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
