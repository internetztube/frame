# eink-frame

A hackable e-ink picture frame: Seeed TRMNL 7.5" (OG) DIY Kit (XIAO ESP32-S3 Plus on the EE04 board, UC8179
800x480 b/w), AM312 motion sensor, Li-ion cell, in a picture frame behind a passepartout. Runs standalone, no
server. The owner got it as a gift and wants to build their own apps on it: keep what's there working, keep it
robust, keep it simple.

## Layout
- `firmware/` — PlatformIO, C++. `main.cpp` Wi-Fi portal + app table + power saver + safety stops + serial,
  `display.cpp` panel, footer, battery, `web.cpp` UI/API, `flights.cpp` radar, `transit.cpp` departures (Wiener Linien, Linz AG, ÖBB) + the
  text helpers, `news.cpp` orf.at headlines (the shortest complete app: copy it), `local.cpp` waste collection (Türnitz),
  `weather.cpp`, `stib.cpp` (Brussels departures), `football.cpp`, `council.cpp` (EU meetings), `stocks.cpp` (quotes), `layout.cpp` the layout system.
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
- Lay the screen out with the layout system (`layout.cpp`, its head has the rules; `lay*()` in `frame.h`): one grid, a black bar
  (`layBar()`) as the head of every part, rules between rows, a grey band (`layEnd()`) below a part. The departure board is its
  reference; the waste app and the headlines are built from it. New apps too, or two apps on one screen stop looking like one.
- Draw inside `matInset(mx, my)` (the passepartout window) and use `epd._bbep.width/height`, never fixed 800x480:
  in portrait the buffer is 480x800.
- Bottom 32 px belong to `drawFooter()` (battery, status). Call it before `show()`. Above it leave `reserveH()` free (another app may sit there).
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
- Big tables go to the PSRAM: `static Match *matches;` and `matches = big<Match>(n)` in `<name>Start()` (`big<T>()` in `frame.h`, heap
  without PSRAM). ~27 kB of static tables left too little internal heap for TLS, which needs ~50 kB in one piece (free heap is
  ~86 kB normally): every fetch failed with "SSL - Memory allocation failed" (24.12.2026).
- Words on the panel: `L("today", "heute")` (`frame.h`) picks by `config.lang` ("de" = German, default English);
  `*L("", "d")` = is it German (decimal comma, day names).

## Self-check (always)
Flash, then look at the real panel content, not a preview. After every refresh the board dumps its framebuffer
over serial; `cd ui && npm run screen` decodes it into `ui/screen.png` (and reads any QR code). Read that image
before reporting something as done. `http://<board-ip>/` shows the live framebuffer too.
The board's address is in the footer and in `firmware/serial.log` (`wifi ok, ip=...`).
Check both orientations when you touch a layout (`PUT /api/config` with `{"rotation": 0}` / `270`,
`Content-Type: application/json`), and put the owner's setting back.

