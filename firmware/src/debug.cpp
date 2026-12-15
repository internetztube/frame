// Debug app: everything needed to tell from a photo of the panel what is going on (power, sensor, network).
#include <WiFi.h>
#include <esp_system.h>
#include "frame.h"

extern int motion, motionMv, sleepMvMin, sleepMvMax, seenMv[2][2][2]; // main.cpp
extern uint32_t motionEdges, awakeUntil, sleptMs;
extern const char *awakeWhy;
extern bool usbPowered;
bool motionStuck();

static int rowY, rowX, rowW;

static void row(const char *label, const String &value) {
  const int f = 6; // the smallest: everything has to be on the panel
  text(label, f, rowX, rowY, rowW);
  wrap(value.c_str(), f, rowX + rowW * 2 / 5, rowY, rowW * 3 / 5, 2); // ponytail: 2 lines, longer values end in "..."
  rowY += lineH(f) * (textW(value.c_str(), f) > rowW * 3 / 5 ? 2 : 1) + 3;
}

static String volt(int mv) { return String(mv / 1000.0f, 2) + " V"; }

static String range(int *r) { return r[1] ? volt(r[0]) + " to " + volt(r[1]) : String("-"); }

static String span(uint32_t s) {
  char b[24];
  if (s < 3600) snprintf(b, sizeof(b), "%u min %u s", s / 60, s % 60);
  else snprintf(b, sizeof(b), "%u h %u min", s / 3600, s / 60 % 60);
  return b;
}

const char *resetWhy() { // also in /api/status
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW: return "restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog (hung)";
    case ESP_RST_BROWNOUT: return "brownout (voltage dropped)";
    case ESP_RST_DEEPSLEEP: return "woke from a stop";
    case ESP_RST_USB: return "USB (flashed)";
    default: return "other";
  }
}

static void render() {
  int sw = epd._bbep.width, sh = epd._bbep.height, mx, my;
  matInset(mx, my);
  ink = BBEP_BLACK, paper = BBEP_WHITE;
  epd.fillScreen(paper);
  rowX = 20 + mx, rowW = sw - 2 * rowX, rowY = 20 + my;
  char clock[12] = "";
  struct tm t;
  if (getLocalTime(&t, 0)) strftime(clock, sizeof(clock), "%H:%M:%S", &t);
  text("Debug", 4, rowX, rowY, rowW);
  text(clock, 2, sw - rowX - textW(clock, 2), rowY, rowW);
  rowY += cap(4) + 12;
  // the warning: this mode never sleeps, so it empties the battery in about two days
  const char *warn = "! ALWAYS ON: DRAINS THE BATTERY";
  epd.fillRect(rowX, rowY, rowW, cap(0) + 12, ink);
  ink = paper;
  text(warn, 0, rowX + (rowW - textW(warn, 0)) / 2, rowY + 6, rowW);
  ink = BBEP_BLACK;
  rowY += cap(0) + 22;

  bool saver = !strcmp(config["power"] | "saver", "saver");
  row("Power", !saver ? "always live (power saver is off)"
               : usbPowered ? "live: computer on USB"
               : "live: debug mode never sleeps");
  row("Up / asleep", span(millis() / 1000) + " / " + span(sleptMs / 1000));
  row("Last start", resetWhy());
  int mv = batteryMv(), pct = batteryPct();
  row("Battery", pct < 0 ? String("none (") + volt(mv) + ")" : volt(mv) + ", " + pct + " %" + (charging() ? ", charging" : ""));
  row("Chip", String((int)temperatureRead()) + " C");
  rowY += 8;
  // rest ~2.2 V, motion ~3.2 V. 0 V: sensor wire on ground; always 3.2 V: sensor has no power or no ground
  row("Sensor now", volt(motionMv) + " = " + (motionStuck() ? "stuck on, ignored" : motion ? "motion" : "rest"));
  row("Sensor limit", volt(config["motionMv"] | 2700) + " (rest 2.2 / motion 3.2)");
  row("Moved", String((motionEdges + 1) / 2) + " x since start");
  row("Battery: rest", range(seenMv[0][0]));
  row("Battery: motion", range(seenMv[0][1]));
  row("USB: rest", range(seenMv[1][0]));
  row("USB: motion", range(seenMv[1][1]));
  row("Sensor asleep", sleepMvMin < 0 ? String("not slept yet") : volt(sleepMvMin) + " to " + volt(sleepMvMax));
  row("Buttons", String("1: sensor  2: ") + (digitalRead(3) ? "up" : "pressed") + "  3: " + (digitalRead(5) ? "up" : "pressed"));
  rowY += 8;
  bool on = WiFi.status() == WL_CONNECTED;
  row("Wi-Fi", on ? WiFi.SSID() + ", " + WiFi.RSSI() + " dBm" + (WiFi.RSSI() < -80 ? " (weak)" : "") : String("not connected"));
  row("Address", on ? WiFi.localIP().toString() : String("-"));
  row("Internet", netTrouble() ? netTrouble() : "ok");
  rowY += 8;
  row("Name", apName);
  row("Firmware", __DATE__ " " __TIME__);
  row("Memory", String(ESP.getFreeHeap() / 1024) + " kB free");
  drawFooter();
  show(true);
}

void debugStart() {
  stayAwake(15000, "debug mode");
  render();
}

uint32_t debugTick() {
  stayAwake(15000, "debug mode");
  render();
  return 3000; // the sensor voltage is what one watches here
}
