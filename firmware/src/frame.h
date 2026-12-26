// Shared declarations between main / display / web / apps.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <bb_epaper.h>

#define W 800
#define H 480
#define FRAME_BYTES (W * H / 8) // 1 bit per pixel, MSB first, 1 = white

extern BBEPAPER epd;
extern String apName; // eink-frame-xxxx
extern JsonDocument config; // /config.json, written by the web UI

// display.cpp
void displayInit();
void displayTune(); // apply config.partialFrames
void show(bool partial);       // push the framebuffer to the panel, returns while it refreshes
void displayLoop();            // finishes a running refresh
bool displayBusy();            // a refresh is still running
void requestFull();            // next show() does a full refresh (app switch)
void dumpFrame();              // framebuffer as FRAME:<base64> on serial, for self-checks
int fitFont(const String &s, int maxW, std::initializer_list<const void *> fonts);
void showCard(const uint8_t *land, const uint8_t *port, const String &qr, const String &sub, const String &main);
void drawFooter(); // battery + footerNote(), small print bottom right
String footerNote(bool brief = false); // "ASLEEP 14:05, next 15:05 ..." or "LIVE  <ip>"
extern const char *footerOverride;    // shown instead, e.g. while waking up
#define BAND 5         // px of dither between the parts of a screen
#define FOOTER_H 22    // above the passepartout's edge
int footerW();
void matInset(int &x, int &y);
void matGuide();  // serial "mat": the passepartout outline, for gluing
void panelTest(); // serial "panel": one timed full refresh
int batteryMv(bool fresh = false);   // 0-ish: no battery
int batteryPct();  // -1: no battery
int drawBattery(int x, int y, bool draw = true, int ink = BBEP_BLACK); // icon + "87%", returns the width
bool loadBackground(const char *app); // /bg/<app>.bin into the framebuffer, false if missing

// web.cpp
void webInit();
void webLoop();

// main.cpp
void saveConfig();
void startApp();        // (re)start the app named in config["app"]
void requestStartApp(); // same, but from loop(): for HTTP handlers, so the response goes out first
void factoryReset();          // Wi-Fi, settings, maps: gone. Restarts into the setup
void stayAwake(uint32_t ms, const char *why = "other"); // power saver: keep Wi-Fi and the apps live for ms
void netResult(bool ok);     // apps: a fetch worked / failed. The footer says "NO INTERNET" when they keep failing
const char *netTrouble();    // "NO WI-FI", "NO INTERNET" or nullptr
bool charging();             // display.cpp
extern bool asleep;          // power saver: the apps draw their "not live" view
// config.lang "de": German on the panel (the apps that have both). L("today", "heute"); *L("", "d") = is it German
// config.look "paper": the screen as a newspaper page (24.12.2026, for the Brussels frame: "wie ein Senior Designer"):
// a masthead with the day, no black bars and grey bands, a part's name small under a rule, dotted lines between rows
inline bool paperLook() { return !strcmp(config["look"] | "", "paper"); }
// config.look "cards": every part a card with a round frame, a pictogram and its name ("Kacheln", like a phone's widgets)
inline bool cardLook() { return !strcmp(config["look"] | "", "cards"); }
#define CARD_PAD 6          // between a card's frame and what is in it
#define CARD_GAP 6           // between two cards, both ways
extern bool partLevel;       // cards: the card beside this one ends where this one ends (set by the app, e.g. the quotes)
extern bool partHug;         // main.cpp: this card ends where its content ends, another one follows in the same cell
extern const char *partApp;  // main.cpp: the app that draws now, for its pictogram
inline const char *L(const char *en, const char *de) { return strcmp(config["lang"] | "en", "de") ? en : de; }

// transit.cpp: Inter Bold text (sizes 0-5), also used by news.cpp. Draws in `ink`
extern int ink, paper;
int cap(int f);   // height of a capital
int lineH(int f);
int text(const char *s, int f, int x, int y, int maxW, bool draw = true); // top of the capitals at y, cut at maxW
int textW(const char *s, int f);
void dither(int x, int y, int w, int h); // one bit's grey
int wrap(const char *s, int f, int x, int y, int maxW, int lines, bool draw = true); // whole words, "..." at the end; lines used
void divider(int x, int y, int w);
int tabular(const char *s, int f, int right, int y, bool draw = true); // ASCII with every figure in an equally wide cell, right edge at `right`; the width

// Several apps on one screen (config.below under config.app, display.cpp). All an app does for it: end its content
// reserveH() above the footer, and call drawFooter() and show() as ever.
int reserveH();
void partBegin(int fromPct, int pct, int col, int span, int cols, bool clip = false); // main.cpp: where the app that draws next goes
void partReset();

// layout.cpp: the layout system, read its head before laying out a screen. i = column, n = columns
#define LAY_MARGIN 0 // px inside the passepartout (matInset() leaves 2 mm already)
#define LAY_GAP 24   // between columns
void laySpan(int i, int n, int &x, int &w, int &lx, int &lw); // the column's text (x, w) and its bars and rules (lx, lw)
int layBar(int i, int n, int y, const char *title, const char *value = nullptr); // a part's head; the height to its first row
void layRule(int i, int n, int y);                                                // between rows
extern int layUsed;   // where the last layEnd() ended: how much of its height an app used
void partTrim(int w); // display.cpp: the part that draws now is only that wide, at the right of its place (before it draws); unlike partShrink() nobody takes what it gives up
void partShrink(int w); // display.cpp: the part that draws now is only that wide, at the right of its columns (before it draws)
extern char footNote[64]; // display.cpp: a line an app wants in the footer, between the battery and the time ("" = none)
extern int partStepW, partStepY; // the part that draws now is an L: wider by partStepW px at its right, but only from its own y partStepY down (0: a rectangle)
extern int partSplit; // set by the app that draws: its card is two cards, split at this x of its own screen (0: one card)
extern int partNarrow; // set before partBegin(): this part is that many % narrower than its columns (config.<app>.narrow)
extern int partAfter; // set before partBegin(): this part goes right below that y of the part before it (0: its own place)
int layEnd(int i, int n, int y);                                                  // below a part's last row; its height
void layColRule(int n, int y, int h);                                             // between columns

// Big tables live in the PSRAM (8 MB), not in the 90 kB of internal memory: TLS needs 50 kB of that in one piece, and
// 27 kB of static tables made every fetch fail ("SSL - Memory allocation failed", 24.12.2026). Without PSRAM: the heap
template <class T> T *big(size_t n) {
  void *p = ps_calloc(n, sizeof(T));
  return (T *)(p ? p : calloc(n, sizeof(T)));
}

// apps: start() draws the first frame, tick() returns ms until it wants to run again
struct App {
  const char *id;
  void (*start)();
  uint32_t (*tick)();
  bool rotates; // draws in the current orientation (epd width/height), not fixed 800x480
};
extern const App apps[];
extern const uint8_t *const SANS[11]; // Inter Bold 9, 11, 14, 17, 20, 24 and 6, 40 and 60 ("*" to "H" only), 7 and 8 (transit.cpp)
