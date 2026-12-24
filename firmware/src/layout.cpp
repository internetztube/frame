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
  const int sw = epd._bbep.width, m = mx + LAY_MARGIN;
  w = (sw - 2 * m - LAY_GAP * (n - 1)) / n, x = m + i * (w + LAY_GAP);
  lx = i ? x - LAY_GAP / 2 : 0, lw = (i == n - 1 ? sw : x + w + LAY_GAP / 2) - lx;
}

int layBar(int i, int n, int y, const char *title, const char *value) {
  int x, w, lx, lw;
  laySpan(i, n, x, w, lx, lw);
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
  epd.fillRect(lx, y, lw, 1, ink);
}

int layUsed = 0, partAfter = 0; // see frame.h
int layEnd(int i, int n, int y) {
  int x, w, lx, lw;
  laySpan(i, n, x, w, lx, lw);
  epd.fillRect(lx, y, lw, 1, ink);
  dither(lx, y + 1, lw, BAND);
  layUsed = y + 1 + BAND;
  return 1 + BAND;
}

void layColRule(int n, int y, int h) {
  for (int i = 1, x, w, lx, lw; i < n; i++) laySpan(i, n, x, w, lx, lw), epd.fillRect(lx, y, 1, h, ink);
}
