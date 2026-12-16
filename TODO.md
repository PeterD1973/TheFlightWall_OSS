# TODO

- [x] **1. Add enrichment sources** — _in progress_
- [x] **2. Add adsb.lol as an alternative position source** — done: selectable on the config page, and the default (PR #7)
- [ ] **3. Fix holes in how GA aircraft are shown, particularly route data and behaviour when no route is found, and a/c type** — a/c type names are done (the offline table now covers GA, helicopters and military); route data and the no-route behaviour remain
- [ ] **4. Show military aircraft routes where possible**
- [ ] **5. Show the current local time instead of "no flights found" by default**
- [x] **6. Create an offline static table for airline data** — done: curated airline short names and an aircraft type table in LittleFS; the FlightWall CDN is no longer used
- [ ] **7. Add a visible scale identifier to the radar image, in the smallest text possible**
- [ ] **8. Add adsb.fi as a keyless fallback position source, behind adsb.lol**
- [ ] **9. Add FlightRadar24 as an alternative position source** — deferred: an unofficial scrape that breaks its Terms of Service, so opt-in and off by default; using its inline route also needs a reverse IATA-to-ICAO airport table
- [ ] **10. Pack the airline logos into one file** — each 2 KB logo takes a whole 4 KB LittleFS block, so 172 logos waste about 340 KB and the 1 MB filesystem has only about 45 KB of headroom (a separate 100 KB airport-position table failed to build). One packed file would free most of it
