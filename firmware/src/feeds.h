// What the departure feeds need on top of JSON: UTC times and HTML notices (Linz AG Linien), XML (OeBB).
// No Arduino in here: firmware/feeds_test.cpp runs it on the computer.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// "2026-12-16T21:41:00Z" -> minutes since 1970 (UTC), 0 if it isn't a time
inline long utcMinutes(const char *s) {
  int y, m, d, h, mi;
  if (sscanf(s, "%d-%d-%dT%d:%d", &y, &m, &d, &h, &mi) != 5) return 0;
  if (m < 3) y--, m += 12; // the year starts in March: the leap day comes last
  long days = 365L * y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d - 719469;
  return (days * 24 + h) * 60 + mi;
}

// HTML as one line of UTF-8. false: it doesn't fit whole
inline bool plain(const char *in, char *out, size_t size) {
  static const char *const ENT[][2] = {
      {"nbsp", " "}, {"amp", "&"}, {"auml", "ä"}, {"ouml", "ö"}, {"uuml", "ü"}, {"Auml", "Ä"}, {"Ouml", "Ö"}, {"Uuml", "Ü"},
      {"szlig", "ß"}, {"eacute", "é"}, {"ndash", "-"}, {"mdash", "-"}, {"hellip", "..."}, {"quot", "\""}, {"bdquo", "\""},
      {"ldquo", "\""}, {"rdquo", "\""}, {"sbquo", "'"}, {"lsquo", "'"}, {"rsquo", "'"}, {"lt", "<"}, {"gt", ">"}, {"rarr", "->"}, {"apos", "'"}};
  size_t n = 0;
  bool gap = false, fits = true;
  auto put = [&](const char *s, size_t len) {
    if (len == 1 && strchr(" \n\r\t", *s)) return void(gap = n > 0);
    if (n + gap + len >= size) return void(fits = false);
    if (gap) out[n++] = ' ';
    gap = false;
    memcpy(out + n, s, len), n += len;
  };
  while (*in && fits) {
    const char *end;
    if (*in == '<' && (end = strchr(in, '>'))) {
      const char *tag = in + 1 + (in[1] == '/');
      for (const char *block : {"p", "br", "li", "div", "h", "t"}) // a new line there, a space here; <strong> is none
        if (!strncasecmp(tag, block, strlen(block))) gap = n > 0;
      in = end + 1;
    } else if (*in == '&' && (end = strchr(in, ';')) && end - in < 10) {
      int c = in[1] == '#' ? atoi(in + 2) : 0; // &#252;
      char u[2] = {(char)(0xC0 | c >> 6), (char)(0x80 | (c & 0x3F))}, a = c;
      if (c >= 0xA0 && c < 0x800) put(u, 2);
      else if (c >= 32 && c < 0x80) put(&a, 1);
      for (auto &e : ENT)
        if (strlen(e[0]) == (size_t)(end - in - 1) && !strncmp(e[0], in + 1, end - in - 1)) put(e[1], strlen(e[1]));
      in = end + 1; // unknown ones are dropped
    } else put(in++, 1);
  }
  out[n] = 0;
  return fits;
}

// name="value" of an XML tag, still with its entities. false: not there, or too long
inline bool attr(const char *tag, const char *name, char *out, size_t size) {
  char key[24];
  snprintf(key, sizeof(key), " %s=\"", name); // the space: "delay" isn't "e_delay"
  *out = 0;
  const char *end = strchr(tag, '>'), *v = strstr(tag, key);
  if (!end || !v || v > end) return false;
  v += strlen(key);
  const char *q = strchr(v, '"');
  if (!q || (size_t)(q - v) >= size) return false;
  memcpy(out, v, q - v), out[q - v] = 0;
  return true;
}

// as short as people say it: "Linz Hbf" -> "Linz", "Wien Hbf" -> "Hbf", "Wien Meidling" -> "Meidling"
inline void sayName(char *s) {
  size_t n = strlen(s);
  if (!strncmp(s, "Wien ", 5)) memmove(s, s + 5, n - 4);
  else if (n > 4 && !strcmp(s + n - 4, " Hbf")) s[n - 4] = 0;
}