Serial commands: `app <id>`, `mat` (passepartout outline for gluing, stays until restart), `dump`, `panel` (timed full refresh), `sleep`, `portal`, `restart`,
`empty` / `hot` (the stop screens, back after 20 s), `nonet` (footer says NO INTERNET until a fetch works),
`scan` (the Wi-Fis the frame hears: channel, dBm, auth), `join <ssid>|<password>` (a join without the portal's form in between),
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
- Linz AG Linien in the same app: `linzag.at/static/XML_DM_REQUEST` (departures, one call per stop) and
  `XML_ADDINFO_REQUEST` (notices of the whole network), `outputFormat=rapidJSON`; priority "low" = `stoerunglang`, the rest
  `stoerungkurz`; lines in `info.linz`; stations: `ui/stations-linz.ts` -> `stations-linz.json`.
- ÖBB in the same app: `fahrplan.oebb.at/bin/stboard.exe/dn?L=vs_java3` (Scotty's station board, XML, no key, unofficial).
  `dirInput` = only trains that stop at one of `to`. One row per train with planned and live time, through coaches merged. Notices: `<HIMMessage>` on the trains shown, plus the nationwide RSS (`help.exe/dn?tpl=rss_WI_oebb`,
  170 kB, every 15 min) matched by station name. A cancelled train ("Ausfall") is a guess at the format, none seen yet.
  `stop.products` = another `productsFilter` ("0000001000000": regional buses only, for a bus stop like Traisen Rathaus; set with
  `PUT /api/config`, no editor yet); "Bus 690" keeps its number, "BusSV113" (replacement) becomes "Bus".
  Station search through the board (`/api/oebb`, they have no CORS). Not used: ÖBB-Infra's own monitor
  (`meine.oebb.at/abfahrtankunft`, a WebSocket): no data for Linz Hbf, months-old trains for some codes (16.12.2026).
- Departures layout (16.12.2026): up to 5 stations, each name white on a black bar, thin solid lines
  between rows, a dithered band (`BAND`) between the stations, everything to the panel's edge (under the passepartout), small header and footer with a full-width line.
  "Wien Hütteldorf → Linz Hbf" is shown as "Hütteldorf → Linz" (`sayName()`), every station can have an own name (`label`), arrows are drawn by
  `text()` (the fonts have none). Picked size and columns are maxima: smaller or fewer when names would be cut. Up to 5
  destinations per train station, each with its own bar and `trains` rows (0 = as many as fit), one call each.
  Those show "RJX 69" and the live time at the right edge (the planned one small and struck through before it, only if it differs; no live data: the planned one), sorted by live time; two connections side by side, a single last one over both halves (`pairs()`).
  Without a picked destination: one row per train with where it goes.
  A picked number of `trains` that fits one per line at Inter 14 or bigger: one per line, connections below one another (`pairPer`,
  20.12.2026: side by side was too small to read from afar). Needs `columns` 1 in portrait; "as many as fit" stays side by side.
- Two looks (`config.transit.look`, 17.12.2026): "board" (above) and "calm" (`renderCalm()`) for people with two or three
  stations: the line as a black sign, the destination, the next departure as a huge number (`Inter_Bold_40/60.h`, figures
  only, made with fontconvert from `brand/inter.woff2`), later ones small below. Too many rows for it: the last ones go.
- Third look "routes" (`renderRoutes()`, `fetchRoutes()`): a departure board of the home station with the change
  worked out. `config.transit.routes`: `[{name, from: {diva, name, line, dir}, ride, via: {diva, name, line, dir}, walk}]`,
  Vienna only, at most 3. `dir` = the API's direction "H"/"R", `ride` = minutes to the change, `walk` = minutes the
  change takes. Per route: the line and its next three departures (the first bigger), under each the minutes between
  arriving at the change and the first train of the other line one can reach (leaves >= ride + walk later); only just
  `walk`: white on black. Notices in a readable size in what is left. Asleep: intervals. The web UI explains it and
  lets one tune `ride` and `walk`; the routes themselves are set with `PUT /api/config` (no editor yet).
- Fourth look "clean" (`renderClean()`): the board as it first was. No bars or bands, the station's name small with a
  dotted line, air between the rows, auto size up to Inter 24 the fewer stations there are, notices whole in Inter 9
  (6 if they don't fit into half the height). Wiener Linien and Linz AG only.
- Local app (`local.cpp`, 20.12.2026): waste collection for one place of Türnitz (`config.local.place`, default "Freiland";
  `config.local.bio` false: no bin for Biomüll; both in the web UI, shown when the app is on the screen). No feed: the calendar pages of
  `tuernitz.gem2go.page` are searched for their markup (`between()`, `forPlace()` in `feeds.h`); other GEM2GO municipalities
  have the same markup, but their own category number and names. German on the panel, the owner asked for it.
  A block per kind (name big, its next dates below, figures tabular); too little height: two columns of small cells (`grid()`). Today / tomorrow on
  light grey (one pixel in four; white on black was too heavy), rules and bars to the panel's edge, thin lines 75 % grey. Names as people say them ("Rest", "Gelbe Tonne": all bins).
  Pictograms drawn in code (`icon()`): the same wheelie bin for all, told apart by its filling (Rest full, yellow grey, paper
  empty), a tree for the Christmas trees. Title as a black bar like a station of the departure board, so two apps on one screen match.
  Village news (Türnitz, Traisen) were in and went out again: not needed.
- Weather app (`weather.cpp`, 21.12.2026, for a second frame in Brussels: its owner bikes or walks to work): Open-Meteo, no key,
  one call. `config.weather` = `{lat, lon, name}`. The temperature huge (Inter 60 has figures only, the degree sign is drawn), a
  black sign BIKE / WALK (rain now or in the next half hour, or gusts over `GUST_KMH`: walk), the next change ("Rain from 08:45"),
  the sky in words, felt temperature and today's span, what to wear (`COLD_C`, rain jacket / umbrella, lights in the dark: the owner
  wanted to see "at a glance how to dress"), wind, a bar per hour for 12 hours (height = chance of rain, solid = it does rain), hour
  and temperature below. What doesn't fit the height is left out from the bottom.
  Brussels departures (`stib.cpp`): `config.stib` = `{name, points: [...]}`, the stop's point ids from
  `api-management-discovery-production.azure-api.net/api/datasets/stibmivb/static/StopDetails`, waiting times from `.../rt/WaitingTimes`
  (no key, `where=pointid in (...)`). One row per line and direction, two columns, minutes while live, clock times asleep; a long
  destination gets smaller type, then loses its last word.
  Headlines from an RSS feed instead of orf.at: `config.news.feed` (+ `config.news.name` for the bar); the titles are picked out of
  the stream (Politico's feeds are 300 kB), the first 12. Both set with `PUT /api/config`, no editor yet. Looked at and left out:
  Villo bikes (opendata.brussels.be, time stamps hours old).
- German panel (24.12.2026): `config.lang` "de", for the Brussels frame (its owner asked for German). Weather, STIB, headlines,
  football, EU meetings, quotes and the footer's trouble texts have both; the stop screens are English only.
- The apps of 24.12.2026 (football, council, stocks) and the new settings of news, STIB and the parts have no editor in the web
  UI: all set with `PUT /api/config`.
- Football (`football.cpp`): ESPN's site API (no key, unofficial), `site.api.espn.com/apis/site/v2/sports/soccer/<league>/scoreboard?dates=YYYYMM`
  = a month (350 kB), `YYYYMMDD` = a day. `config.football.leagues` (default all of `LEAGUES`: ita.1, ger.1, ita.2, the three
  European cups), `.teams` = only matches of these clubs (a part of the name as the panel shows it), `.nations` = ESPN team ids of
  national teams: they have no competition, so their own schedule (`.../soccer/all/teams/<id>/schedule`, `?fixture=true` = what comes).
  Without picked clubs the cups show only clubs seen in Serie A and the Bundesliga. A month per competition every `SCHED_MS` (3 h),
  the month before too until the 21st (the last results are there), the next one when fewer than 4 matches are ahead; the day every
  minute while a match runs. One download per tick. One list over all competitions by time (owner: "alle zusammenfassen in eine
  große Liste"): the day once at the left, kick-off, the competition as a small sign (SA, BL, CL ...), the match, the score right;
  a running match has its minute white on black. Only what runs, the next `.next` (5) and the last `.past` (5) (owner: "nur die
  letzten 5 und die kommenden 5"); `.always` = clubs whose next match and last result are in the list in any case. Rejected: one
  row per league in big type.
- EU meetings (`council.cpp`): consilium.europa.eu's RSS feeds, one per configuration (`/<lang>/rss/meetings.ashx?cat=euco`, 14 of
  them, 11 to 35 kB; the HTML calendar answers 403 to anything but a browser). The day is `<a10:updated>`, the last day of a
  meeting only in its link. `config.council.days` (3) = how far ahead; nothing then: the next ones. One feed per tick, all again every 6 h.
- Quotes (`stocks.cpp`): Yahoo Finance's chart endpoint (`query1.finance.yahoo.com/v8/finance/chart/<symbol>?range=3mo&interval=1d`,
  no key, unofficial, 429 without a User-Agent), every 15 min. `config.stocks` = `[{symbol, name}]` (at most 6, the symbol with Yahoo's
  exchange suffix). Per symbol: the change since the last close big, the three months as a line beside it, their change below.
  No price: the owner said the absolute price is irrelevant.
- Headlines, several sources: `config.news.sources` = up to 4 of "oe1", "standard", "orf" or a feed's URL, below one another, each
  with its own bar and its share of the height, Inter 9 (more of each), one fetch per tick. "oe1" = what Ö1's latest journal opened
  with (`audioapi.orf.at/oe1/api/json/4.0/broadcasts/<day>`, then that broadcast's items; the bar says which journal and when).
  `config.news.only` = only stories of these sections of a feed (`<dc:subject>` / `<category>`), used with `rss.orf.at/news.xml`:
  "Ausland", "Inland", "Wirtschaft" (the owner wanted orf.at without sport).
- STIB: `config.stib.only` = `[{line, to, say}]`: only these lines in these directions (`to` = a part of the destination), `say` =
  the name shown instead of the terminus (where the line takes the owner). Which line passes which stop: `.../static/StopsByLine`.
- Several apps on one screen (21.12.2026): `config.app` first, then `config.below` = `[{app, share, span}]` (up to 4 more, `PARTS` 5). They
  flow into rows of 2 columns (3 in landscape): `span` = columns (0 = all), `share` = % of the height of the row a part starts,
  the top row gets the rest (20 % at least). `config.manual` false (default): the frame arranges them itself (`layParts()` in
  `main.cpp`: headlines get a whole row, the others share one, heights by weight); the owner asked for "automatic first, sizes
  only under Advanced". `partBegin()` in `display.cpp`: each app draws at the top left of a screen as wide as its columns
  (`epd._bbep.width` is set to that), `matInset()` gives half a gap there, its picture is copied into place and one footer drawn
  at the end. An app only has to lay itself out from `matInset()` and the width, end `reserveH()` above the footer, start with
  `layBar()` at `my` (the departure board swaps its title line for that bar when `reserveH()` > 0, so the heads are level)
  and cope with ~200 px of width without cutting a word. The map gets a screen of its own in the size of its area (`partBegin(..., clip)`: width and height of `epd._bbep` set, no
  passepartout in it); the web UI renders the map for that size (`mapBox` in `main.ts`, `meta.w/h`) and sends a new one when the
  layout changes. A map of another size: "No map for this size yet". Showing the middle of the full-screen map was rejected
  ("100 % in its frame"). `PUT /api/bg` restarts the app itself. The map data is loaded for the shape of that area (`features()` keys on
  `W`x`H`; loaded for the tall panel, a wide area had no map left and right) and a zoom deeper, for the smaller roads (thin, dashed,
  dotted by class, in every style: `lesser()` in `flights.ts`). `config.flights.fill` (default on, "die Map gehört rahmenlos"): only the map, to the
  edges of its area. The style draws on a sheet bigger by its margins, which are cut off, its frame lines are left out (`frameless`
  in `styles.ts`); the meta says margin 0, caption none and a radius scaled to the visible height. Not for the home card; every app once (their state is
  static). The debug app ignores `reserveH()` and isn't offered. Tried and replaced: a waste strip inside the other apps, a fixed
  second app (`app2`), rows only.
- Parts, 24.12.2026: `hours: [from, to]` in a `config.below` entry = only at these hours (`[15, 2]` goes over midnight; `inHours()`,
  no clock yet: on). The screen is laid out again when the hour of a part comes or goes (`hoursMask()` in `loop()`).
  `under: true` (with `config.manual`): no cell of its own, the lower `share` % of the cell before it, and it moves up to where the
  part above ended (`layUsed` set by `layEnd()`, `partAfter` read by `partBegin()`). Weather and quotes draw their band at the
  bottom of their cell when another row follows (`reserveH()` > 0), so neighbours end level (owner: the weather must end exactly
  with the quotes). `layParts()`: football gets a whole row like the headlines and the map; weight 3 for departures, map, football
  and headlines, 2 for the rest.
- Brussels frame in landscape (25./26.12.2026, branch `brussels-dashboard`, a one-off for its owner: not for `main` as it is). All set
  with `PUT /api/config`, no editor. `config.belowWide` / `spanWide` = the parts in landscape. The weather card is L-shaped around the
  departures (`partStepW/partStepY`), cards hand width to their neighbour (`partShrink()`, `partTrim()`, `partSplit`): both only right
  from the second drawing pass after a restart. Portrait unchecked since, probably broken: keep `rotation` 0 on that frame.
  New: `standings.cpp` (app "table": Serie A / Bundesliga in turn, top 4 and the foot, live table while matches run),
  `stocks[].cost/also/price`, `stocksSplit`, `stocksNarrow`, `news.max/min/quota` (so many per section, a missing section from
  orf.at's front page), `weather.foot` (holiday and summit in the footer), `weather.testT/test/test2/dry` (values to look at on the
  panel), `stib.only[].point` (a line at a platform = a direction, whatever terminus it runs to that day; an entry without `line` only renames).
- `heap_caps_malloc_extmem_enable(512)` in `setup()` (26.12.2026): saving the settings left the internal heap in 30 kB pieces and every
  TLS connection failed after it. `/api/status` has `heapMax` (biggest free block).
- Web UI, top of the page: the frame as it hangs (the picture cropped to the passepartout's window, the areas on top). Tap an
  area: the card below says what it shows, that app's settings follow (the others are hidden). "Move up" / "Move down" and the orange handle move an
  area to another one's place, the others move on (swapping was "not good": ORF couldn't just go to the top; pointer events, also by touch; arrow keys). `flow()` / `arrange()` in `main.ts` mirror `layParts()`.
- A settings save restarts the apps: they must not fetch again without need (news, waste keep their data), the frame is deaf
  meanwhile and a page that repeats its request made it restart forever. The same settings again restart nothing (`web.cpp`).
- Headlines: orf.at's front page HTML, top stories first, then the ticker (the RSS was "too imprecise"); Inter 14, smaller when a
  word doesn't fit a column.
- A delay must always show: planned time struck through before the live one; no room for that: "+6" before it; not even that:
  the time white on black. Checked with a faked delay (none at night), take it out again before the last flash.
- Every app (re)start is a full refresh, also for new settings of the same app (another layout left ghosts).
- Battery on the cable: the charger switches off at 4.2 V and the cell relaxes to ~4.13 V, which read 81 % for good
  (charging lift subtracted). Now: reached `FULL_MV`, or on the cable above `DONE_MV` and not climbing for 10 min = 100.
- Footer (`drawFooter()`, all apps but the map): line over the whole width, battery left, address in the middle, state right.
- Notices: per operator (`info.from`), per line, `info.brief` = one line each; "ÖBB: " / "Linz AG: " in front, Vienna
  without. They get shorter (text, short version, headline, one line) before any is left out.
- The station's number says whose it is: 602xxxxx Vienna, 605xxxxx Linz, anything else ÖBB. Parsers without Arduino in `feeds.h`,
  checked by `firmware/feeds_test.cpp`. Departures come first: notices get their short version, then give way.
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
- A refused join restarts the frame (`wm.setBreakAfterConfig(true)`, 24.12.2026): `WiFi.status()` stayed WL_CONNECT_FAILED after one
  refusal and WiFiManager then failed every further try of that portal within a second, whatever the password.
- Why a Wi-Fi said no is on serial only: "wifi: lost, reason ..." (15 / 204 = wrong password, 201 = not found, 202 = AUTH_FAIL).
  Lesson: 202 within a second for a right and a wrong password alike = the router refuses before the handshake (it was a MAC
  allow list). `scan` and `join` on serial tell the frame's side from the router's.
- Known gap: in the "No Wi-Fi" stop the frame ignores the USB for up to 30 min (deep sleep, woken by the timer only).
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
- English on the panel (German with `config.lang` "de") and in the code. Secrets never in git (`.env` is ignored).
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
