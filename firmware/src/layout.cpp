// The layout system: what every app builds its screen from, so two of them on one panel look like one thing and can
// still be told apart. It is the departure board's vocabulary:
//   - Grid: LAY_MARGIN inside the passepartout's window, 1 to 3 equal columns with LAY_GAP between them. Text stays in its
//     column; bars, rules and bands run to the panel's edge (under the passepartout) or to the middle of the gap.
//   - A part starts with layBar(): its name white on black, a value at the right (a time, a date). One bar = one thing.
//   - Rows of a part: one type size, layRule() between them. Columns: layColRule() between them.
//   - A part ends with layEnd(): a line and a band of grey. Then the next bar.
//   - Type (text(), Inter Bold): 0 in bars, 1 for secondary figures (dates), 2 to 5 for rows, the biggest that fits whole.
//     6 only for notices. Figures that stand under each other: tabular().
//   - Black is for bars. Attention (today, tomorrow) = a light grey ground under a whole row or cell, the text stays ink.
//     Darker grey (dither) = structure: bands and thin lines.
#include "frame.h"

void laySpan(int i, int n, int &x, int &w, int &lx, int &lw) {
  int mx, my;
  matInset(mx, my);
  const int sw = epd._bbep.width;
  int m = mx + LAY_MARGIN;
  // cards: everything stays inside the frame
  if (cardLook()) m += CARD_PAD;
  w = (sw - 2 * m - LAY_GAP * (n - 1)) / n, x = m + i * (w + LAY_GAP);
  if (cardLook()) { lx = i ? x - LAY_GAP / 2 : x, lw = (i == n - 1 ? x + w : x + w + LAY_GAP / 2) - lx; return; }
  lx = i ? x - LAY_GAP / 2 : 0, lw = (i == n - 1 ? sw : x + w + LAY_GAP / 2) - lx;
}

// a card's pictogram, 16 px, line icons drawn in code
static void pictogram(const char *app, int x, int y) {
  auto line = [&](int a, int b, int c, int d) { epd.drawLine(x + a, y + b, x + c, y + d, ink); };
  if (!strcmp(app, "weather")) { // a cloud
    epd.drawCircle(x + 5, y + 9, 4, ink), epd.drawCircle(x + 10, y + 7, 5, ink);
    epd.fillRect(x + 2, y + 9, 13, 5, paper), line(2, 13, 14, 13), line(1, 10, 1, 12), line(15, 9, 15, 12);
  } else if (!strcmp(app, "stib") || !strcmp(app, "transit")) { // a tram
    epd.drawRoundRect(x + 2, y + 3, 12, 10, 2, ink), line(2, 8, 13, 8), line(5, 0, 10, 0), line(8, 0, 8, 3);
    epd.fillRect(x + 4, y + 14, 2, 2, ink), epd.fillRect(x + 10, y + 14, 2, 2, ink);
  } else if (!strcmp(app, "football")) { // a ball
    epd.drawCircle(x + 8, y + 8, 7, ink), epd.fillCircle(x + 8, y + 8, 2, ink);
    line(8, 1, 8, 5), line(2, 6, 6, 8), line(14, 6, 10, 8), line(4, 14, 7, 10), line(12, 14, 9, 10);
  } else if (!strcmp(app, "stocks")) { // a rising line
    line(1, 13, 5, 8), line(5, 8, 9, 11), line(9, 11, 15, 3), line(11, 3, 15, 3), line(15, 3, 15, 7);
  } else { // a page: headlines and everything else
    epd.drawRect(x + 2, y + 1, 12, 14, ink), line(5, 5, 11, 5), line(5, 8, 11, 8), line(5, 11, 9, 11);
  }
}

int layBar(int i, int n, int y, const char *title, const char *value) {
  int x, w, lx, lw;
  laySpan(i, n, x, w, lx, lw);
  // config.noTitle = ["football", "news"]: these cards without their name ("bitte entferne die Überschrift")
  for (JsonVariantConst v : config["noTitle"].as<JsonArrayConst>())
    if (cardLook() && partApp && v == partApp) return 2 + CARD_PAD;
  if (cardLook()) { // pictogram, name, the value small at the right; the frame comes from partKeep()
    const int ty = y + 6 + CARD_PAD, ix = i == 0 && partApp && 24 + textW(title, 0) <= w ? 24 : 0; // no room for both: the name without its pictogram, never cut
    if (ix) pictogram(partApp, x, ty + cap(0) / 2 - 8);
    const int vw = value && *value && ix + textW(title, 0) + 12 + textW(value, 6) <= w ? textW(value, 6) : 0;
    if (vw) text(value, 6, x + w - vw, ty + cap(0) - cap(6), vw);
    text(title, 0, x + ix, ty, w - ix - vw - (vw ? 12 : 0));
    return 6 + CARD_PAD + cap(0) + 9;
  }
  if (paperLook()) { // a rule over the column, the name under it, the value small
    epd.fillRect(x, y, w, 2, ink);
    const int vw = value && *value && textW(title, 0) + 12 + textW(value, 6) <= w ? textW(value, 6) : 0;
    if (vw) text(value, 6, x + w - vw, y + 9 + cap(0) - cap(6), vw);
    text(title, 0, x, y + 9, w - vw - (vw ? 12 : 0));
    return cap(0) + 20;
  }
  const int h = cap(0) + 10;
  epd.fillRect(lx, y, lw, h, ink);
  std::swap(ink, paper);
  if (value && textW(title, 0) + 8 + tabular(value, 0, 0, 0, false) > w) value = nullptr; // a narrow column: the title alone
  const int vw = value && *value ? tabular(value, 0, x + w, y + 5) : 0;
  text(title, 0, x, y + 5, w - vw - (vw ? 8 : 0));
  std::swap(ink, paper);
  return h + 7;
}

void layRule(int i, int n, int y) {
  int x, w, lx, lw;
  laySpan(i, n, x, w, lx, lw);
  if (paperLook() || cardLook()) {
    for (int px = x; px < x + w; px += 3) epd.drawPixel(px, y, ink); // dotted, inside the column
    return;
  }
  epd.fillRect(lx, y, lw, 1, ink);
}

int layUsed = 0, partAfter = 0; // see frame.h
int layEnd(int i, int n, int y) {
  int x, w, lx, lw;
  laySpan(i, n, x, w, lx, lw);
  if (cardLook()) return layUsed = y + CARD_PAD + CARD_GAP, 1 + BAND; // the frame closes right below
  if (!paperLook()) epd.fillRect(lx, y, lw, 1, ink), dither(lx, y + 1, lw, BAND); // paper: air ends a part
  layUsed = y + 1 + BAND;
  return 1 + BAND;
}

void layColRule(int n, int y, int h) {
  for (int i = 1, x, w, lx, lw; i < n; i++) laySpan(i, n, x, w, lx, lw), epd.fillRect(lx, y, 1, h, ink);
}