inline void removeAll(char *s, const char *what) {
  for (size_t n = strlen(what); (s = strstr(s, what));) memmove(s, s + n, strlen(s + n) + 1);
}

// OeBB's titles with the place first, so that one line is enough: "Bauarbeiten - Zugausfall: Linz <=> Wels" ->
// "Linz <=> Wels: Zugausfall"; "Personenlift in Hernals - Bahnsteig 2: Hernals" loses the repetition
inline void placeFirst(char *title) {
  char *colon = nullptr, what[160], place[160];
  for (char *p = title; (p = strstr(p, ": ")); p++) colon = p;
  if (!colon || colon - title >= (int)sizeof(what) || strlen(colon + 2) >= sizeof(place)) return;
  strcpy(place, colon + 2), *colon = 0;
  if (strstr(title, place)) return;
  const char *works = strstr(title, "auarbeiten - ");
  strcpy(what, works ? works + 13 : title);
  snprintf(title, strlen(place) + strlen(what) + 3, "%s: %s", place, what); // never longer than it was
}

// the first sentence, for when the whole text doesn't fit; "" if even that is too long
inline void firstSentence(const char *in, char *out, size_t size) {
  const char *p = in;
  do p = strstr(p + 1, ". ");
  while (p && p - in < 40); // "St. P...", "z. B."
  size_t n = p ? p - in + 1 : strlen(in);
  if (n >= size) n = 0;
  memcpy(out, in, n), out[n] = 0;
}

// OeBB station names as people say them: "Linz/Donau Hbf" -> "Linz Hbf", "Amstetten NÖ Bahnhof" -> "Amstetten NÖ"
inline void shortStation(char *s) {
  for (const char *cut : {" (", " Gl."})
    if (char *p = strstr(s, cut)) *p = 0;
  for (const char *tail : {" Bahnhof", " Bahnhst"}) {
    size_t n = strlen(s), t = strlen(tail);
    if (n > t && !strcmp(s + n - t, tail)) s[n - t] = 0;
  }
  if (char *p = strstr(s, "/Donau")) memmove(p, p + 6, strlen(p + 6) + 1);
}

// Web pages without a feed (local.cpp): the text between `open` and the next `close` from *p on, as plain().
// Moves *p behind it. false: not there
inline bool between(const char *&p, const char *open, const char *close, char *out, size_t size) {
  const char *a = strstr(p, open), *e = a ? strstr(a += strlen(open), close) : nullptr;
  if (!e) return false;
  char raw[400];
  snprintf(raw, sizeof(raw), "%.*s", (int)(e - a), a);
  plain(raw, out, size);
  p = e + strlen(close);
  return true;
}

// between() from the middle of a tag: what follows its ">"
inline char *afterTag(char *s) {
  char *e = strchr(s, '>');
  return e ? e + 1 : s;
}

// days since 1970
inline long dayNumber(int y, int m, int d) {
  char s[40];
  snprintf(s, sizeof(s), "%d-%d-%dT0:0", y, m, d);
  return utcMinutes(s) / 1440;
}

// Tuernitz's waste calendar is one for its three places: "Restmüll Lehenrotte und Freiland" -> "Restmüll" for
// Freiland, false for Türnitz. "Biomüll" is everybody's. The recycling centre's opening hours are no collection
inline bool forPlace(char *what, const char *place) {
  char *first = nullptr;
  bool mine = false;
  for (const char *v : {"Türnitz", "Lehenrotte", "Freiland"})
    if (char *at = strstr(what, v)) {
      if (!first || at < first) first = at;
      mine |= !strcmp(v, place);
    }
  if (strstr(what, "sammelzentrum")) return false;
  if (!first) return true;
  while (first > what && strchr(" -", first[-1])) first--;
  *first = 0;
  return mine;
}
