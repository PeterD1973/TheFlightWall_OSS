# TheFlightWall 

TheFlightWall is an LED wall which shows live information of flights going by your window.

![Main Image](images/British.jpg)

This fork is based on an excellent enhancement / rewrite of the original open source code
by biohead, which allowed the use of a HUB75 screen and a local ADSB receiver as the primary
source of aircraft and position data, to save on expensive web API calls.

This fork contains the following enhancements:

1) A much expanded and cleaned up list of airlines for creation of logos
2) Addition of a minimum altitude filter, configurable at runtime, to filter ac on the ground
3) Additional logging to track API call consumption
4) A nicer default aircraft logo for instances when the airline lookup doesn't find a match
5) More nuanced combination of ADSB and HexDB data to still display flights when full route
   information cannot be found.
6) A more readable alternative view showing full airport names.
7) A radar view plotting every aircraft in range on a plan-position scope.
8) [adsbdb.com](https://www.adsbdb.com) as the primary free enrichment source, with hexdb.io
   filling whatever it lacks (see *Flight enrichment sources* below).
9) [adsb.lol](https://adsb.lol) as the default, keyless alternative to OpenSky for aircraft positions,
   selectable on the web page (see *Position sources* below), and aircraft on the ground are
   never shown.
10) Airline and aircraft-type names come from two small offline tables, so the firmware no longer
    depends on the FlightWall CDN (see *Airline and aircraft names* below).

The original project has an official product available:

**Don't feel like building one? Check out the offical product: [theflightwall.com](https://theflightwall.com)**

Biohead's original readme content follows below...

## Hardware and Firmware

