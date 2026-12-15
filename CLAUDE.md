# eink-frame

A hackable e-ink picture frame: Seeed TRMNL 7.5" (OG) DIY Kit (XIAO ESP32-S3 Plus on the EE04 board, UC8179
800x480 b/w), AM312 motion sensor, Li-ion cell, in a picture frame behind a passepartout. Runs standalone, no
server. The owner got it as a gift and wants to build their own apps on it: keep what's there working, keep it
robust, keep it simple.

## Layout
- `firmware/` — PlatformIO, C++. `main.cpp` Wi-Fi portal + app table + power saver + safety stops + serial,
  `display.cpp` panel, footer, battery, `web.cpp` UI/API, `flights.cpp` radar, `transit.cpp` Wiener Linien + the
  text helpers, `news.cpp` orf.at headlines (the shortest complete app: copy it).
  `./flash.sh [c6]` flashes over USB (and backs up the stock flash once). No flashing over Wi-Fi.
  `monitor.py` logs serial to `serial.log`, commands via `echo ... > serial.in`.
- `ui/` — TypeScript. `src/web/` is the web UI the board serves (`npm run build` -> `firmware/src/ui.h`,
  `npm run dev` for `http://localhost:8000/?device=http://<ip>`). `src/splash.ts` renders the setup/online
  screens -> `firmware/src/splash.h`. `npm run screen` turns the board's last framebuffer dump into `ui/screen.png`.
- `backup/` — stock flash per board (ignored). Restore: `esptool.py write_flash 0 backup/original-<mac>.bin`.

## Adding an app
1. `firmware/src/<name>.cpp` with `void <name>Start()` (draws the first frame) and `uint32_t <name>Tick()`
   (redraws, returns ms until the next call). Include `frame.h`.
2. `main.cpp`: declare both next to the other apps, add `{"<name>", <name>Start, <name>Tick, true}` to `apps[]`.
3. `ui/src/web/index.html`: a radio button `name="app" value="<name>"`; settings go into the one config JSON
   (`config["<name>"]`). `cd ui && npm run build`.
4. Flash, then check the real panel (see Self-check).

Rules every app follows:
- Draw inside `matInset(mx, my)` (the passepartout window) and use `epd._bbep.width/height`, never fixed 800x480:
  in portrait the buffer is 480x800.
- Bottom 32 px belong to `drawFooter()` (battery, status). Call it before `show()`.
- `show(true)` = partial refresh. Full refreshes happen on app switch and every `fullEvery` min by themselves.
- Text: `text()`, `wrap()`, `textW()`, `lineH()`, `cap()` from `frame.h`, Inter Bold sizes 0-5, 6 = tiny. The fonts
  render much bigger than their names. Never cut text mid-word: measure with `draw = false`, drop what doesn't fit.
  Numbers that change go in fixed cells (`tabular()` in transit.cpp), or they jump.
- After each HTTP request: `netResult(code == 200)`. Read the whole body (`http.getString()`) before parsing;
  parsing the TLS stream directly ended early ("IncompleteInput").
- `asleep` true = the frame is about to sleep for an hour: draw a view that can't go stale (no seconds, no
  countdowns).
- bb_epaper's `getStringBox()` copies into an 80 byte stack buffer unchecked: measure long text in pieces
  (`text()` does), keep text from the network short.

## Self-check (always)
Flash, then look at the real panel content, not a preview. After every refresh the board dumps its framebuffer
over serial; `cd ui && npm run screen` decodes it into `ui/screen.png` (and reads any QR code). Read that image
before reporting something as done. `http://<board-ip>/` shows the live framebuffer too.
The board's address is in the footer and in `firmware/serial.log` (`wifi ok, ip=...`).
Check both orientations when you touch a layout (`PUT /api/config` with `{"rotation": 0}` / `270`,
`Content-Type: application/json`), and put the owner's setting back.

Serial commands: `app <id>`, `mat` (passepartout outline for gluing, stays until restart), `dump`, `panel` (timed full refresh), `sleep`, `portal`, `restart`,
`empty` / `hot` (the stop screens, back after 20 s), `nonet` (footer says NO INTERNET until a fetch works),
`factory` (erases everything).

## How it works
- The browser does the heavy lifting (map rendering from OpenFreeMap vector tiles) and uploads 1-bit backgrounds
  (`PUT /api/bg`). The board fetches live data itself and draws on top.
- Config is one JSON in LittleFS (`/api/config`); the UI writes it, the board restarts the app.
- Framebuffer format everywhere: 48000 bytes, 1 bit/px, MSB first, 1 = white.
- Portrait (`config.rotation` 90/270): bb_epaper draws into 480 px wide rows and rotates while sending. The dump
  (`FRAME:P...`) and `/api/screen` (`X-Rotation`) are 480x800 then. Default: portrait, 270.
- Passepartout (`config.matW/matH`, mm): apps draw inside the window minus 2 mm a side. Default 141 x 91;
  unset or < 20 means the default. `inset()` in `ui/src/web/orientation.ts` mirrors `matInset()`.
- How often: flights fetch every 15 s and redraw every 3 s; transit fetches every 30 s (notices every 2 min)
  and redraws every 10 s; news every 5 min. Asleep: once per `idleMin` (60). A partial refresh takes ~1.4 s,
  a full one ~4 s.
- Flights: positions from adsb.fi, adsb.lol as fallback (500 requests per IP and day). Routes from
  Flightradar24 when `flights.fr24Key` is set (the key never leaves the board, TLS pinned in `roots.h`), else
  adsbdb.com with a plausibility check (`misfit()`, mirrored in `firmware/misfit_test.py`). Art styles live in
  `ui/src/web/styles.ts`: map renderer in the browser + an overlay spec, new styles need no flash.
