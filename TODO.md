# TODO

- [x] **1. Add enrichment sources**
- [x] **2. Add adsb.lol as an alternative position source** — done: selectable on the config page, and the default (PR #7)
- [ ] **3. Fix holes in how GA aircraft are shown, particularly route data and behaviour when no route is found, and a/c type** — a/c type names are done (the offline table now covers GA, helicopters and military); route data and the no-route behaviour remain
- [ ] **4. Show military aircraft routes where possible**
- [x] **5. Show the current local time instead of "no flights found" by default** — done: HH:MM in the user's time zone, daylight saving included; shown when the METAR weather screen (item 11) is switched off, and as its fallback
- [x] **6. Create an offline static table for airline data** — done: curated airline short names and an aircraft type table in LittleFS; the FlightWall CDN is no longer used
- [ ] **7. Add a visible scale identifier to the radar image, in the smallest text possible**
- [ ] **8. Add adsb.fi as a keyless fallback position source, behind adsb.lol**
- [ ] **9. Add FlightRadar24 as an alternative position source** — built on `feat/flightradar24-source` (stacked on `feat/iata-to-icao-table`), awaiting a test on the wall: opt-in and off by default (an unofficial scrape that breaks its Terms of Service), setting value 3, falls back to adsb.lol and backs off after a 401/403/429. Its inline route (IATA, turned into ICAO by the new reverse table) skips the adsbdb/hexdb lookups when it fits the aircraft's position. Streamed row by row because the board has no PSRAM
- [ ] **10. Pack the airline logos into one file** — each 2 KB logo takes a whole 4 KB LittleFS block, so 172 logos waste about 340 KB and the 1 MB filesystem has only about 45 KB of headroom (a separate 100 KB airport-position table failed to build). One packed file would free most of it
- [x] **11. Show METAR weather for the nearest airport when no flights are visible, in every view** — done, merged to `main`: flight category (VFR/IFR…), visibility, wind, cloud layers and ceiling, temperature and pressure, from aviationweather.gov; configurable: turning it off shows the local-time clock (item 5) instead; adds a time-zone setting (POSIX TZ presets, replacing the old UTC offset) that night mode and log timestamps now follow too
