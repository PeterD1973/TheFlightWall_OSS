#pragma once

#include <stdint.h>
#include <vector>
#include "interfaces/BaseDisplay.h"
#include "utils/MetarFeed.h"
#include <ESP32-HUB75-MatrixPanel-I2S-DMA.h>

class NeoMatrixDisplay : public BaseDisplay
{
public:
    NeoMatrixDisplay();
    ~NeoMatrixDisplay() override;

    bool initialize() override;
    void clear() override;
    void displayFlights(const std::vector<FlightInfo> &flights) override;
    void displayMessage(const String &message);
    void showLoading();
    // Signal that new flight data has arrived.
    // Only the two telemetry lines at the bottom are repainted — the card
    // (logo, airline, route, aircraft) is left intact until the natural cycle
    // advance, which triggers a full fillScreen + redraw.
    void invalidate() { _needsTelemetryUpdate = true; }

    // Returned by currentFlightIndex() when nothing is being described.
    static constexpr size_t kNoFlight = (size_t)-1;

    // Hand over the latest METAR.  It is drawn, in place of the "..." screen, whenever
    // no flight is visible in the current view (see noFlightsVisible()); an invalid
    // observation turns the weather screen off again.
    void setWeather(const Metar::Observation &obs)
    {
        _weather = obs;
        _hasWeather = obs.valid;
        ++_weatherVersion;
    }

    // Index, into the list last passed to displayFlights(), of the flight the
    // card or radar detail column is describing — or kNoFlight when the filter
    // leaves nothing to describe.  This is NOT the position in the cycle: the
    // cycle runs over the displayable subset, and callers need to index the
    // full list.
    size_t currentFlightIndex() const { return _currentSourceIndex; }

private:
    uint16_t _matrixWidth = 0;
    uint16_t _matrixHeight = 0;
    MatrixPanel_I2S_DMA *_matrix = nullptr;

    // Position in the cycle, i.e. an index into _shown (not into the caller's list).
    size_t        _currentFlightIndex  = 0;
    // Index into the caller's list of the flight being described; see currentFlightIndex().
    size_t        _currentSourceIndex  = kNoFlight;
    // Indices, into the caller's list, of the flights the filter lets us describe.
    // Rebuilt on every displayFlights() call; kept as a member only so the
    // vector's storage is reused rather than reallocated every second.
    std::vector<size_t> _shown;
    unsigned long _lastCycleMs         = 0;
    // Full redraw: set on first paint, cycle advance, or identity change.
    bool          _needsFullRedraw     = true;
    // Telemetry-only repaint: set by invalidate() when new data arrives.
    bool          _needsTelemetryUpdate = false;
    // Callsign of the flight whose card is currently on screen.
    // Used to detect when the flight at _currentFlightIndex changes identity.
    String        _renderedCallsign;

    // Weather screen state.  `_weatherVersion` moves on every setWeather(), so the
    // screen is repainted when there is something new to say and not once a second.
    Metar::Observation _weather;
    bool     _hasWeather             = false;
    // Which "nothing to show" screen is on the panel, so a change of screen — or of
    // the minute, for the clock — is what triggers a repaint.
    enum class IdleScreen : uint8_t { None, Weather, Clock };
    IdleScreen _idleScreen           = IdleScreen::None;
    int      _renderedMinute         = -1;
    uint32_t _weatherVersion         = 0;
    uint32_t _renderedWeatherVersion = 0;

    uint8_t _lastBrightness = 0;
    bool    _lastFlip       = false;
    // Layout the card on screen was drawn with; a change forces a full redraw.
    uint8_t _lastView       = 0;
    // Which traffic the filter admits (show_military, show_ga, nearest-only);
    // a change redraws at once rather than waiting for the next cycle advance.
    uint8_t _lastFilterKey  = 0;

    // Permute a colour to match how this panel wires its R/G/B data lines.
    // Every colour the class emits goes through one of these two.
    uint16_t panelColor(uint8_t r, uint8_t g, uint8_t b) const;
    uint16_t panelColor565(uint16_t rgb565) const;

    void drawTextLine(int16_t x, int16_t y, const String &text, uint16_t color, uint8_t size = 1);
    // Like drawTextLine but drops from preferredSize to size-1 if the text won't fit in maxW
    void drawTextLineFit(int16_t x, int16_t y, const String &text, int maxW,
                         uint16_t color, uint8_t preferredSize = 2);
    void drawOuterBorder(uint16_t color);
    void drawLogo(int16_t x, int16_t y, const std::vector<uint16_t> &pixels);
    void drawAirplaneIcon(int16_t x, int16_t y, uint16_t color);
    void drawDirectionArrow(int16_t x, int16_t y, uint8_t sectorIdx, uint16_t color);
    // Draw lines 4 & 5 (telemetry) at the standard positions.
    // Called by both drawFlightText() and updateTelemetryLines().
    void drawTelemetryLines(int16_t textY, const FlightInfo &f);
    // Clear just the telemetry rows and redraw them in-place.
    void updateTelemetryLines(const FlightInfo &f);
    void drawFlightText(int16_t x, int16_t y, int maxW, const FlightInfo &f, uint16_t color);
    // Readable view: rows beside the logo, and the two full-width airport rows.
    void drawFlightTextReadable(int16_t x, int16_t y, int maxW,
                                const FlightInfo &f, uint16_t color);
    void drawRouteNames(int16_t textY, const FlightInfo &f, uint16_t color);
    // compact drops a space and the trailing 's' on the speed unit, for the
    // readable view's single telemetry row.
    String buildTelemetryLine1(const FlightInfo &f, bool compact = false);
    String buildTelemetryLine2(const FlightInfo &f);
    String truncate(const String &text, int maxChars);
    void displaySingleFlightCard(const FlightInfo &f);
    // Radar view: the whole flight list at once, so unlike the card views this
    // takes the vector rather than one FlightInfo.  The cycled flight is the
    // one highlighted on the scope and detailed in the right-hand column.
    // Blip colours: one per traffic category, plus white for the aircraft the
    // detail column is describing.
    struct RadarPalette { uint16_t airline, military, ga, priv, selected; };
    void displayRadar(const std::vector<FlightInfo> &flights, const FlightInfo *selected);
    void drawRadarScope(uint16_t ringColor);
    void drawRadarBlips(const std::vector<FlightInfo> &flights,
                        const FlightInfo *selected,
                        const RadarPalette &palette);
    // Short line from a blip showing which way the aircraft is travelling,
    // clipped to the scope so it cannot run into the detail column.
    void drawRadarLeader(int16_t x, int16_t y, float headingDeg, uint16_t color);
    void drawRadarInfo(const FlightInfo *selected, uint16_t color);
    void displayLoadingScreen();
    // METAR for the nearest airport: identifier and flight category large, then
    // wind, visibility, cloud, ceiling, temperature and pressure.
    void displayWeather();
    // Local time, HH:MM, centred in the largest digits that fit.
    void displayClock(const struct tm &now);
};
