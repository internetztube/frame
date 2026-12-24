# eink-frame

Website and manual: [frame.k4.at](https://frame.k4.at)

It looks like a printed picture. Then you walk past, and it wakes up and tells you when your train leaves.

No cable on the wall, no account, no subscription, no cloud. And if you want it to show something else, tell Claude
Code, and it builds that for you.

## Build your own

### What to buy

| | What | Good to know |
| --- | --- | --- |
| 1 | **[TRMNL 7.5" (OG) DIY Kit](https://www.seeedstudio.com/TRMNL-7-5-Inch-OG-DIY-Kit-p-6481.html)** by Seeed Studio | Display, small computer **and battery** (2000 mAh) in one box, nothing else to buy for it. 44.90 US dollars plus shipping (December 2026) |
| 2 | **Motion sensor "AM312"** | Tiny. It wakes the frame when you walk past. The firmware expects one |
| 3 | **Picture frame with a passepartout** | Opening 139 x 89 mm, deep enough for the battery. Another size works too: set it on the frame's web page |

Also: a USB-C cable that carries data, a soldering iron for three wires, a computer with Chrome or Edge.

### How to build it

1. **Plug in the display.** Open the latch, push the flat cable in straight, close the latch. Always without power: no
   USB, no battery.
2. **Solder the sensor**, with the battery unplugged. Three wires:

   | AM312 | goes to |
   | --- | --- |
   | VIN | battery connector, plus |
   | GND | battery connector, minus |
   | OUT | KEY1 button, the pad that reads about 3.2 V when the button is not pressed |

3. **Connect the battery.** Red to plus, black to minus. Check it twice.
4. **Load the software.** Plug in USB-C, open [frame.k4.at/flash](https://frame.k4.at/flash/) in Chrome or Edge and
   click the button. Updates work the same way; Wi-Fi and settings stay.
5. **Put it in the frame**, sensor at the bottom, looking down. The serial command `mat` draws the outline of the
   passepartout on the display, so you can glue it on straight.

Then scan the QR code on the display, and it is yours.

## What it shows

- **transit**: the next departures and disruptions of your stops: Wiener Linien, Linz AG Linien and ÖBB trains (with planned and live time, if you like only the direct ones to the destinations you pick)
- **news**: the current orf.at headlines
- **flights**: a live map of the planes above you
- **online**: a plain "I'm on the Wi-Fi" screen
- **debug**: every voltage and state on the display, for finding faults, also from a photo. Never sleeps, so it drains the battery

The point of this repo is the next one: yours.

## Using the frame

1. **Power.** Charge it over USB-C. The battery icon is bottom right.
2. **Wi-Fi.** On first start the panel shows a QR code. Scan it, join the frame's own network
   (`eink-frame-xxxx`), pick your Wi-Fi. The frame restarts and shows its address.
3. **Settings.** Open that address (or `http://eink-frame-xxxx.local`) in a browser on the same Wi-Fi. Pick the
   app, the orientation and the passepartout window there.
4. **Sleep.** With nobody in the room the frame sleeps and updates once an hour. Movement wakes it. While it
   sleeps the web UI is off, so the footer shows "ASLEEP" and no address.

### If something is off

Plug in USB-C first and give it a minute. If that does not help, tell the person who gave you the frame, or connect it to a
computer and let Claude Code look: `firmware/serial.log` says what the frame is doing (see "Hacking it").

### No buttons

In its picture frame the device has a display, a USB-C port and a motion sensor, nothing to press.

- **Wi-Fi gone or changed**: stand in front of it. After 30 seconds without Wi-Fi the setup screen with the QR
  code opens by itself. If the router was only off, the frame tries the old Wi-Fi again every 5 minutes. After
  15 minutes it says "No Wi-Fi" and pauses, with another try every half hour, so the battery survives.
- **Start over**: "Reset everything" in the web UI erases Wi-Fi, settings and maps. Without Wi-Fi: `factory` over USB.

On the bare board KEY3 still works: a press wakes it for 5 minutes, 3 s = Wi-Fi setup, 10 s = factory reset.

### How fresh is what I see?

| App | Awake | Asleep |
| --- | --- | --- |
| transit | new data every 30 s, countdown redrawn every 10 s | once an hour, as intervals ("alle 4 min") |
| flights | new positions every 15 s, planes move every 3 s | once an hour |
| news | every 5 minutes | once an hour |

A redraw takes about 1.5 seconds and doesn't flicker; every 10 minutes the panel flashes once to clean itself.

### What the frame tells you

| On the panel | Meaning | What to do |
| --- | --- | --- |
| `LIVE MOTION 192.168.x.x` | awake, the web UI is at that address. The word says why: `MOTION`, `WEB` (the page is open), `USB` (a computer is plugged in, it never sleeps then), `BUTTON`, `DEBUG` | nothing |
| `ASLEEP 14:05, next 15:05` | sleeping, shows the data of 14:05 | move, or wait |
| `NO WI-FI - SETUP OPENS IN A MOMENT` | it can't reach your Wi-Fi | check the router, or wait 30 s for the QR code and set the Wi-Fi up again |
| "No Wi-Fi" full screen | no Wi-Fi for 15 minutes, it pauses to save the battery | turn the router on; it tries every half hour and then shows the QR code for 5 minutes |
| `NO INTERNET` | Wi-Fi works, the data sources don't answer | usually passes by itself |
| `LOW BATTERY, PLEASE CHARGE` | 15 % or less | plug in USB-C |
| "Battery empty" full screen | it switched itself off to protect the cell | plug in USB-C, it returns within ten minutes |
| "Too hot" full screen | the board got hotter than 70 °C and switched itself off | unplug the charger, take it out of the sun; it returns when it has cooled down |
| "Battery problem" full screen | the battery voltage is higher than it may ever be | unplug the charger and don't charge it again before someone has looked at the battery |

The frame measures the temperature of its chip, not of the battery itself: there is no sensor on the cell.
Charge it where you would charge a phone, not under a pillow and not in the sun.

## Hacking it

You need a Mac or Linux machine, a USB-C data cable, [PlatformIO](https://platformio.org/install/cli) and Node 24+.

```sh
git clone https://github.com/internetztube/frame.git && cd frame
cd firmware && ./flash.sh        # builds and flashes over USB, backs up the stock flash once
tail -f serial.log               # what the board says
```

`flash.sh` waits for the board. If it doesn't show up: hold BOOT, tap RESET, release BOOT.

### With Claude Code

Open the repo in [Claude Code](https://claude.com/claude-code) and say what you want, for example:

> Add an app that shows today's weather for Vienna from open-meteo.com, big temperature, three-day outlook.

`CLAUDE.md` tells Claude how the firmware is built, how to add an app and how to check the result on the real
panel, so it can flash, look at what the panel shows and fix it by itself.

### By hand: a new app in four steps

An app is one C++ file with two functions. `firmware/src/news.cpp` is the shortest complete example.

1. **Write it**, `firmware/src/hello.cpp`:

   ```cpp
   #include "frame.h"

   static void render() {
     int mx, my;
     matInset(mx, my);                       // stay inside the passepartout
     ink = BBEP_BLACK, paper = BBEP_WHITE;
     epd.fillScreen(paper);
     text("Hello", 5, mx + 20, my + 20, epd._bbep.width - 2 * mx - 40);
     drawFooter();                           // battery + status, bottom right
     show(true);                             // true = partial refresh, no flicker
   }

   void helloStart() { render(); }
   uint32_t helloTick() { render(); return 60000; } // ms until the next call
   ```

2. **Register it** in `firmware/src/main.cpp`: declare the two functions next to the others and add
   `{"hello", helloStart, helloTick, true},` to `apps[]`.
3. **Make it selectable**: add a radio button with `value="hello"` in `ui/src/web/index.html`, then
   `cd ui && npm install && npm run build` (writes `firmware/src/ui.h`).
4. **Flash and look**: `cd firmware && ./flash.sh`, then `cd ../ui && npm run screen` turns what the panel
   shows into `ui/screen.png`.

Things worth knowing before you draw:

- The panel is 800 x 480, 1 bit per pixel. In portrait the buffer is 480 x 800: use `epd._bbep.width/height`.
- `text()`, `wrap()`, `textW()`, `lineH()` (in `frame.h`) draw Inter Bold in sizes 0-5 (6 is the tiny one).
- Fetching data: call `netResult(code == 200)` after a request so the footer can say "NO INTERNET".
- While the frame sleeps, `asleep` is true and your picture stays for an hour: don't draw a ticking clock then.
- Keep the bottom 32 px free for the footer.

### Serial commands

`echo <command> > firmware/serial.in` while `monitor.py` runs (`flash.sh` starts it):

`app <id>` switch app, `mat` passepartout outline for gluing, `pins` voltage on the three KEY pads (which one is the sensor on?), `dump` framebuffer for `npm run screen`, `panel` timed full refresh, `sleep` force the
power saver, `portal` Wi-Fi setup, `restart`, `empty` / `hot` show the stop screens for 20 s, `nonet` fake a
dead internet connection, `factory` erase everything.

### HTTP API

`GET /api/status`, `GET|PUT /api/config` (one JSON, the board restarts the app), `GET /api/screen` (the
framebuffer), `PUT /api/bg` (1-bit backgrounds the browser rendered), `GET /api/battery` (voltage log), `PUT /api/factory`
(erase everything; only accepted from the frame's own page).

## Other boards and stock firmware

`./flash.sh c6` builds for the Seengreat ESP32-C6 E-Paper Driver Board as well. That port is experimental.

To go back to the stock firmware: `esptool.py write_flash 0 backup/original-<mac>.bin` (the backup `flash.sh`
made on the first run).

## Website and brand

`site/` is the website: plain files, no build step. Put it on Cloudflare with `npx wrangler deploy` (`wrangler.jsonc` sets the
domain `frame.k4.at`; use your own, or delete the `routes` line to get a workers.dev address).

`site/flash/` puts the firmware on a frame from the browser (Web Serial, code in `ui/src/flash.ts`). After a firmware change:
`cd firmware && pio run -e frame && cd ../ui && npm run flasher`, then deploy.

`brand/` is the look of everything (website, control panel, Wi-Fi dialog, setup screens): black, white, one spot colour, dither
instead of grey, Inter, line pictograms. After a change: `cd ui && npm run brand && npm run splash && npm run build`.

## Credits

- Map data © [OpenStreetMap](https://www.openstreetmap.org/copyright) contributors, tiles by
  [OpenFreeMap](https://openfreemap.org)
- Plane positions: [adsb.fi](https://adsb.fi), [adsb.lol](https://adsb.lol); routes: [adsbdb.com](https://www.adsbdb.com)
- Departures and stations: Wiener Linien open data, CC BY 4.0; Linz AG Linien timetable service; ÖBB Scotty
- Airports: [OurAirports](https://ourairports.com), public domain
- Font: [Inter](https://rsms.me/inter/), SIL Open Font License
- Display driver: [bb_epaper](https://github.com/bitbank2/bb_epaper); Wi-Fi setup: WiFiManager; JSON: ArduinoJson
- Pin map from [usetrmnl/trmnl-firmware](https://github.com/usetrmnl/trmnl-firmware)

Code: MIT, see `LICENSE`. Not affiliated with TRMNL, ORF, Wiener Linien, Linz AG or ÖBB.
