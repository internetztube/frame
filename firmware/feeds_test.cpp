// c++ -std=c++17 feeds_test.cpp -o /tmp/feeds_test && /tmp/feeds_test
#include <assert.h>
#include <initializer_list>
#include <utility>
#include "src/feeds.h"

int main() {
  assert(utcMinutes("1970-01-01T00:00:00Z") == 0);
  assert(utcMinutes("2026-12-16T21:41:00Z") == 1797457260L / 60);
  assert(utcMinutes("2028-03-01T00:00:00Z") - utcMinutes("2028-02-28T23:59:00Z") == 24 * 60 + 1); // leap day
  assert(utcMinutes("2027-01-01T00:01:00Z") - utcMinutes("2026-12-31T23:59:00Z") == 2);
  assert(utcMinutes("") == 0);
  char t[80];
  assert(plain("<p><strong>Ab Montag,</strong></p>\n<p>Donaul&auml;nde&nbsp;&amp; <strong>ASK&Ouml;</strong>, 5 &ndash; 6&hellip;</p>", t, sizeof(t)));
  assert(!strcmp(t, "Ab Montag, Donaulände & ASKÖ, 5 - 6..."));
  assert(plain("a &unknown; b < c & d", t, sizeof(t)) && !strcmp(t, "a b < c & d"));
  assert(plain("", t, sizeof(t)) && !*t);
  assert(plain("1234567", t, 8) && !plain("12345678", t, 8) && strlen(t) == 7);
  const char *tag = "<Journey fpTime=\"23:19\" e_delay=\"86\" delay=\"+ 85\" targetLoc=\"Z&#252;rich HB\" ><HIMMessage lead=\"x\" /></Journey>";
  assert(attr(tag, "delay", t, sizeof(t)) && !strcmp(t, "+ 85"));
  assert(!attr(tag, "lead", t, sizeof(t)) && !*t); // of another tag
  char v[80];
  assert(attr(tag, "targetLoc", v, sizeof(v)) && plain(v, t, sizeof(t)) && !strcmp(t, "Zürich HB"));
  assert(plain("a&lt;br&gt;b &amp;#34;c", v, sizeof(v)) && plain(v, t, sizeof(t)) && !strcmp(t, "a b \"c")); // HTML in XML
  firstSentence("Wegen Bauarbeiten in St. Valentin faehrt kein Zug. Bitte planen Sie mehr Zeit ein.", t, sizeof(t));
  assert(!strcmp(t, "Wegen Bauarbeiten in St. Valentin faehrt kein Zug."));
  for (auto c : {std::pair{"Linz/Donau Hbf", "Linz Hbf"}, {"Amstetten NÖ Bahnhof", "Amstetten NÖ"}, {"Wien Hbf (Bahnsteige 3-12)", "Wien Hbf"},
                 {"München Hbf Gl.5-10", "München Hbf"}, {"Wien Hütteldorf Bahnhof (U)", "Wien Hütteldorf"}})
    strcpy(t, c.first), shortStation(t), assert(!strcmp(t, c.second));
  strcpy(t, "Wien Hbf (U) <=> Linz/Donau Hbf (U)"), removeAll(t, " (U)"), removeAll(t, "/Donau");
  assert(!strcmp(t, "Wien Hbf <=> Linz Hbf"));
  char p[160];
  for (auto c : {std::pair{"Bauarbeiten - Zugausfall: Linz <=> Wels", "Linz <=> Wels: Zugausfall"},
                 {"Reparaturarbeiten des Personenlift in Hernals - Bahnsteig 2: Hernals", "Reparaturarbeiten des Personenlift in Hernals - Bahnsteig 2"},
                 {"Aufhebung Sperre: Semmering", "Semmering: Aufhebung Sperre"}, {"ohne Doppelpunkt", "ohne Doppelpunkt"}})
    strcpy(p, c.first), placeFirst(p), assert(!strcmp(p, c.second));
  for (auto c : {std::pair{"Linz Hbf", "Linz"}, {"Wien Hbf", "Hbf"}, {"Wien Meidling", "Meidling"}, {"Wels", "Wels"}})
    strcpy(p, c.first), sayName(p), assert(!strcmp(p, c.second));
  puts("feeds ok");
  const char *page = "<tr class=\"odd\">\n<td class=\"td_kal\" data-label=\"\xef\x81\xb3\">26.01.2027  (Dienstag) </td><td class=\"td_kal\" data-label=\"\xef\x82\x97\">"
                     "<a  href=\"/system/web/kalender.aspx?detailonr=1&amp;menuonr=2\">Papier - Lehenrotte und Freiland</a></td>\n</tr>";
  const char *cell = "<td class=\"td_kal\"";
  assert(between(page, cell, "</td>", t, sizeof(t)) && !strcmp(afterTag(t), "26.01.2027 (Dienstag)"));
  assert(between(page, cell, "</td>", t, sizeof(t)) && !strcmp(afterTag(t), "Papier - Lehenrotte und Freiland") && !between(page, cell, "</td>", v, sizeof(v)));
  assert(forPlace(afterTag(t), "Freiland") && !strcmp(afterTag(t), "Papier"));
  strcpy(t, "Restmüll Türnitz"), assert(!forPlace(t, "Freiland"));
  strcpy(t, "Restmüll Türnitz"), assert(forPlace(t, "Türnitz") && !strcmp(t, "Restmüll"));
  strcpy(t, "Gelbe Tonne bzw. Sack"), assert(forPlace(t, "Lehenrotte") && !strcmp(t, "Gelbe Tonne bzw. Sack"));
  strcpy(t, "Wertstoffsammelzentrum / Bahnhofstraße 14,3184 Türnitz"), assert(!forPlace(t, "Türnitz"));
  assert(dayNumber(1970, 1, 1) == 0 && dayNumber(2026, 12, 21) - dayNumber(2026, 12, 20) == 1 && (dayNumber(2026, 12, 20) + 4) % 7 == 0); // a Sunday
}