- Transit: Wiener Linien departures; stations from their open data (`ui/stations.ts` -> `stations.json`).
  Auto size: the biggest type where every departure fits with its whole destination; the picked columns are a
  maximum. Notices are shown whole or not at all.
- Web UI: every action answers at once in the activity line (`note()` in `main.ts`) and follows the panel until
  the picture changed. An open, visible page keeps the frame live.

## Power and the things that go wrong
- Power saver (`config.power` "saver", default): nobody there -> Wi-Fi off, light sleep, sensor checked every
  250 ms, update every `config.idleMin` (60). Motion: "MOTION - WAKING UP", then live until 1 min after the
  last motion; button / web UI = 5 min. Full refresh on going asleep and on waking.
- Light, not deep sleep: the sensor's rest level can't wake a deep-sleeping chip.
- Stays live while a computer is on the USB, so the serial self-check works; `sleep` on serial forces it.
  Asleep, a rise of the battery voltage (`USB_STEP_MV`) counts as "plugged in" and wakes it.
- Motion sensor on KEY1 (GPIO2): the 10k pull-up beats the AM312's weak low, ~2.2 V at rest, ~3.2 V on motion,
  both digital HIGH. So the pin is read as a voltage, threshold `config.motionMv` (2700). A sensor stuck on
  "motion" for 15 min is ignored (`motionStuck`).
- Footer: `LIVE <why> <ip>` (why: MOTION / WEB / USB / BUTTON / DEBUG, `awakeWhy`), `ASLEEP hh:mm, next hh:mm`, `NO WI-FI - SETUP OPENS IN A MOMENT`, `NO INTERNET` (fetches failing
  for a minute), `LOW BATTERY, PLEASE CHARGE` (<= 15 %).
- Stops (`showStop()`): a full-screen message, then deep sleep with a look every 10 min, back by itself.
  Battery under `EMPTY_MV` (3350), chip at `TOO_HOT_C` (70; there is no sensor on the cell), cell above `OVER_MV`
  (4320). Each needs three readings in a row, a minute apart.
- No buttons in the picture frame (display, USB port, sensor): live without Wi-Fi for `NO_WIFI_MS` (30 s) = restart
  into the setup portal; it retries the saved Wi-Fi every 5 min, after `PORTAL_ROUNDS` (3) a "No Wi-Fi" stop with
  30 min of deep sleep between rounds. Never make a feature depend on a button.
- Debug app (`debug.cpp`): voltages and states on the panel, never sleeps. `/api/status` has `awake`, `sleptS`.
- Bare board only: button (KEY3, GPIO5): held 3 s = Wi-Fi setup, 10 s = factory reset (`factoryReset()`: Wi-Fi, config, maps).
  The footer answers while it is held. Held at boot = Wi-Fi setup too.
- Setup portal: AP `eink-frame-xxxx` with a random password, QR code on the panel. 20 s connect timeout and a
  restart as soon as the board is on the Wi-Fi. A portal nobody asked for (the saved Wi-Fi didn't answer:
  router off) retries the saved Wi-Fi every 5 min.
- Battery: ADC GPIO1 behind 1:2, enable GPIO6. No charge-status pin: charging = a computer on the USB, the
  voltage jumped up, or >= 4.18 V. The percentage only climbs while charging and only sinks on battery.
- Panel busy > 20 s: its controller gets reset, next refresh full.

## Hardware notes
- Pins from usetrmnl/trmnl-firmware `board_config.cpp` row `xiao_epaper_display`. EE04: KEY1 = GPIO2,
  KEY2 = GPIO3, KEY3 = GPIO5, active low with 10k pull-ups.
- bb_epaper is pinned to the TRMNL firmware's commit. Its constructor doesn't set the panel type: `setPanelType()`.
- `[env:c6]` (Seengreat ESP32-C6 E-Paper Driver Board) builds but is experimental: 4 MB flash, no PSRAM, the
  USB port dies in light sleep.

## Conventions
- English on the panel and in the code. Secrets never in git (`.env` is ignored).
- Hardware is never the ideal on paper: thresholds are named calibration knobs (`*_MV`, `*_C`, `partialFrames`),
  keep them that way.
- Smallest change that works; no new dependency for what a few lines do.

## Brand: "One bit"
- What the panel can do is what the brand may do: ink `#111`, paper `#fff`, one spot colour `#d63900` (it stands for the motion
  sensor: awake, attention). No grey tones: grey is a dither pattern. Inter in two weights. Pictograms are normal line icons, round ends, ink plus one spot of colour
  (pixel-art ones were tried and rejected); only the logo is pixels.
- Signature of every surface: bold title left, value right, thick rule below (like the departure board). Logo: frame with its sensor dot.
- One source, `brand/`: `brand.css` (website + control panel), `portal.css` (Wi-Fi dialog, on top of WiFiManager's styles),
  `build.ts` (pictograms, logo, generates `site/brand.css`, `site/icons/`, `firmware/src/portal.h`). Don't edit the generated files.
- `site/` is the website (English + `/de/`, no build, no JavaScript), deployed with `npx wrangler deploy`.
- Website and leaflet advertise Wiener Linien and ORF only, plus "it can become anything"; the flights app exists but isn't advertised.
- Website and README speak to somebody who has never seen the thing: short words, what it does for you first, then the buyer's guide
  (black block "Build your own", three things to buy, five steps), then help. The battery is part of the Seeed kit.
- `/flash/` (Web Serial, esptool-js) writes bootloader, partitions, boot_app0 and app only, never NVS or LittleFS: Wi-Fi and
  settings survive. The binaries in `site/flash/` are committed; `npm run flasher` refreshes them after a firmware change.
- Help always starts with: plug in USB-C and wait a minute. Never mention buttons.