- Screen: Designed for a P2 128x64 HUB75 display ([Aliexpress P2 example](https://www.aliexpress.com/item/1005001958308355.html)- P2.5 and P3 sizes also available)
- ESP32: [ESP32-Trinity](https://esp32trinity.com/), a plugin module for HUB75 screens

The ESP-Trinity is a well packaged module which plugs into a HUB75 screen and can also power the screen when used with a suitable USB-C power supply. 
You can also use a standard ESP32 module and wire it accordingly.

Firmware built with PlatformIO / Arduino framework, targeting the `wemos_d1_mini32` board profile (any ESP32 dev board works).


## Data and Software

### Data API Keys

The data for this project consists of two main data sources:
1. Core public [ADS-B](https://en.wikipedia.org/wiki/Automatic_Dependent_Surveillance%E2%80%93Broadcast) data for flight positions and callsigns - from your own tar1090 receiver if you have one, otherwise [OpenSky](https://opensky-network.org) or [adsb.lol](https://adsb.lol) 
2. Flight information lookup - aircraft, airline, and route (origin/destination airport). This is typically the hardest / most expensive information to find. Using [adsbdb.com](https://www.adsbdb.com) (FREE, primary), [hexdb.io](https://hexdb.io) (FREE, fills the gaps adsbdb leaves) and [FlightAware AeroAPI](https://flightaware.com/aeroapi) (PAID, last resort). adsbdb and hexdb.io need no API key.

### Position sources

Where the aircraft positions come from, in order:

1. **Your own tar1090 / readsb receiver**, if its host is set on the config page. Fastest, and the only source that carries the aircraft database's military flag.
2. **An internet source**, chosen by *Internet position source* on the config page, which takes effect on the next fetch with no restart:
   - **adsb.lol** (the default) — a community aggregator with an open API; no account or key needed (500 requests/day per IP). An optional key, from [adsb.lol/mmb](https://www.adsb.lol/mmb), raises that limit: put it in `ADSBLOL_API_KEY` in `config/APIConfiguration.h` or type it into *adsb.lol API key* on the config page, and it is sent as the `x-api-key` header on every adsb.lol position request. Blank means anonymous requests. A key adsb.lol refuses (HTTP 401) is logged and not sent again, so a typo falls back to anonymous rather than losing the feed; entering a different key tries again. As with the other keys, a value saved from the config page takes precedence over the header, and emptying the box on the page removes the key.
   - **OpenSky** — needs a client id and secret.
   - **Flightradar24** — opt-in, unofficial, and never a fallback: see *Flightradar24 (opt-in)* below.

   The one you choose is tried first and the other is the fallback if it fails, except that OpenSky is never tried without credentials (it cannot work), so with adsb.lol chosen and no OpenSky credentials there is no fallback. The log says what is in use and what backs it up. With Flightradar24 chosen, adsb.lol is the fallback. A setting saved by an earlier build keeps its meaning, except that "automatic" is gone and now means adsb.lol.

adsb.lol's name resolves to four servers in rotation, and one of them has been seen not answering at all, so roughly one lookup in four would land on it. A failed connect is therefore retried up to twice with a fresh DNS lookup, and the log shows each retry (`connect to api.adsb.lol failed — fresh DNS lookup, retry 1/2`). The bad server accepts the connection and then never answers the TLS hello, so the handshake is cut off after 8 s for this feed (the default is 15 s). A bad draw costs about 8 s before the retry succeeds, and three in a row about 24 s. If the retries are exhausted the fetch counts as one failure.

adsb.lol returns each aircraft's registration and type along with its position, as tar1090 does, so for those flights the enrichment step skips the matching lookups (see below). Its rows have no military flag, so with adsb.lol or OpenSky military detection relies on the address and callsign tables described under *Military and GA traffic*.

#### Flightradar24 (opt-in)

Flightradar24's live map is fed by an internal JSON endpoint (`feed.js`). One bounding-box request returns every aircraft's position **and** its route (as IATA codes), flight number, type, registration and operator, so a flight needs no adsbdb / hexdb lookup for any of it. That makes it the richest source here, and the only one that knows a flight's schedule.

**It is not an API, and using it breaches Flightradar24's Terms of Service**, which allow personal, non-commercial use of their service through their own site and apps. So:

- It is **off by default** and runs only if you pick *Flightradar24* under *Internet position source*. It is never used as a fallback for another source. The config page says what it is.
- The endpoint refuses (HTTP 403) any request that does not look like their own web page's, so the firmware sends a browser's `User-Agent` and an `Origin` / `Referer` of flightradar24.com. That is imitating a browser, and is part of why it is opt-in. Do not use it commercially; use it at your own risk.
- It is undocumented and changes without notice. A reply that is not the expected JSON object, or whose rows cannot be read, counts as a failure and the wall falls back to adsb.lol. Expect to patch `utils/Fr24Feed.h` when it moves.
- It rate-limits and bans. After a 401, 403 or 429 it is left alone for 15 minutes, then 30, 60 and up to 2 hours for repeat refusals, resetting on the first success (`utils/SourceBackoff.h`); repeated transport failures also trip the usual one-minute circuit breaker. Keep the fetch interval at its 30 s default or longer and the radius modest. The request asks only for aircraft seen in the last 90 s at their reported (not estimated) position, and not parked ones.

An inline route is a claim from the flight's schedule, not a fact, so it is checked like any other: the IATA codes are turned into ICAO through the airport-code table (see *Airport IATA codes*) and the aircraft's position must be near the line between the two airports (`core/InlineRoute.h`, using the same test as adsbdb and hexdb routes). A route that fits is used and saves the lookups; one that is far off, or the same airport twice, is dropped and the normal lookups run. An airport the tables do not know leaves the route unchecked rather than rejected, and it is shown by its IATA code. The reply carries no military flag, so military detection relies on the address and callsign tables, as with OpenSky.

The reply is not parsed whole: the board has no PSRAM and the feed is an object with dynamic keys that cannot be filtered, so the body is read as it arrives, each aircraft's array is cut out of the stream and one row at a time is parsed (`utils/Fr24Feed.h`). Nothing larger than a row is ever held.

**Aircraft on the ground are never shown**, on the cards or the radar, whatever the minimum-altitude setting. readsb-format feeds (tar1090 and adsb.lol) report such an aircraft's altitude as the string `"ground"`, which reads as a number as 0 ft; each source now recognises it, and `FlightDataFetcher` drops anything marked on the ground as a final check for every source.

### Flight enrichment sources

Each airline flight is looked up once and the answer cached (30 minutes by default). The lookups run in this order, and each only fills what the one before it left empty:

1. **adsbdb.com** — route (origin and destination, ICAO and IATA codes), airline, and the aircraft's registration, type and operator. No key.
2. **hexdb.io** — asked *per field* for the aircraft, only for what adsbdb did not return. In a sample of live airline traffic adsbdb had the route for about 83% of flights (hexdb 63%) but the aircraft record for only 75% (hexdb 92%), so expect the aircraft fallback to fire for roughly one new flight in six. The route is different: hexdb is asked for it on every new flight, so the two can be compared.

**Which route is believed.** adsbdb and hexdb both store one route per callsign, so a callsign flown on a different sector last week shows last week's route today (an adsbdb entry for `LOG28CG` said Manchester to Newquay when the flight was Isle of Man to Manchester; `DAL229` showed Cincinnati for Detroit). On 262 live flights the two sources agreed on 59%, and where they disagreed adsbdb's route did not fit the aircraft's position about ten times as often as hexdb's. So the firmware checks each route against where the aircraft is (`firmware/core/RoutePlausibility.h`): a route fits if the aircraft is near the line between its airports and not flying away from the destination (the heading half of that is ignored within 50 km of either airport, where aircraft are in the circuit, a departure turn or a hold and can point anywhere). A route both sources give is used; where they differ, the one that fits wins, and hexdb's if both fit; hexdb's multi-leg rotations (`EGKK-EHAM-EGKK`) are searched for the leg the aircraft is on. A route that fits neither is dropped and the flight shows `No route`. The check needs the airport positions in `airports.bin` and costs one more request per new flight; an airport that is not in the table leaves its route unchecked, as before. Set `kCrossCheckRoutes` to `false` in `AdsbdbFetcher.h` to go back to hexdb only when adsbdb has no route.
3. **FlightAware AeroAPI** — only when neither has a route, and only if a key is set.

OpenSky is a position source only, not a route source. Its flights endpoint is updated by a nightly batch and only knows flights from the previous day or earlier, so for an aircraft in the air it returns yesterday's leg, usually with no arrival airport, and it was almost never useful. It used to be a last-resort route source, and an option to put it first; both are gone, and a saved *Prioritise OpenSky* setting is ignored.

Keys and credentials (OpenSky, AeroAPI, adsb.lol) start from `config/APIConfiguration.h` and can be changed on the config page. A saved value replaces the header's, and a saved key shows as dots: leave it alone to keep it, or empty the box and save to remove it. A removed key stays removed; it does not fall back to the header.

What reaches the display is unchanged by the choice of position source: the same fields, in the same formats and units, with the flight shown by its callsign as before.

If the position feed already supplied an aircraft's registration **and** type (tar1090 and adsb.lol usually do), the aircraft lookup is skipped for that flight and the feed's values are used; if it supplied only one, the lookup still runs for the other. The airframe's registered operator is then not fetched, so the airline comes from the route lookup or the callsign prefix instead. Each lookup logs which source supplied the route and the aircraft (`[route:adsbdb aircraft:hexdb]`, or `aircraft:feed`), and when hexdb was used, the running fallback counts since boot, so you can see the real rate on your own wall. A source that fails three times in a row is paused for a minute; an "unknown flight" answer (HTTP 404) is not a failure and does not count towards that.

### Setting up OpenSky
1. Register for an [OpenSky](https://opensky-network.org/) account
2. Go to your [account page](https://opensky-network.org/my-opensky/account)
3. Create a new API client and copy the `client_id` and `client_secret` to the [APIConfiguration.h](firmware/config/APIConfiguration.h) file


### Setting up AeroAPI
1. Go to the [FlightAware AeroAPI]([https://flightaware.com/aeroapi](https://flightaware.com/aeroapi)) page and create a personal account
2. From the dashboard, open **API Keys**, click **Create API Key** and follow the steps
3. Copy the generated key and add it to [APIConfiguration.h](firmware/config/APIConfiguration.h)


## Software Setup

### Set your WiFi

On first boot, the ESP32 will broadcast an AP and you can configure it from there.
Alternatively, enter your WiFi credentials into `WIFI_SSID` and `WIFI_PASSWORD` in [WiFiConfiguration.h](firmware/config/WiFiConfiguration.h)

### Set your location

On first boot, the ESP32 will broadcast an AP and you can configure it from there.
Alternatively, set your location to track flights by updating the following values in [UserConfiguration.h](firmware/config/UserConfiguration.h):

- `CENTER_LAT`: Latitude of the center point to track (e.g., your home or city)
- `CENTER_LON`: Longitude of the center point
- `RADIUS_KM`: Search radius in kilometers for flights to include

### Logo Creation

Logos are stored on the ESP32's own flash (LittleFS) as pre-dithered 32 × 32 px RGB565 bitmaps, one file per airline ICAO code. Flights without a matching logo fall back to a generic aircraft icon. See `firmware/adapters/LocalLogoStore` for the file format.

A python script is provided in `tools/build_logos_local.py`.

It requires a source of airline logos - I recommend [Jxck-S's](https://github.com/Jxck-S/airline-logos) repository - specifically the FlightAware logos.

### Airport names

Human-readable airport names (e.g. `EGLL` → "London Heathrow") come from a lookup table stored alongside the logos in LittleFS, at `firmware/data/airports.bin`. It covers the 3,973 scheduled-service airports plus a short hand-kept list (`tools/data/airport_extras.csv`) of places charters, cargo and business jets use without scheduled service, such as Blackpool and Farnborough, and is binary searched on-device — no network calls, and it works offline. Each record also carries the airport's position (to about 1 km), which is used to check routes (see *Which route is believed* below). See `firmware/adapters/AirportNameStore` for the file format. After updating, run `uploadfs`: the table's format changed (version 2), and an old file is ignored with a log message rather than misread.

The table is checked in, so you only need to regenerate it to pick up new airports:

```bash
python tools/gen_airport_names.py
```

Names are shortened at generation time to fit a 20-character display line: uninformative words ("International", "Airport") are stripped, non-ASCII characters are folded (the panel font only has glyphs 32–127), and anything still too long falls back to the municipality — so `KATL` shows "Atlanta" rather than a truncated "Hartsfield Jackson". Use `--dump` to review the whole table as text.

The table lives in the filesystem rather than the firmware binary deliberately: at ~93 KB it would crowd out the app partition, and keeping static data out of the binary leaves room for over-the-air updates later, where both app slots must hold the firmware — so every byte in the binary is spent twice. See [Flash layout](#flash-layout) for the partition sizes.

### Airport IATA codes

Airport codes come in two forms and the firmware has to translate both ways. The display prefers the shorter IATA codes (`LHR`), while the airport tables are keyed by ICAO (`EGLL`). Flightradar24, the optional position source, returns IATA codes only, while the airport name and position tables above are keyed by ICAO.

One LittleFS table serves both, at `firmware/data/iata.bin` — about 8,000 airports, ~70 KB — read by `firmware/adapters/IataCodeStore`. The records are sorted by ICAO and binary searched in place, as the airport names are. Appended after them is an index of 2-byte record numbers sorted by IATA, so the reverse lookup binary searches the index and reads each probe's record, rather than costing a second copy of the table (16 KB instead of ~55 KB). `FlightDataFetcher` uses the IATA-to-ICAO direction for a Flightradar24 route; the ICAO-to-IATA direction served the OpenSky route lookup and has no caller in the firmware now. A miss either way just leaves the code you already had on display. The format is documented in `firmware/core/IataTable.h`, which is Arduino-free and tested on the host in `test/test_iatatable`.

It is checked in, and regenerated the same way as the others:

```bash
python tools/gen_icao_iata.py
```

The table's format changed (version 2). A version 1 file left on a device still loads, for ICAO to IATA only, and the log says the index is missing; run `uploadfs` to pick up the new one. If the source data ever gives one IATA code to two airports, the generator indexes the one with scheduled service (then the lower ICAO code), prints a warning, and keeps the other airport's record so its own ICAO-to-IATA lookup still works.

### Airline and aircraft names

The airline name and the aircraft type name on the panel and the web page come from two more LittleFS tables, so they need no network and no third-party service:

| Table | Source of truth | Generator | Holds |
|---|---|---|---|
| `firmware/data/airlines.bin` | `tools/data/airline_names.csv` | `tools/gen_airline_names.py` | ICAO airline code to a short name of up to 15 characters, the text column beside a logo |
| `firmware/data/aircraft.bin` | `tools/data/aircraft_names.csv` | `tools/gen_aircraft_names.py` | ICAO type code to a short name ("A320neo") and a full name ("Airbus A320neo") |

The CSVs are edited by hand and the tables are checked in. After changing a name:

```bash
python tools/gen_airline_names.py      # or gen_aircraft_names.py
pio run --target uploadfs
```

The airline table has a row for every airline that has a logo, because the name has to agree with the logo beside it. These names are curated, not copied: adsbdb still lists some codes under airlines that no longer use them (`ROU` is Air Canada Rouge, `RYS` is Buzz, `TGW` is Scoot), and its names are legal names that rarely fit ("Scandinavian Airlines System"). The curated name wins when there is one; an airline that is not in the table keeps the name its route lookup returned. To add a logo, put its `.bin` in `firmware/data/logos`, run `python tools/seed_name_tables.py airlines` to append a proposed row (it never changes a row you have already edited), fix the name, and regenerate. The generators warn about a logo with no name, a name over 15 characters, or anything the panel font cannot draw, and a host test fails if a logo has no name.

The aircraft table covers airliners, general aviation (Cessna, Piper, Beechcraft, Cirrus, Diamond, Mooney and the homebuilts), helicopters, gliders and balloons, and the common military types: 564 types, which between them account for about 92% of the world's registered aircraft, including all of the 300 most numerous types. The same names are used for general-aviation and military flights as for airliners, so a Robinson R44 shows as "Robinson R44" rather than "R44". Each type is looked up in the table once and remembered in RAM, so an aircraft in view does not cost a flash read every cycle. A type that is not in the table is shown by its ICAO code, and `tools/seed_name_tables.py aircraft` proposes rows for types it does not know yet.

The aircraft table was seeded from [OpenFlights](https://openflights.org/data.php) `planes.dat` (mostly airliners) and then extended by hand with about 320 general-aviation, helicopter and military types. OpenFlights data is made available under the Open Database Licence with its contents under the Database Contents Licence. `tools/data/aircraft_names.csv` and `aircraft.bin` are derived databases: they credit OpenFlights and are shared under the same licence (see [NOTICE](NOTICE)). The airline names are the maintainers' own work.

The logos and all the lookup tables are uploaded to the device together:

```bash
pio run --target uploadfs
```

## Flash layout

The ESP32's 4 MB is divided by [firmware/partitions.csv](firmware/partitions.csv) rather than the stock Arduino table, which sized the filesystem at 1.4 MB to hold ~850 KB of data while the app slots ran out at 1.25 MB:

| Partition | Size | Holds |
|---|---|---|
| `app0`, `app1` | 1,507,328 bytes each | The firmware, twice over, so OTA stays possible |
| `spiffs` | 1,048,576 bytes | LittleFS: airline logos, `airports.bin`, `iata.bin` |
| `nvs` | 20,480 bytes | Saved config and WiFi credentials |

Changing the partition table moves the filesystem, so a device flashed with an older layout needs its filesystem re-uploaded (`pio run --target uploadfs`) after the firmware. `nvs` keeps its offset, so saved settings and WiFi credentials survive the change.

## Architecture

```
main.cpp
  ├─ FallbackStateVectorFetcher   primary: Tar1090Fetcher  →  fallback: OpenSkyFetcher
  ├─ FlightDataFetcher            enriches state vectors with route, airline and aircraft data
  ├─ NeoMatrixDisplay             renders flight cards on the HUB75 panel
  └─ WebConfig                    HTTP config + serial-log UI served on port 80
```

### Data flow (each fetch cycle)

1. `FallbackStateVectorFetcher` fetches nearby aircraft positions — local ADS-B first, then the internet source chosen in the config (adsb.lol, OpenSky or, opt-in, Flightradar24).
2. `FlightDataFetcher` enriches each callsign: adsbdb (then hexdb.io, AeroAPI) for route/airline/aircraft, `AircraftTypeStore` and `AirlineNameStore` for aircraft type and airline names, `AirportNameStore` for airport names, `LocalLogoStore` for the airline logo bitmap.  Results are cached in RAM (default 30 min) to minimise API calls.
3. `NeoMatrixDisplay` cycles through the enriched `FlightInfo` list, rendering one card per `display_cycle_seconds`.

---

### Config files

| File | Purpose |
|---|---|
| `config/UserConfiguration.h` | Location, radius, display defaults |
| `config/APIConfiguration.h` | API credentials and endpoints (OpenSky, AeroAPI, adsb.lol key, tar1090 host) |
| `config/TimingConfiguration.h` | Fetch intervals, timeouts, cache TTLs |
| `config/HardwareConfiguration.h` | Panel resolution and tile layout |
| `config/WiFiConfiguration.h` | Compile-time WiFi credentials (optional — captive portal available) |
| `config/RuntimeConfig.h/.cpp` | Mutable copy of all settings, backed by NVS (Preferences). All runtime changes go here. |

All settings in the header files serve as **compile-time defaults**. On first boot `loadConfig()` writes them to NVS. After that the web UI can override any value and `saveConfig()` persists it — no reflash needed.

### Key components

### Adapters (data in)
- **`Tar1090Fetcher`** — HTTP GET `/tar1090/data/aircraft.json` from a local ADS-B receiver; parses position, registration (`r`), and aircraft type (`t`). Returns `false` when the host is not configured, triggering fallback.
- **`OpenSkyFetcher`** — OAuth2 token fetch + `states/all` query filtered to a bounding box; parses the state vector array.
- **`AdsbLolFetcher`** — adsb.lol `/v2/lat/{lat}/lon/{lon}/dist/{nm}`; streams the reply through a field filter (a busy reply is tens of KB), converts to the SI units `StateVector` uses, and carries registration and type from the feed. Derived from [chaim354/TheFlightWall_OSS](https://github.com/chaim354/TheFlightWall_OSS).
- **`MetarFetcher`** — aviationweather.gov METAR for the nearest airport (a bounding-box search, then just that station), run only while no flight is visible. Reading, station choice and formatting live in `utils/MetarFeed.h`, which has host tests.
- **`FlightRadar24Fetcher`** — Opt-in, unofficial Flightradar24 `feed.js` source (see *Flightradar24 (opt-in)*). Streams the reply through `Fr24::RowScanner` one aircraft at a time, converts to SI, and carries each flight's inline route, flight number, type, registration and operator in the `StateVector`. Backs off after a refusal. Derived from [chaim354/TheFlightWall_OSS](https://github.com/chaim354/TheFlightWall_OSS).
- **`InternetStateFetcher`** — Picks adsb.lol, OpenSky or Flightradar24 each fetch from the *Internet position source* setting, and falls back (adsb.lol for Flightradar24; never Flightradar24 for anything else) when the other can work.
- **`FallbackStateVectorFetcher`** — Wraps primary + secondary fetcher; tracks which source was used last cycle so `main.cpp` can apply the appropriate fetch interval.
- **`AdsbdbFetcher`** — Primary enrichment. adsbdb.com `/v0/callsign/{callsign}` for route and airline, `/v0/aircraft/{icao24}` for registration, type and operator; calls `HexDbFetcher` for any field it did not get. Derived from [chaim354/TheFlightWall_OSS](https://github.com/chaim354/TheFlightWall_OSS).
- **`HexDbFetcher`** — hexdb.io aircraft and route lookups, with a bounded airport ICAO→IATA cache. The fallback behind `AdsbdbFetcher`.
- **`AeroAPIFetcher`** — HTTPS GET `/flights/{ident}`; returns route, operator codes, aircraft type, and registration.
- **`NameTableStore`** — The device side of the name tables (`core/NameTable.h` holds the Arduino-free format and binary search). Validates `airlines.bin` / `aircraft.bin` once at startup and resolves a key with ~log2(count) seeks. A missing table just means lookups miss.
- **`AirlineNameStore`** — ICAO airline code to a curated short name ("BAW" to "British Airways"), from `/airlines.bin`. Takes precedence over the name adsbdb returns.
- **`AircraftTypeStore`** — ICAO aircraft type to a short and a full name ("A20N" to "A320neo" / "Airbus A320neo"), from `/aircraft.bin`.
- **`LocalLogoStore`** — Loads pre-dithered 32×32 RGB565 bitmaps from LittleFS. One `.bin` file per airline ICAO code. No network call.
- **`AirportNameStore`** — Binary searches `/airports.bin` in LittleFS for an ICAO airport code's display name. No network call.
- **`IataCodeStore`** — Binary searches `/iata.bin` in LittleFS to turn an ICAO airport code into its IATA code or an IATA code into its ICAO code (through the table's IATA index; the second direction is the one in use, for Flightradar24 routes). No network call.

### Core
- **`FlightDataFetcher`** — Orchestrates the full enrichment pipeline. Manages the in-RAM cache, applies live telemetry from the current state vector (altitude, speed, heading, vertical rate, distance, bearing), and fills registration/type from the local ADS-B source when AeroAPI doesn't provide them.

### Display
- **`NeoMatrixDisplay`** — HUB75 matrix via `ESP32-HUB75-MatrixPanel-I2S-DMA`. Renders a 128×64 flight card with a 32×32 logo column on the left and five text lines on the right. On data refresh, only the two telemetry lines (altitude/speed and heading/vspeed/distance) are repainted in-place — the logo and route block are only cleared on a natural cycle advance, eliminating visible flicker.

### Utils
- **`WebConfig`** — Single-file HTTP server (no external web framework). Serves the config/log UI, handles `GET /api/config` and `POST /api/config`, streams the serial log via `GET /api/log`.
- **`WifiProvisioner`** — Captive-portal AP for first-boot WiFi setup. Saves credentials to NVS.
- **`HttpJson`** — One shared HTTPS+JSON client for adsb.lol, Flightradar24, adsbdb and hexdb.io, so only one TLS session (about 40 KB of mbedTLS buffers) is ever live on this path. Streams the response into ArduinoJson through a field filter, or hands it to a callback as it arrives (`getStreamed`, for Flightradar24), can send extra request headers, bounds the TLS handshake at 15 s, and is closed at the end of each fetch pass. Derived from the same upstream project.
- **`CircuitBreaker`** — Pauses a source for a minute after three consecutive failures.
- **`TelnetLogger`** — `Log.print/printf` wrapper; output appears on the serial monitor and in the web UI log pane simultaneously.

---

## Web UI ##

The Web Interface allows a variety of options to be set, shows an approximation of what is currently on display and prints a serial output.

![WebUI](images/WebUI.png)

### Options: ###
 - Local ADSB: set this to your tar1090 server
 - Location: Set your Lat/Lon
 - Search Radius
 - Minimum altitude: ignores a/c below this value in feet; set to zero if no filter required
 - Brightness
 - Card layout: Detailed (airport codes, ICAO type, registration), Readable (airline, aircraft and airport names), or Radar (see below)
 - Screen Orientation: Setting this calibrates the aircraft direction arrow, and sets which compass direction is "up" on the radar
 - Text Colour
 - Nearest Flight Only: Setting this will show only the nearest flight instead of cycling those within range
 - Show Military Aircraft / Show GA / Private Aircraft: Both off by default. They control which non-airline traffic the cards and the radar detail column describe; the radar scope always plots everything. Aircraft with a known owner are always described, whatever these say. See below.
 - Show Border
 - Flight Number with Logo: If a logo is available, the airline name is replaced by the flight number
 - Show Aircraft Type
 - Show Aircraft Registration
 - Swap Order: Show Registration above Type
 - Flip display 180° 
 - Panel Colour Order: leave on RGB unless colours come out wrong. HUB75 panels do not all wire their red, green and blue data lines in the same order, and a mismatch leaves white text looking correct (R=G=B is unaffected by any swap) while turning every other colour into something else — a BGR panel renders blue as orange, and an RBG panel turns red logos green. If RGB is wrong, try **RBG** first: that is the ordering that has turned up in practice on a replacement P2 panel. The quickest way to identify a panel is a flight with no logo — the fallback aircraft icon is drawn blue, so whatever colour it actually comes out tells you how the panel is wired.
 - Enable Night Dimming: When brightness set to 0, no API calls are made
 - Show airport weather: on (default) shows the METAR when there are no flights; off shows the local time
 - Time zone: sets local time for the clock, night mode and log timestamps, daylight saving included
 - Fetch Interval Local: Tar1090 updates can update the current flight details (Speed, heading etc)
 - Fetch Interval online services: how often to poll OpenSky, adsb.lol or Flightradar24 when there is no local receiver
 - Display Cycle: How long to show a flight on screen (when showing all in range)
 - Cache timeouts
 - API keys

### Radar view ###

The radar view replaces the flight card with a plan-position scope: every aircraft in range is plotted at once, by bearing and distance, in the left half of the panel, with the selected aircraft's details in the right-hand column.

- **Up is whatever Screen Orientation says the panel faces**, not north. This matches the direction arrow in the other views, so a blip's position on the panel is where the aircraft actually is as you look at the wall. Set Screen Orientation to `N` if you would rather read it as a conventional north-up chart.
- **The outer ring is your search radius**, with rings at one third and two thirds of it.
- **Each aircraft carries a leader line** showing its direction of travel. Leaders are a fixed length rather than scaled by speed — at a 29px radius a speed-scaled leader would vary over about three pixels and read as noise. A leader may overshoot the outer ring slightly, which is what a track leaving the scope looks like.
- **The scope is green**, independent of the Text Colour setting, with the rings at a third of that brightness. Aircraft are coloured by category — **green** for airline, **red** for military, **amber** for GA, **magenta** for private (any aircraft whose owner is known) — and the aircraft described in the detail column is **white**, whatever its category, so it is always the one to find.
- **The scope plots everything; the detail column follows the filter.** Military and GA aircraft appear on the scope even when the settings above are off, but are only described in the detail column (and on the cards) when you have turned them on.
- **The detail column** carries the identity at the top (callsign — or, for a private aircraft, its owner in place of it — then type, then route as `LHR-JFK`) and the telemetry (distance, altitude, speed) at the bottom. It advances on the Display Cycle timer, so it rotates through everything on the scope.
- **Distance is shown in miles** and altitude carries a thousands separator (`7mi`, `36,100ft`), matching the card views, which share the same formatters. The search radius itself stays in kilometres, since that is the unit it is configured in.
- **Aircraft slightly beyond the radius are pinned to the rim** rather than dropped, since the fetchers can return one just outside the search circle.

The web UI's ASCII preview does not render this view — the preview endpoint sends only the current card, so there is no aircraft list to plot. The panel is the only place it appears.

### Weather or the time when there are no flights ###

When no flight is visible, the panel shows the latest **METAR** (airport weather observation) for the airport nearest your configured location, instead of the blank "..." screen. Turn **Show airport weather (METAR) when there are no flights** off in the web UI and it shows the **local time** instead: `HH:MM`, 24-hour, in the largest digits that fit, redrawn when the minute changes. The clock is also the fallback while the weather is on but no observation has arrived yet, or none can be found; the "..." screen appears only when neither is available (the clock is not set yet). With the weather off, nothing is fetched for it.

The weather screen:

- **Header:** the airport's ICAO code on the left and its flight category on the right, coloured as on aviation charts — **VFR** green, **MVFR** blue, **IFR** red, **LIFR** magenta.
- **Body, one reading per row:** wind (`Wind 150/4kt`, `G31` for gusts, `VRB` for variable, `calm`), visibility (`Vis 1100m`, `Vis 10km+`) with any present weather (`-DZ BR`), cloud layers (`SCT020 BKN032` — hundreds of feet above the airport), ceiling (`Ceiling 3200ft`, `Ceiling none`, or `VV` when the sky is obscured), and finally temperature / dew point, QNH in hPa and the observation time in UTC (`11/11C Q1015 1050Z`). A reading the station did not report is left out rather than shown as zero. **Wind, visibility and ceiling are coloured by how much they matter.** Visibility and ceiling use the flight-category boundaries and the same colours as the header, so a row shows the category it would give on its own and the header is the worse of the two: visibility is green above 5 miles, blue from 3 to 5, red from 1 to under 3 and magenta under 1; ceiling is green above 3,000 ft (or none), blue from 1,000 to 3,000, red from 500 to under 1,000 and magenta under 500 (or a sky hidden by fog). Wind has no official category, so it has its own scale on the stronger of the wind and the gust: green up to 10 kt, yellow 11–17, orange 18–24, red 25 or more. The cloud-layer, temperature and pressure rows keep your text colour. The time turns red when the observation is more than three hours old.
- **"No flight visible" depends on the view.** On the card views it means nothing the filter lets through, so with GA and military hidden a sky full of them still shows the weather. The radar plots every aircraft in the list whether or not it is described, so it shows the weather only when the list itself is empty.
- **The airport** is the nearest METAR station within about 60 km, widening to 250 km for a wall far from any airfield. A station that reports nothing but the time is passed over for a nearer-than-nothing neighbour that does report. The choice is re-made if you move the location.
- **Source:** the [Aviation Weather Center](https://aviationweather.gov/data/api/) Data API — free, no key. It is asked only while the weather is showing, and at most every 20 minutes (every 2 minutes after a failure); nothing is fetched while flights are on screen, with the screen off at night, or with no WiFi. Until the first observation arrives, or if none can be found, the clock is shown.
- Visibility comes from the API in statute miles and is shown in metres below 5 km and kilometres above; pressure is always hPa.

**Time zone.** The clock, night mode and the log timestamps are all **local time** in the zone chosen under **Time zone** — in the web UI, and on the first-boot setup page. The list covers common zones (UK and Ireland, Central Europe, US Eastern/Central/Mountain/Pacific, Sydney, Auckland, Tokyo, India and so on), and the web UI also has an *Other* box for any POSIX TZ string such as `GMT0BST,M3.5.0/1,M10.5.0`. A zone carries its daylight-saving rule, so the clock changes on the right night without anyone touching it, and the night start and end times you enter (`22:00`, `07:00`) are on the wall clock in your zone, not UTC. The default is UTC, so pick your zone once. There is no separate UTC-offset setting: one saved by an earlier build is carried over as the equivalent fixed zone (UTC+1 becomes `UTC-1` in POSIX notation) so nothing moves, but it has no daylight saving until you choose a real zone.

### Military and GA traffic ###

Until now only airline flights with a known route ever reached the display. The fetcher now admits **every** aircraft it can see and sorts each into one of three categories, so the radar scope can plot all of them:

| Category | How it is decided |
|---|---|
| **Military** | Any of three signals, checked first because military callsigns are shaped exactly like airline ones: tar1090's own military flag (when tar1090 is the data source), the aircraft's 24-bit transponder address falling in a known military block, or its callsign beginning with a known military operator designator followed by a digit (`RCH4501`). |
| **Airline** | An airline-style callsign: a 2–3 letter operator code then a digit (`BAW117`). |
| **GA** | Everything else — registrations used as callsigns, aircraft broadcasting no callsign at all, anything unidentified. |

Military and GA aircraft are built from the ADS-B data. Neither has route data in any source this project uses, so there is no route lookup. The airframe is the exception: when the position feed leaves out the registration or the type, one lookup by transponder address (adsbdb, then hexdb.io for anything still missing) fills them in. OpenSky never sends either field, so with OpenSky every such aircraft needs it; adsb.lol and tar1090 usually send both and rarely need it. The answer is remembered by address (12 hours when found, 1 hour when the sources have no such aircraft, 1 minute after a failure), at most three lookups are made per cycle, nearest aircraft first, and none are made for an aircraft the cards will not describe or once the nearest-only display already has its flight. Only the registration and type are taken, never the registered owner, so a University Air Squadron Tutor reads "Grob G115" and G-BYXA, not "Ministry of Defence". The feed's military flag is not available from OpenSky, so a military aircraft with a civil-looking callsign still reads as GA there; the lookup does not change that.

Which of them the cards and the radar detail column describe is controlled by **Show Military Aircraft** and **Show GA / Private Aircraft** in the web UI, both off by default so a fresh install behaves exactly as before. When on, a card for such an aircraft shows its callsign where the airline name would be, and `Military` (or `Private` for a known owner) where the route would be. Anything else with no route says `No route`.

**Airline flights with no route.** An airline flight normally appears once its route is known. If the lookup finishes and finds no complete route (an offshore helicopter on an airline-style callsign, an air ambulance, or an airliner missing from the route database), it follows **Show GA** instead and its card says `No route`. When only one end is known the route reads `LHR-?` or `?-LHR`. A flight whose lookup failed in transit stays hidden until the retry, so a card does not flash `No route` for an airliner whose route is a lookup away.

**tar1090's database flag is the primary signal.** When your local tar1090 receiver is the data source, its `aircraft.json` carries a `dbFlags` field, populated from a maintained aircraft database, and bit 0 marks military. That covers every country with no table of ours to get wrong. It is used *only* for aircraft that tar1090 itself reported: if tar1090 is unreachable and the OpenSky fallback supplies the data, the flag is not available and the cycle relies on the two signals below. Bit 1 of the same field means "interesting" and includes things that are not military, so it is deliberately ignored.

**The address and callsign tables are the backup, and are deliberately narrow.** The flag cannot be the only signal: tar1090 omits it for an aircraft with no database entry, which looks identical to "in the database and not military", and OpenSky does not provide it at all. ICAO allocates address blocks to States and each State divides its own, so there is no single published list of military ranges, and a wrong range would paint civil aircraft as military. The table in `firmware/core/AircraftClassifier.cpp` therefore holds only the **United States** (`ADF7C8–AFFFFF`) and **United Kingdom** (`43C000–43CFFF`) blocks. The US boundary is checked arithmetically — the 915,399 valid N-numbers fill the civil block up to `ADF7C7` exactly — but the UK block comes from established usage and was not verified against a primary source, and the same is true of most of the callsign prefixes (only `NAG`, the NATO E-3A fleet, is confirmed, in FAA JO 7340.2). The United Kingdom prefixes (University Air Squadrons, RAF stations and flying training units, Army and Navy) come from the UK list at 123atc.com, with the ones another airline also holds left out; the University Air Squadron Grobs matter most, being civil-registered on civil addresses. On the OpenSky fallback, military aircraft from other States will be classed as GA or airline unless their callsign matches.

Other limits: at most 64 aircraft are carried per fetch cycle (the nearest, since the list is sorted by distance), because each one is a `FlightInfo` on a heap that the TLS stack also needs contiguous blocks from.

### Aircraft owners ###

A private jet is easy to spot and hard to identify: no airline, usually no route. If you generate an owner table, the display shows **who owns** an aircraft in place of the airline.

- **It works offline.** A tool on your computer downloads the owner directory from the [celebplanes.com](https://www.celebplanes.com/developers) API and writes `firmware/data/owners.bin`, which is uploaded to the device with the logos and the other tables. The device never contacts celebplanes.com and never holds an API key, and nothing about which aircraft are overhead is sent to anyone. Matching is by transponder address.
- **What changes on screen.** The owner takes the airline's place on both card views, and the top line of the radar's detail column in place of the callsign (where it is shortened to fit — a two-word name becomes first initial and surname, `T. Swift`, and longer names are truncated). The radar line below it still shows the route, or `Private` when there is none. The aircraft is drawn **magenta** on the scope.
- **Always shown.** An aircraft with a known owner is described whatever Show Military Aircraft and Show GA / Private Aircraft say, and without needing a route.
- **If it is also military** (an official's government aircraft can be both) it stays red on the scope, and its card says `Military` where a route would be, while still showing the owner.

To generate the table you need a free celebplanes.com account and API key (every account gets $1 of free credits a month, about 1,200, and no card is needed). Then, with the key in your environment:

```bash
python3 tools/gen_celeb_owners.py --dry-run     # list calls only: reports what a full run would cost
python3 tools/gen_celeb_owners.py               # the full run
pio run --target uploadfs                       # push it to the device
```

The key is read from the `CELEBPLANES_API_KEY` environment variable and never from an argument, so it stays out of your shell history and the process list. The API has no lookup by aircraft, so the tool downloads the whole directory: one call per 100 owners, plus one per owner that has aircraft. For all three default kinds (individuals, corporations and officials) that is at most roughly 430 credits at the time of writing, and `--max-credits` refuses to start a run that would cost more than you allow. Every response is cached under `tools/.celebplanes_cache/`, so a re-run costs nothing, and `--cache-only` rebuilds the table with no key and no network at all. `--kinds` narrows which owners are included.

The tool checks every tail number and transponder address pair for US aircraft against the published algorithm that links them, and rejects any that disagree. The API's free-text biographies are never used, because they can be stale. `python3 tools/gen_celeb_owners.py --self-test` runs the offline tests.

**The data is not committed to this repository.** The API's terms forbid redistributing it, so `owners.bin` and the response cache are gitignored and every user generates their own. The feature simply does nothing if the file is absent. Owner data is © celebplanes.com, who describe attributions as best-effort and honour FAA LADD removal requests; please read their [terms](https://www.celebplanes.com/terms) before using it.

### ASCII Preview ###
![Web_Buzz](images/Web_Buzz.png)![Real_Buzz](images/Buzz.jpg)

---


## Build and flash with PlatformIO

The firmware can be built and uploaded to the ESP32 using [PlatformIO](https://platformio.org/)

1. **Install PlatformIO**: 
   - Install [VS Code](https://code.visualstudio.com/)
   - Add the [PlatformIO IDE extension](https://platformio.org/install/ide?install=vscode)

2. **Configure your settings**:
   - Add your API keys to [APIConfiguration.h](firmware/config/APIConfiguration.h)
   - Add your WiFi credentials to [WiFiConfiguration.h](firmware/config/WiFiConfiguration.h)
   - Set your location (and optional display preferences) in [UserConfiguration.h](firmware/config/UserConfiguration.h)
   - Adjust display hardware (pin, tile layout) in [HardwareConfiguration.h](firmware/config/HardwareConfiguration.h)

3. **Build and upload**:
   - Open the `firmware` folder in PlatformIO
   - Connect your ESP32 via USB
   - Click the "Upload" button (→) in the PlatformIO toolbar under esp32dev
   - Click "Build Filesystem Image" in Platform submenu
   - Click "Upload Filesystem Image" in the Platform submenu



## Tests

The Arduino-free parts of the data path (route parsing, the JSON field filters and the readsb row reader, checked against real adsbdb, hexdb.io and adsb.lol responses, the position-source selection rule, the Flightradar24 feed reader (against a synthetic fixture in the live layout), the inline-route accept/reject rule, the refusal back-off, the airport-code table in both directions, the airframe lookup cache, the METAR reader checked against real aviationweather.gov rows, and the name-table reader run against the generated `airlines.bin` and `aircraft.bin`) have host-side tests that need no hardware:

```
cd firmware
pio test -e native
```

## Credits

The adsbdb.com enrichment, the adsb.lol and Flightradar24 position sources (and the readers they use), the shared HTTPS+JSON client (`HttpJson`) and the multi-leg route parser (`RouteUtils`) are derived from **[TheFlightWall_OSS](https://github.com/chaim354/TheFlightWall_OSS) by Charles Schwartz (chaim354)**, used under the Apache License 2.0. Each derived file carries a notice saying what was changed; see also [NOTICE](NOTICE).

Aircraft type names are derived in part from [OpenFlights](https://openflights.org/data.php) (Open Database Licence). This project descends from the original [TheFlightWall](https://github.com/AxisNimble/TheFlightWall_OSS) by AxisNimble, through the biohead fork. Data comes from [adsb.lol](https://adsb.lol), [adsbdb.com](https://www.adsbdb.com), [hexdb.io](https://hexdb.io), [OpenSky Network](https://opensky-network.org), optionally and unofficially [Flightradar24](https://www.flightradar24.com), [FlightAware AeroAPI](https://flightaware.com/aeroapi), [aviationweather.gov](https://aviationweather.gov) for METAR weather and, for owner names, [celebplanes.com](https://www.celebplanes.com).
