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

// transit.cpp: Inter Bold text (sizes 0-5), also used by news.cpp. Draws in `ink`
extern int ink, paper;
int cap(int f);   // height of a capital
int lineH(int f);
int text(const char *s, int f, int x, int y, int maxW, bool draw = true); // top of the capitals at y, cut at maxW
int textW(const char *s, int f);
int wrap(const char *s, int f, int x, int y, int maxW, int lines, bool draw = true); // whole words, "..." at the end; lines used
void divider(int x, int y, int w);

// apps: start() draws the first frame, tick() returns ms until it wants to run again
struct App {
  const char *id;
  void (*start)();
  uint32_t (*tick)();
  bool rotates; // draws in the current orientation (epd width/height), not fixed 800x480
};
extern const App apps[];
extern const uint8_t *const SANS[7]; // Inter Bold 9, 11, 14, 17, 20, 24 and 6 (transit.cpp)
