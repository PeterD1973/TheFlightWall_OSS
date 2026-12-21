/*
Purpose: Render flight info on a HUB75 matrix panel via ESP32-HUB75-MatrixPanel-I2S-DMA.
Responsibilities:
- Initialize HUB75 matrix based on HardwareConfiguration.
- Render a bordered flight card with a 32x32 airline logo (or airplane icon fallback)
  on the left and five lines of flight/telemetry text on the right.
- Cycle through multiple flights at a configurable interval.
*/
#include "adapters/NeoMatrixDisplay.h"
#include "config/HardwareConfiguration.h"
#include "config/RuntimeConfig.h"
#include "core/FlightFilter.h"
#include "core/RouteText.h"
#include "core/NameFit.h"
#include "config/TimingConfiguration.h"
#include <time.h>

// ── Layout constants ─────────────────────────────────────────────────────────
static constexpr int kOuterBorder = 1;
static constexpr int kGap         = 1;
static constexpr int kInset       = kOuterBorder + kGap;  // 2px

static constexpr int kLogoGap  = 1;
static constexpr int kLogoColW = AirlineLogo::WIDTH + kLogoGap;  // 33px

// ── Detailed view (DISPLAY_VIEW_DETAILED) ────────────────────────────────────
// Y offsets relative to textY (top of content area, after inset + 1px top pad)
static constexpr int kLine1OffsetY = 0;   // Airline name  (size-1, 8px tall)
static constexpr int kLine2OffsetY = 9;   // Route IATA    (size-2, 16px tall)
static constexpr int kLine3OffsetY = 25;  // Aircraft type (size-2, 16px tall)
static constexpr int kLine3bOffsetY = 34;  // Aircraft reg   (size-1, only if non-empty)
static constexpr int kLine4OffsetY  = 43;  // Telemetry 1   (size-1)
static constexpr int kLine5OffsetY  = 51;  // Telemetry 2   (size-1)

// ── Readable view (DISPLAY_VIEW_READABLE) ────────────────────────────────────
// Three size-1 rows beside the logo, vertically centred against it, then two
// full-width airport-name rows and a single telemetry row below.  Everything is
// size-1: the names need every character the width allows.
static constexpr int kReadLine1OffsetY  = 3;   // Airline name    (beside logo)
static constexpr int kReadLine2OffsetY  = 12;  // Flight number   (beside logo)
static constexpr int kReadLine3OffsetY  = 21;  // Aircraft type   (beside logo)
static constexpr int kReadOriginOffsetY = 33;  // Origin airport name (full width)
static constexpr int kReadDestOffsetY   = 42;  // Dest airport name   (full width)
static constexpr int kReadTelemOffsetY  = 51;  // Telemetry       (full width)

// ── Radar view (DISPLAY_VIEW_RADAR) ──────────────────────────────────────────
// A plan-position scope in the left square, selected-aircraft detail in the
// right column.  Up is whatever screen_facing points at, the same convention
// the direction arrow uses, so a blip's position on the panel corresponds to
// where the aircraft actually is as you look at the wall.
static constexpr int kRadarCx    = 31;
static constexpr int kRadarCy    = 31;
static constexpr int kRadarR     = 29;
static constexpr int kRadarInfoX = 66;   // 10 chars of size-1 text to the edge

// The scope itself is green whatever the configured text colour is — it reads
// as a radar that way.  Rings are drawn at a third of this, which keeps them
// legible without hiding a blip sitting on one.  The detail column beside the
// scope still uses the user's text colour.
// Leader-line length in pixels.  Fixed rather than scaled by speed: the scope
// is only 29px in radius, so a speed-proportional leader would vary over about
// three pixels and read as noise rather than as information.
static constexpr int kRadarLeaderLen = 4;
// Rightmost/bottommost pixel a leader may touch: inside the panel border, and
// well clear of the detail column that starts at kRadarInfoX.
static constexpr int kRadarScopeMax  = 62;

static constexpr uint8_t kRadarGreenR = 0;
static constexpr uint8_t kRadarGreenG = 255;
static constexpr uint8_t kRadarGreenB = 0;

// Blips are coloured by category: green for airline (the scope's own colour),
// red for military, amber for GA.  White is reserved for the aircraft the
// detail column is describing, so it is never also a category colour.
static constexpr uint8_t kRadarMilR = 255, kRadarMilG = 0,   kRadarMilB = 0;
static constexpr uint8_t kRadarGaR  = 255, kRadarGaG  = 150, kRadarGaB  = 0;
// Private aircraft — any aircraft whose owner is known — are magenta, which is
// well clear of red, amber and green at one pixel.
static constexpr uint8_t kRadarPrivR = 255, kRadarPrivG = 0, kRadarPrivB = 255;

// Identity group at the top, telemetry group at the bottom, with the gap
// between them doing the separating.
static constexpr int kRadarIdentY = 3;
static constexpr int kRadarTypeY  = 12;
static constexpr int kRadarRouteY = 21;
static constexpr int kRadarDistY  = 36;
static constexpr int kRadarAltY   = 45;
static constexpr int kRadarSpdY   = 54;   // +8px of glyph ends at 62, inside the border

static constexpr int kCharW1 = 6;
static constexpr int kCharH1 = 8;
static constexpr int kCharW2 = 12;
static constexpr int kCharH2 = 16;

static constexpr uint16_t kTransparentRGB565 = 0xF81F;  // magenta = transparent

// Arrow dimensions (fits within one size-1 character cell height)
static constexpr int kArrowW   = 7;
static constexpr int kArrowGap = 2;  // gap between arrow and distance text

// ── 8-direction bearing arrows, 7×7 px ───────────────────────────────────────
// Index: 0=N 1=NE 2=E 3=SE 4=S 5=SW 6=W 7=NW
// Each uint8_t is one row (top→bottom); bit 6 = leftmost pixel (col 0).
static const uint8_t kDirectionArrows[8][7] = {
    {0x08, 0x1C, 0x2A, 0x08, 0x08, 0x08, 0x00},  // N  ↑
    {0x07, 0x03, 0x05, 0x08, 0x10, 0x20, 0x00},  // NE ↗
    {0x00, 0x04, 0x02, 0x7F, 0x02, 0x04, 0x00},  // E  →
    {0x20, 0x10, 0x08, 0x05, 0x03, 0x07, 0x00},  // SE ↘
    {0x08, 0x08, 0x08, 0x2A, 0x1C, 0x08, 0x00},  // S  ↓
    {0x02, 0x04, 0x08, 0x50, 0x60, 0x70, 0x00},  // SW ↙
    {0x00, 0x10, 0x20, 0x7F, 0x20, 0x10, 0x00},  // W  ←
    {0x70, 0x60, 0x50, 0x08, 0x04, 0x02, 0x00},  // NW ↖
};

// Convert an absolute compass bearing (0–359°) to an 8-sector arrow index
// (0=N … 7=NW) relative to the screen's facing direction from UserConfiguration.
// Compass bearing that the top of the screen points at.
static float screenFacingDeg()
{
    static const struct { const char *name; float deg; } kFacings[] = {
        {"N",0},{"NNE",22.5f},{"NE",45},{"ENE",67.5f},
        {"E",90},{"ESE",112.5f},{"SE",135},{"SSE",157.5f},
        {"S",180},{"SSW",202.5f},{"SW",225},{"WSW",247.5f},
        {"W",270},{"WNW",292.5f},{"NW",315},{"NNW",337.5f},
    };
    for (const auto &f : kFacings)
        if (strcmp(g_config.screen_facing, f.name) == 0)
            return f.deg;
    return 0.0f;
}

// Bearing relative to the top of the screen: 0° = straight up the panel.
// Shared by the direction arrow and the radar scope so the two always agree.
static float relativeBearing(float bearingDeg)
{
    return fmodf(bearingDeg - screenFacingDeg() + 360.0f, 360.0f);
}

static uint8_t bearingToSector(float bearingDeg)
{
    return (uint8_t)((int)((relativeBearing(bearingDeg) + 22.5f) / 45.0f) % 8);
}

// ── Airplane fallback icon ────────────────────────────────────────────────────
static const uint8_t kAirplaneIcon[32][32] = {
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0},
    {0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0},
    {0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0},
    {0,0,1,1,1,1,1,1,1,1,1,1,0,0,1,1,1,1,0,0,1,1,1,1,1,1,1,1,1,1,0,0},
    {0,1,1,1,1,1,1,1,1,0,0,0,0,0,1,1,1,1,0,0,0,0,1,1,1,1,1,1,1,1,1,0},
    {1,1,1,1,1,1,1,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,1,1,1,1,1,1,1},
    {1,1,1,1,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,1,1,1,1,1},
    {0,1,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,1,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,1,1,1,1,1,0,1,1,1,1,1,1,0,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,1,1,1,1,0,0,0,0,0,0,0,0,0},
    {0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,0,0,0,0,0,0,1,0,0,0,0,0,0,0,0,0,0}
};

// Returns the brightness the panel should be set to right now.
static uint8_t effectiveBrightness()
{
    return isNightActive() ? g_config.night_brightness : g_config.display_brightness;
}

// True when the readable (names) layout is selected.
static bool readableView()
{
    return g_config.display_view == DISPLAY_VIEW_READABLE;
}

static bool radarView()
{
    return g_config.display_view == DISPLAY_VIEW_RADAR;
}

// Altitude in feet with a thousands separator: "36,100ft".
static String formatAltitudeFt(double altitudeFt)
{
    const int ft = (int)round(altitudeFt);
    String s;
    if (ft >= 1000)
    {
        const int rem = ft % 1000;
        s += String(ft / 1000) + ",";
        if (rem < 100) s += "0";
        if (rem < 10)  s += "0";
        s += String(rem);
    }
    else
    {
        s += String(ft);
    }
    return s + "ft";
}

// Short route, "LHR-JFK": IATA where known, ICAO otherwise.  Shared with the
// detailed card view so the two cannot drift apart.
static String formatRouteShort(const FlightInfo &f)
{
    const String orig = f.origin.code_iata.length()
                      ? f.origin.code_iata      : f.origin.code_icao;
    const String dest = f.destination.code_iata.length()
                      ? f.destination.code_iata : f.destination.code_icao;
    // "LHR-JFK", or "LHR-?" / "?-JFK" when only one end is known.  Empty when
    // neither is, so callers can say "No route" (or Military / Private) instead.
    return String(formatRoute(orig.c_str(), dest.c_str()).c_str());
}

// What stands in for a route that is not there.  "Military" and "Private" say more than "No
// route" does, so they win; military wins over private, since an official's
// government aircraft can be both.  Anything else — GA, or an airline flight whose
// route lookup found nothing — is plainly "No route".
static String noRouteLabel(const FlightInfo &f)
{
    if (f.category == FLIGHT_CATEGORY_MILITARY) return String("Military");
    if (f.owner.length())                       return String("Private");
    return String("No route");
}

// An owner's name shortened to fit maxChars where that can be done safely
// ("Taylor Swift" -> "T. Swift"); otherwise returned unchanged, for the caller to
// truncate.  See core/NameFit.h for why only two-word names are abbreviated.
static String fitOwner(const String &owner, int maxChars)
{
    char out[40];
    if (maxChars > 0 && abbreviateName(owner.c_str(), (size_t)maxChars, out, sizeof(out)))
        return String(out);
    return owner;
}

// The route where there is one, otherwise Military / Private / "No route", so a card never
// leaves a blank where the route would have been.
static String routeOrCategory(const FlightInfo &f)
{
    const String route = formatRouteShort(f);
    return route.length() ? route : noRouteLabel(f);
}

// Distance in miles: the search radius is configured in kilometres, but every
// view shows the distance to the aircraft in miles, so they all share this.
static String formatDistanceMi(double distanceKm)
{
    return String((int)round(distanceKm * 0.621371f)) + "mi";
}

// Pick the aircraft type label that reads best in maxChars.  The full name
// ("Airbus A320neo") wins when it fits; otherwise the short one ("A320neo"),
// which says more than a clipped "Airbus A32..." does.  Both views use this.
static String aircraftLabel(const FlightInfo &f, int maxChars)
{
    if (f.aircraft_display_name_full.length() &&
        (int)f.aircraft_display_name_full.length() <= maxChars)
        return f.aircraft_display_name_full;

    if (f.aircraft_display_name_short.length())
        return f.aircraft_display_name_short;

    // No short form to fall back on — a truncated long name still beats
    // showing nothing, and truncate() at the call site handles it.
    if (f.aircraft_display_name_full.length())
        return f.aircraft_display_name_full;

    return f.aircraft_code;
}

// Telemetry band geometry for the active view.  Both the full card redraw and
// the in-place repaint that runs when fresh data arrives read this, so the two
// paths can never disagree about which rows the band occupies.
struct TelemetryLayout
{
    int16_t firstRowY;    // offset from textY to the first telemetry row
    int16_t bandHeight;   // rows to clear for an in-place repaint
    bool    hasSecondRow; // detailed view also shows heading / vertical rate
};

static TelemetryLayout activeTelemetryLayout()
{
    if (readableView())
        return { kReadTelemOffsetY, kCharH1, false };
    return { kLine4OffsetY, (int16_t)((kLine5OffsetY - kLine4OffsetY) + kCharH1), true };
}

NeoMatrixDisplay::NeoMatrixDisplay() {}

NeoMatrixDisplay::~NeoMatrixDisplay()
{
    if (_matrix)
    {
        delete _matrix;
        _matrix = nullptr;
    }
}

bool NeoMatrixDisplay::initialize()
{
    _matrixWidth  = HardwareConfiguration::DISPLAY_MATRIX_WIDTH;
    _matrixHeight = HardwareConfiguration::DISPLAY_MATRIX_HEIGHT;

    HUB75_I2S_CFG mxconfig(
        HardwareConfiguration::DISPLAY_MATRIX_WIDTH,
        HardwareConfiguration::DISPLAY_MATRIX_HEIGHT,
        HardwareConfiguration::DISPLAY_TILES_X
    );
    mxconfig.gpio.e    = 18;
    mxconfig.driver    = HUB75_I2S_CFG::ICN2038S;
    mxconfig.clkphase  = false;
    mxconfig.latch_blanking = 1;
    mxconfig.setPixelColorDepthBits(HardwareConfiguration::DISPLAY_COLOR_DEPTH_BITS);

    _matrix = new MatrixPanel_I2S_DMA(mxconfig);
    _matrix->begin();
    _matrix->setTextWrap(false);
    _matrix->setTextSize(1);
    _matrix->setRotation(g_config.display_flip ? 2 : 0);
    _lastFlip = g_config.display_flip;
    _matrix->setBrightness8(g_config.display_brightness);
    _lastBrightness = g_config.display_brightness;
    clear();
    _currentFlightIndex = 0;
    _lastCycleMs = millis();
    return true;
}

void NeoMatrixDisplay::clear()
{
    if (_matrix)
        _matrix->fillScreen(0);
}

// ── Internal helpers ─────────────────────────────────────────────────────────

void NeoMatrixDisplay::drawTextLine(int16_t x, int16_t y, const String &text,
                                    uint16_t color, uint8_t size)
{
    _matrix->setTextSize(size);
    _matrix->setCursor(x, y);
    _matrix->setTextColor(color);
    for (size_t i = 0; i < (size_t)text.length(); ++i)
        _matrix->write(text[i]);
}

void NeoMatrixDisplay::drawTextLineFit(int16_t x, int16_t y, const String &text,
                                       int maxW, uint16_t color, uint8_t preferredSize)
{
    // Pick the largest size where the text fits; always fall back to size-1
    uint8_t size   = preferredSize;
    int     charW  = (size >= 2) ? kCharW2 : kCharW1;

    if ((int)text.length() * charW > maxW && size > 1)
    {
        size  = 1;
        charW = kCharW1;
    }

    drawTextLine(x, y, truncate(text, maxW / charW), color, size);
}

void NeoMatrixDisplay::drawOuterBorder(uint16_t color)
{
    for (int t = 0; t < kOuterBorder; ++t)
        _matrix->drawRect(t, t, _matrixWidth - 2 * t, _matrixHeight - 2 * t, color);
}

// ── Panel colour order ───────────────────────────────────────────────────────
// Some HUB75 panels wire their three data lines to the red, green and blue
// LEDs in a different order than the library drives them, so a colour asked
// for in RGB lands on the wrong LEDs: a BGR-wired panel renders a request for
// blue as orange.  White (R=G=B) is unaffected, which is what makes a
// mismatched panel so easy to misread as a dead colour channel.
//
// Every colour this class emits is permuted here to match how the panel is
// actually wired, so swapping panels is a config change rather than a code
// change.  g_config.panel_color_order names the panel's own line order, so
// the arguments are simply handed to color565() in that order.
uint16_t NeoMatrixDisplay::panelColor(uint8_t r, uint8_t g, uint8_t b) const
{
    switch (g_config.panel_color_order)
    {
        case PANEL_COLOR_ORDER_RBG: return _matrix->color565(r, b, g);
        case PANEL_COLOR_ORDER_GRB: return _matrix->color565(g, r, b);
        case PANEL_COLOR_ORDER_GBR: return _matrix->color565(g, b, r);
        case PANEL_COLOR_ORDER_BRG: return _matrix->color565(b, r, g);
        case PANEL_COLOR_ORDER_BGR: return _matrix->color565(b, g, r);
        case PANEL_COLOR_ORDER_RGB:
        default:                    return _matrix->color565(r, g, b);
    }
}

// panelColor() for a colour that is already packed RGB565 — the logo blobs.
// The channels are widened back to 8 bits first: green occupies 6 bits and
// cannot simply be shifted into one of the 5-bit slots.
uint16_t NeoMatrixDisplay::panelColor565(uint16_t c) const
{
    if (g_config.panel_color_order == PANEL_COLOR_ORDER_RGB)
        return c;
    const uint8_t r5 = (c >> 11) & 0x1F;
    const uint8_t g6 = (c >>  5) & 0x3F;
    const uint8_t b5 =  c        & 0x1F;
    return panelColor((uint8_t)((r5 << 3) | (r5 >> 2)),
                      (uint8_t)((g6 << 2) | (g6 >> 4)),
                      (uint8_t)((b5 << 3) | (b5 >> 2)));
}

void NeoMatrixDisplay::drawLogo(int16_t originX, int16_t originY,
                                const std::vector<uint16_t> &pixels)
{
    if (pixels.size() != (size_t)AirlineLogo::WIDTH * AirlineLogo::HEIGHT)
        return;
    for (uint8_t row = 0; row < AirlineLogo::HEIGHT; ++row)
        for (uint8_t col = 0; col < AirlineLogo::WIDTH; ++col)
        {
            uint16_t c = pixels[row * AirlineLogo::WIDTH + col];
            if (c == kTransparentRGB565) continue;

            // Stored blobs are standard RGB565 (R in bits 15:11), as written
            // by tools/build_logos_local.py.  Any correction for how this
            // particular panel wires its data lines happens in one place.
            c = panelColor565(c);

            int16_t px = originX + col, py = originY + row;
            if (px < 0 || px >= (int16_t)_matrixWidth  ||
                py < 0 || py >= (int16_t)_matrixHeight) continue;
            _matrix->drawPixel(px, py, c);
        }
}

void NeoMatrixDisplay::drawAirplaneIcon(int16_t originX, int16_t originY, uint16_t color)
{
    for (uint8_t row = 0; row < 32; ++row)
        for (uint8_t col = 0; col < 32; ++col)
            if (kAirplaneIcon[row][col])
                _matrix->drawPixel(originX + col, originY + row, color);
}

String NeoMatrixDisplay::truncate(const String &text, int maxChars)
{
    if ((int)text.length() <= maxChars)
        return text;
    if (maxChars <= 3)
        return text.substring(0, maxChars);
    return text.substring(0, maxChars - 3) + String("...");
}

void NeoMatrixDisplay::drawDirectionArrow(int16_t x, int16_t y,
                                          uint8_t sectorIdx, uint16_t color)
{
    if (sectorIdx >= 8) return;
    const uint8_t *rows = kDirectionArrows[sectorIdx];
    for (uint8_t row = 0; row < 7; ++row)
    {
        uint8_t bits = rows[row];
        for (uint8_t col = 0; col < 7; ++col)
            if (bits & (1u << (6 - col)))
                _matrix->drawPixel(x + col, y + row, color);
    }
}

String NeoMatrixDisplay::buildTelemetryLine1(const FlightInfo &f, bool compact)
{
    // Format: "36,100ft  494kts", or "36,100ft 494kt" when compact.
    // Altitude and speed only — heading moves to line 2.
    // The readable view shares its single row with the bearing arrow and the
    // distance, which leaves 89px; the full string needs 96px and would lose
    // the speed to truncation.  Compact drops a space and the trailing 's',
    // giving a 14-char worst case ("42,000ft 900kt") that fits in 84px.
    String s;
    if (!isnan(f.baro_altitude))
        s += formatAltitudeFt(f.baro_altitude);
    if (!isnan(f.velocity))
    {
        if (s.length()) s += compact ? " " : "  ";
        // Ground speed in knots — no mph conversion.
        s += String((int)round(f.velocity)) + (compact ? "kt" : "kts");
    }
    return s.length() ? s : String("No data");
}

String NeoMatrixDisplay::buildTelemetryLine2(const FlightInfo &f)
{
    // Format: "332*  +121fpm"
    // Heading on the left, vertical rate after — distance is drawn separately, right-anchored.
    // '*' substitutes for the degree symbol (0xB0) which the built-in GFX font does not have.
    String s;
    if (!isnan(f.heading))
        s += String((int)round(f.heading)) + "*";

    if (!isnan(f.vertical_rate))
    {
        if (s.length()) s += "  ";
        int vr = (int)round(f.vertical_rate);
        if (vr >= 0) s += "+";
        s += String(vr) + "fpm";
    }
    return s;
}

// ── Flight card rendering ─────────────────────────────────────────────────────

void NeoMatrixDisplay::drawFlightText(int16_t x, int16_t y, int maxW,
                                      const FlightInfo &f, uint16_t color)
{
    // Line 1: Flight number (when logo is present and config says so), else airline name
    String line1;
    if (f.owner.length())
    {
        // Private aircraft: the owner takes the airline's place, ahead of the
        // flight-number option — the owner is the point of knowing it is private.
        line1 = fitOwner(f.owner, maxW / kCharW1);
    }
    else if (g_config.show_flight_number_with_logo && !f.airline_logo_rgb565.empty())
    {
        // Logo is taking the left column — use that space freed on line 1 for the
        // flight number.  Prefer IATA ident (e.g. "U2 73CA"), fall back to callsign.
        line1 = f.ident_iata.length() ? f.ident_iata : f.ident;
    }
    else
    {
        line1 = f.airline_display_name_full.length() ? f.airline_display_name_full
              : (f.operator_iata.length()            ? f.operator_iata
              : (f.operator_icao.length()            ? f.operator_icao : f.operator_code));
    }
    // Traffic with no airline (military, GA): the callsign takes that slot
    // rather than leaving it blank.
    if (line1.length() == 0)
        line1 = f.ident;
    drawTextLineFit(x, y + kLine1OffsetY, line1, maxW, color, 1);

    // Line 2: Route IATA/ICAO — size-2 when it fits, size-1 otherwise.  For
    // traffic with no route this says so instead ("No route", "Military", "Private").
    drawTextLineFit(x, y + kLine2OffsetY, routeOrCategory(f), maxW, color, 2);

    // Lines 3 / 3b: aircraft type and registration.
    // Each can be individually disabled via config.  When one is disabled the
    // other is promoted to line 3 so the space is used efficiently.
    {
        const String acft = aircraftLabel(f, maxW / kCharW1);

        const bool wantType = g_config.show_aircraft_type && acft.length() > 0;
        const bool wantReg  = g_config.show_aircraft_registration && f.registration.length() > 0;

        String line3Text, line3bText;
        if (wantType && wantReg)
        {
            // Both visible — swap order if configured, otherwise type above reg
            if (g_config.swap_aircraft_type_reg)
            {
                line3Text  = f.registration;
                line3bText = acft;
            }
            else
            {
                line3Text  = acft;
                line3bText = f.registration;
            }
        }
        else if (wantType)
        {
            line3Text = acft;            // reg disabled — type on line 3
        }
        else if (wantReg)
        {
            line3Text = f.registration;  // type disabled — reg promoted to line 3
        }

        if (line3Text.length())
            drawTextLine(x, y + kLine3OffsetY,  truncate(line3Text,  maxW / kCharW1), color, 1);
        if (line3bText.length())
            drawTextLine(x, y + kLine3bOffsetY, truncate(line3bText, maxW / kCharW1), color, 1);
    }

    // Lines 4 & 5 — delegate to shared helper (also used by updateTelemetryLines)
    drawTelemetryLines(y, f);
}

// Readable view: the three rows to the right of the logo — airline, flight
// number, aircraft type.  All size-1; long names need the characters more than
// they need the height.
void NeoMatrixDisplay::drawFlightTextReadable(int16_t x, int16_t y, int maxW,
                                              const FlightInfo &f, uint16_t color)
{
    const int maxChars = maxW / kCharW1;

    const String airline = f.owner.length()                     ? fitOwner(f.owner, maxChars)
                         : f.airline_display_name_full.length() ? f.airline_display_name_full
                         : f.operator_iata.length()             ? f.operator_iata
                         : f.operator_icao.length()             ? f.operator_icao
                         :                                        f.operator_code;
    if (airline.length())
        drawTextLine(x, y + kReadLine1OffsetY, truncate(airline, maxChars), color, 1);

    const String flight = f.ident_iata.length() ? f.ident_iata : f.ident;
    if (flight.length())
        drawTextLine(x, y + kReadLine2OffsetY, truncate(flight, maxChars), color, 1);

    const String aircraft = aircraftLabel(f, maxChars);
    if (aircraft.length())
        drawTextLine(x, y + kReadLine3OffsetY, truncate(aircraft, maxChars), color, 1);
}

// Readable view: the two full-width airport rows below the logo.  The
// destination carries a right-pointing arrow so the two names cannot be
// confused; the origin is indented to match so they stay left-aligned.
void NeoMatrixDisplay::drawRouteNames(int16_t textY, const FlightInfo &f, uint16_t color)
{
    const int16_t x        = kInset + kArrowW + kArrowGap;
    const int     maxChars = (int)(_matrixWidth - kInset - x) / kCharW1;

    // Fall back name → IATA → ICAO so a row missing from the airport table
    // degrades to the detailed view's content instead of going blank.
    auto label = [](const AirportInfo &a) -> String {
        if (a.name.length())      return a.name;
        if (a.code_iata.length()) return a.code_iata;
        return a.code_icao;
    };

    const String origin = label(f.origin);
    const String dest   = label(f.destination);

    // No airports at all: say so, rather than leaving the two full-width rows empty.
    if (origin.length() == 0 && dest.length() == 0)
    {
        drawTextLine(kInset, textY + kReadOriginOffsetY, noRouteLabel(f), color, 1);
        return;
    }

    // Only one end known: the other row shows "?", as the short route does.
    drawTextLine(x, textY + kReadOriginOffsetY,
                 truncate(origin.length() ? origin : String("?"), maxChars), color, 1);

    // kDirectionArrows[2] is the east-pointing arrow — reused here as a
    // plain "to" marker, unrelated to the aircraft's bearing.
    drawDirectionArrow(kInset, textY + kReadDestOffsetY, 2, color);
    drawTextLine(x, textY + kReadDestOffsetY,
                 truncate(dest.length() ? dest : String("?"), maxChars), color, 1);
}

// Draw lines 4 & 5 (altitude/speed and heading/vspeed/distance) at the
// standard Y positions relative to textY.  Both full-card renders and
// in-place telemetry updates call this.
void NeoMatrixDisplay::drawTelemetryLines(int16_t textY, const FlightInfo &f)
{
    // Telemetry spans the full content width — including under the logo column
    const int16_t btX      = kInset;
    const int     btW      = _matrixWidth - 2 * kInset;
    const int16_t rightEdge = (int16_t)(_matrixWidth - kInset);

    const uint16_t color = panelColor(g_config.text_color_r,
                                      g_config.text_color_g,
                                      g_config.text_color_b);
    const uint16_t grey  = panelColor(100, 100, 100);

    const TelemetryLayout tl = activeTelemetryLayout();
    const bool   hasArrow = !isnan(f.bearing_deg);
    const int8_t sector   = hasArrow ? bearingToSector(f.bearing_deg) : 0;

    String distStr;
    if (!isnan(f.distance_km))
        distStr = formatDistanceMi(f.distance_km);
    const int distW = (int)distStr.length() * kCharW1;

    if (!tl.hasSecondRow)
    {
        // Readable view: one row only — altitude and speed on the left, with the
        // bearing arrow and distance sharing the right edge.  Heading and
        // vertical rate are dropped; they are the least human-readable values
        // on the card and the row budget is spent on airport names instead.
        //
        // Altitude and speed are the point of this row, so they are laid out
        // first and the decorations have to fit around them: a wide distance
        // (a large search radius puts three digits here) drops the arrow rather
        // than truncating the numbers.
        const int16_t rowY  = textY + tl.firstRowY;
        const String  line  = buildTelemetryLine1(f, /*compact=*/true);
        const int     textW = (int)line.length() * kCharW1;
        const int16_t limit = (int16_t)(btX + textW + kArrowGap);  // text's right edge

        int16_t cursor = rightEdge;
        if (distStr.length() && cursor - (int16_t)distW >= limit)
        {
            cursor -= (int16_t)distW;
            drawTextLine(cursor, rowY, distStr, grey, 1);
            cursor -= kArrowGap;
        }
        if (hasArrow && cursor - kArrowW >= limit)
        {
            cursor -= kArrowW;
            drawDirectionArrow(cursor, rowY, (uint8_t)sector, grey);
        }

        drawTextLine(btX, rowY, truncate(line, btW / kCharW1), color, 1);
        return;
    }

    // Line 4: Altitude  Speed  [bearing arrow right-aligned]
    const int  line4MaxW = btW - (hasArrow ? kArrowW + kArrowGap : 0);
    drawTextLine(btX, textY + kLine4OffsetY,
                 truncate(buildTelemetryLine1(f), line4MaxW / kCharW1), color, 1);
    if (hasArrow)
        drawDirectionArrow(rightEdge - kArrowW, textY + kLine4OffsetY,
                           (uint8_t)sector, grey);

    // Line 5: Heading*  VSpeed  [distance right-aligned]
    const int line5MaxW = btW - distW;
    drawTextLine(btX, textY + kLine5OffsetY,
                 truncate(buildTelemetryLine2(f), line5MaxW / kCharW1), color, 1);
    if (distStr.length())
        drawTextLine(rightEdge - (int16_t)distW,
                     textY + kLine5OffsetY, distStr, grey, 1);
}

// Clear only the telemetry rows and repaint them from fresh data.
// The rest of the card (logo, airline, route, aircraft) is untouched.
void NeoMatrixDisplay::updateTelemetryLines(const FlightInfo &f)
{
    const TelemetryLayout tl = activeTelemetryLayout();
    const int16_t textY = kInset + 1;
    const int16_t lineY = textY + tl.firstRowY;
    const int16_t lineH = tl.bandHeight;

    // Black out the telemetry band
    _matrix->fillRect(0, lineY, (int16_t)_matrixWidth, lineH, 0);

    // Restore the left/right border pixels within that band if border is on
    if (g_config.display_border)
    {
        const uint16_t white = panelColor(255, 255, 255);
        for (int16_t y = lineY; y < lineY + lineH; ++y)
        {
            _matrix->drawPixel(0, y, white);
            _matrix->drawPixel((int16_t)(_matrixWidth - 1), y, white);
        }
    }

    drawTelemetryLines(textY, f);
}

// ── Radar view ───────────────────────────────────────────────────────────────

void NeoMatrixDisplay::drawRadarScope(uint16_t ringColor)
{
    _matrix->drawCircle(kRadarCx, kRadarCy, kRadarR,           ringColor);
    _matrix->drawCircle(kRadarCx, kRadarCy, (kRadarR * 2) / 3, ringColor);
    _matrix->drawCircle(kRadarCx, kRadarCy,  kRadarR      / 3, ringColor);

    // Cross-hairs, broken either side of the middle so the origin pixel stays
    // distinguishable from the lines crossing it.
    for (int d = 4; d <= kRadarR; ++d)
    {
        _matrix->drawPixel(kRadarCx + d, kRadarCy, ringColor);
        _matrix->drawPixel(kRadarCx - d, kRadarCy, ringColor);
        _matrix->drawPixel(kRadarCx, kRadarCy + d, ringColor);
        _matrix->drawPixel(kRadarCx, kRadarCy - d, ringColor);
    }
}

void NeoMatrixDisplay::drawRadarLeader(int16_t x, int16_t y,
                                       float headingDeg, uint16_t color)
{
    // Heading is rotated into screen space the same way bearings are, so the
    // leader points where the aircraft is actually going as you face the wall.
    const float ang = relativeBearing(headingDeg) * (float)M_PI / 180.0f;
    const float dx  =  sinf(ang);
    const float dy  = -cosf(ang);

    for (int i = 1; i <= kRadarLeaderLen; ++i)
    {
        const int16_t px = (int16_t)lroundf((float)x + dx * (float)i);
        const int16_t py = (int16_t)lroundf((float)y + dy * (float)i);

        // Bounded by the scope's own square rather than its rim.  Clipping at
        // the rim instead would leave an aircraft at the edge of range with no
        // leader at all — and since anything beyond the radius is pinned to the
        // rim, those are the ones whose direction matters most.  A leader may
        // therefore overshoot the outer ring by a few pixels, which reads as a
        // track leaving the scope; it still cannot reach the detail column.
        if (px < 1 || px > kRadarScopeMax || py < 1 || py > kRadarScopeMax)
            break;

        _matrix->drawPixel(px, py, color);
    }
}

void NeoMatrixDisplay::drawRadarBlips(const std::vector<FlightInfo> &flights,
                                      const FlightInfo *selected,
                                      const RadarPalette &palette)
{
    const float range = (g_config.radius_km > 0.0) ? (float)g_config.radius_km : 1.0f;

    for (const FlightInfo &f : flights)
    {
        if (isnan(f.distance_km) || isnan(f.bearing_deg))
            continue;

        // Anything beyond the configured radius is pinned to the rim rather
        // than dropped.  A fetcher can return an aircraft a little outside the
        // search circle, and quietly losing it off the scope would read as a
        // bug rather than as the edge of range.
        float rel = (float)f.distance_km / range;
        if (rel > 1.0f) rel = 1.0f;

        const float   ang = relativeBearing((float)f.bearing_deg) * (float)M_PI / 180.0f;
        const float   rr  = rel * (float)kRadarR;
        const int16_t x   = (int16_t)lroundf((float)kRadarCx + rr * sinf(ang));
        const int16_t y   = (int16_t)lroundf((float)kRadarCy - rr * cosf(ang));

        // Category sets the colour; white overrides it for the aircraft the
        // detail column is describing, so that one is always the one to find.
        // Military keeps red even with a known owner (an official's government
        // aircraft can be both); otherwise a known owner makes it private.
        uint16_t c;
        if (&f == selected)                              c = palette.selected;
        else if (f.category == FLIGHT_CATEGORY_MILITARY) c = palette.military;
        else if (f.owner.length())                       c = palette.priv;
        else if (f.category == FLIGHT_CATEGORY_GA)       c = palette.ga;
        else                                             c = palette.airline;
        _matrix->drawPixel(x, y, c);

        if (!isnan(f.heading))
            drawRadarLeader(x, y, (float)f.heading, c);
    }
}

void NeoMatrixDisplay::drawRadarInfo(const FlightInfo *selected, uint16_t color)
{
    char buf[16];

    if (selected != nullptr)
    {
        // Top line: the flight's callsign — or, for a private aircraft, its owner in
        // place of it.  The owner is what identifies a private jet, and the column
        // has no airline row for it to go in, so it takes the flight number's place.
        const String top = selected->owner.length()
                         ? fitOwner(selected->owner, 10)
                         : selected->ident;
        drawTextLine(kRadarInfoX, kRadarIdentY, truncate(top, 10), color);

        const String type = selected->aircraft_code.length()
                          ? selected->aircraft_code
                          : selected->operator_icao;
        drawTextLine(kRadarInfoX, kRadarTypeY, truncate(type, 10), color);

        // Route completes the identity group: the route where there is one,
        // otherwise Military / Private / "No route".
        drawTextLine(kRadarInfoX, kRadarRouteY, truncate(routeOrCategory(*selected), 10), color);

        // Miles and a comma-separated altitude, the same as the card views.
        if (!isnan(selected->distance_km))
            drawTextLine(kRadarInfoX, kRadarDistY,
                         formatDistanceMi(selected->distance_km), color);

        if (!isnan(selected->baro_altitude))
            drawTextLine(kRadarInfoX, kRadarAltY,
                         formatAltitudeFt(selected->baro_altitude), color);
        if (!isnan(selected->velocity))
        {
            snprintf(buf, sizeof(buf), "%ldkt", lround(selected->velocity));
            drawTextLine(kRadarInfoX, kRadarSpdY, String(buf), color);
        }
    }
}

void NeoMatrixDisplay::displayRadar(const std::vector<FlightInfo> &flights,
                                    const FlightInfo *selected)
{
    const uint16_t color = panelColor(g_config.text_color_r,
                                      g_config.text_color_g,
                                      g_config.text_color_b);
    const uint16_t white = panelColor(255, 255, 255);
    const uint16_t green = panelColor(kRadarGreenR, kRadarGreenG, kRadarGreenB);

    RadarPalette palette;
    palette.airline  = green;
    palette.military = panelColor(kRadarMilR, kRadarMilG, kRadarMilB);
    palette.ga       = panelColor(kRadarGaR,  kRadarGaG,  kRadarGaB);
    palette.priv     = panelColor(kRadarPrivR, kRadarPrivG, kRadarPrivB);
    palette.selected = white;
    // Rings sit behind the blips, so they are drawn at a third intensity:
    // bright enough to read the ranges off, dim enough not to hide an
    // aircraft sitting on one.
    const uint16_t ring  = panelColor(kRadarGreenR / 3,
                                      kRadarGreenG / 3,
                                      kRadarGreenB / 3);

    _matrix->fillScreen(0);
    if (g_config.display_border)
        drawOuterBorder(white);

    drawRadarScope(ring);
    _matrix->drawPixel(kRadarCx, kRadarCy, white);   // you are here

    // `selected` is chosen by displayFlights() from the filtered list; the
    // scope itself plots every aircraft regardless.
    drawRadarBlips(flights, selected, palette);
    drawRadarInfo(selected, color);
}

void NeoMatrixDisplay::displaySingleFlightCard(const FlightInfo &f)
{
    const uint16_t color = panelColor(g_config.text_color_r,
                                      g_config.text_color_g,
                                      g_config.text_color_b);
    const uint16_t white = panelColor(255, 255, 255);

    if (g_config.display_border)
        drawOuterBorder(white);

    const int16_t textY = kInset + 1;  // 1px top pad within content area

    // Logo/icon: in the detailed view it is centred against the 41px top text
    // block; in the readable view the three 8px rows beside it are centred
    // against the logo instead, so the logo sits flush with the content top.
    const int16_t topBlockH = kLine3OffsetY + kCharH2;  // 41px
    const int16_t iconY     = readableView()
                            ? textY
                            : textY + (topBlockH - (int16_t)AirlineLogo::HEIGHT) / 2;

    if (!f.airline_logo_rgb565.empty())
        drawLogo(kInset, iconY, f.airline_logo_rgb565);
    else
        drawAirplaneIcon(kInset, iconY, panelColor(0, 100, 255));

    // Text in the right column
    const int cW = _matrixWidth - 2 * kInset;
    if (readableView())
    {
        drawFlightTextReadable(kInset + kLogoColW, textY, cW - kLogoColW, f, color);
        drawRouteNames(textY, f, color);
        drawTelemetryLines(textY, f);
    }
    else
    {
        drawFlightText(kInset + kLogoColW, textY, cW - kLogoColW, f, color);
    }
}

void NeoMatrixDisplay::displayFlights(const std::vector<FlightInfo> &flights)
{
    if (_matrix == nullptr)
        return;

    // Apply brightness — respects night mode schedule when enabled
    uint8_t targetBrightness = effectiveBrightness();
    if (targetBrightness != _lastBrightness)
    {
        _lastBrightness = targetBrightness;
        _matrix->setBrightness8(targetBrightness);
    }

    // Apply 180° flip changes from web UI — triggers a full redraw
    if (g_config.display_flip != _lastFlip)
    {
        _lastFlip = g_config.display_flip;
        _matrix->setRotation(g_config.display_flip ? 2 : 0);
        _needsFullRedraw = true;
        _needsTelemetryUpdate = false;
    }

    // Apply view changes from the web UI.  Without this the old layout stays on
    // screen until the next cycle advance, and a telemetry-only repaint would
    // clear the new view's band using the old view's geometry.
    if (g_config.display_view != _lastView)
    {
        _lastView = g_config.display_view;
        _needsFullRedraw = true;
        _needsTelemetryUpdate = false;
    }

    // Which aircraft the cards and the radar detail column may describe, as
    // indices into `flights`.  The radar scope plots the whole list regardless;
    // this only narrows what is talked about.  `flights` arrives sorted nearest
    // first and filtering preserves that, so nearest-only is the first entry.
    const uint8_t filterKey = (uint8_t)((g_config.show_military         ? 1 : 0) |
                                        (g_config.show_ga               ? 2 : 0) |
                                        (g_config.display_nearest_only  ? 4 : 0));
    if (filterKey != _lastFilterKey)
    {
        // A setting changed in the web UI: redraw now, not at the next advance.
        _lastFilterKey        = filterKey;
        _needsFullRedraw      = true;
        _needsTelemetryUpdate = false;
    }

    _shown.clear();
    for (size_t i = 0; i < flights.size(); ++i)
        if (isDisplayable(flights[i]))
            _shown.push_back(i);
    if (g_config.display_nearest_only && _shown.size() > 1)
        _shown.resize(1);

    if (!_shown.empty())
    {
        const unsigned long now        = millis();
        const unsigned long intervalMs = g_config.display_cycle_seconds * 1000UL;

        // Advance to the next flight when the cycle timer expires.
        // This triggers a full redraw, not just a telemetry refresh.
        if (_shown.size() > 1 && now - _lastCycleMs >= intervalMs)
        {
            _lastCycleMs        = now;
            _currentFlightIndex = (_currentFlightIndex + 1) % _shown.size();
            _needsFullRedraw    = true;
            _needsTelemetryUpdate = false;
        }
        else if (_shown.size() == 1)
        {
            _currentFlightIndex = 0;
        }

        // Guard against the list shrinking while an index is live
        if (_currentFlightIndex >= _shown.size())
        {
            _currentFlightIndex = 0;
            _needsFullRedraw    = true;
            _needsTelemetryUpdate = false;
        }
    }

    const FlightInfo *current = nullptr;
    _currentSourceIndex = kNoFlight;
    if (!_shown.empty())
    {
        _currentSourceIndex = _shown[_currentFlightIndex];
        current = &flights[_currentSourceIndex];
    }

    // Nothing to look at: show the weather, or the time, instead of a blank panel.
    // Weather is the default; with it switched off in the config, or when there is no
    // observation to show yet, it is the local time — once the clock is known.  If
    // neither is available the views below draw what they always did ("..." or an
    // empty radar scope).  Checked before the views because it replaces the radar's
    // empty-scope case.  The first paint after the screen changes is a full redraw, so
    // no layout is ever drawn over another.
    IdleScreen idle = IdleScreen::None;
    struct tm  localNow;
    const bool haveTime = currentLocalTime(localNow);
    if (noFlightsVisible(flights))
    {
        if (g_config.show_weather && _hasWeather) idle = IdleScreen::Weather;
        else if (haveTime)                        idle = IdleScreen::Clock;
    }
    if (idle != _idleScreen)
    {
        _idleScreen           = idle;
        _needsFullRedraw      = true;
        _needsTelemetryUpdate = false;
        _renderedMinute       = -1;
    }
    if (idle == IdleScreen::Weather)
    {
        // New flight data (invalidate()) changes nothing here; only a new
        // observation, a view/flip/brightness change, or the switch above does.
        if (_needsFullRedraw || _weatherVersion != _renderedWeatherVersion)
        {
            _needsFullRedraw         = false;
            _renderedWeatherVersion  = _weatherVersion;
            _renderedCallsign        = "";
            displayWeather();
        }
        _needsTelemetryUpdate = false;
        return;
    }
    if (idle == IdleScreen::Clock)
    {
        // Repaint when the minute turns, not every second: the digits do not change.
        if (_needsFullRedraw || localNow.tm_min != _renderedMinute)
        {
            _needsFullRedraw  = false;
            _renderedMinute   = localNow.tm_min;
            _renderedCallsign = "";
            displayClock(localNow);
        }
        _needsTelemetryUpdate = false;
        return;
    }

    // The radar shows every aircraft at once, so new data moves blips all over
    // the scope — there is no two-line telemetry repaint to make, and both
    // triggers mean the same thing: draw it again.  It also draws when there is
    // nothing to describe, since an empty or all-filtered scope still answers
    // "is anything up there?".
    if (radarView())
    {
        if (_needsFullRedraw || _needsTelemetryUpdate)
        {
            _needsFullRedraw      = false;
            _needsTelemetryUpdate = false;
            _renderedCallsign     = current ? current->ident : String();
            displayRadar(flights, current);
        }
        return;
    }

    if (current == nullptr)
    {
        if (_needsFullRedraw || _needsTelemetryUpdate)
        {
            _needsFullRedraw    = false;
            _needsTelemetryUpdate = false;
            _renderedCallsign   = "";
            displayLoadingScreen();
        }
        return;
    }

    const FlightInfo &f = *current;

    // If the flight identity at the current slot changed (e.g. a plane
    // left range and a new one took its position), upgrade to a full redraw
    // so the logo and route block reflects the new aircraft.
    if (_needsTelemetryUpdate && f.ident != _renderedCallsign)
    {
        _needsFullRedraw    = true;
        _needsTelemetryUpdate = false;
    }

    if (_needsFullRedraw)
    {
        _needsFullRedraw    = false;
        _needsTelemetryUpdate = false;
        _renderedCallsign   = f.ident;
        _matrix->fillScreen(0);
        displaySingleFlightCard(f);
    }
    else if (_needsTelemetryUpdate)
    {
        // New data arrived but the same flight card is showing — update
        // only the two telemetry lines without touching the rest of the card.
        _needsTelemetryUpdate = false;
        updateTelemetryLines(f);
    }
}

void NeoMatrixDisplay::displayLoadingScreen()
{
    if (_matrix == nullptr)
        return;

    _matrix->fillScreen(0);

    if (g_config.display_border)
    {
        const uint16_t borderColor = panelColor(255, 255, 255);
        drawOuterBorder(borderColor);
    }

    const String loadingText = "...";
    const int textWidth = loadingText.length() * kCharW1;
    const int16_t x = (_matrixWidth  - textWidth) / 2;
    const int16_t y = (_matrixHeight - kCharH1)   / 2 - 2;

    const uint16_t textColor = panelColor(g_config.text_color_r,
                                          g_config.text_color_g,
                                          g_config.text_color_b);
    drawTextLine(x, y, loadingText, textColor, 1);
}

// Colour of the flight category, as aviation charts draw it.
static void categoryColor(Metar::Category c, uint8_t &r, uint8_t &g, uint8_t &b)
{
    switch (c)
    {
        case Metar::Category::VFR:  r = 0;   g = 255; b = 0;   break;   // green
        case Metar::Category::MVFR: r = 40;  g = 140; b = 255; break;   // blue — lifted from pure blue, which is too dim at 8 px text
        case Metar::Category::IFR:  r = 255; g = 0;   b = 0;   break;   // red
        case Metar::Category::LIFR: r = 255; g = 0;   b = 255; break;   // magenta
        default:                    r = g = b = 160;           break;
    }
}

// Wind has no flight category, so it gets its own green-to-red scale.
static void windColor(Metar::WindLevel l, uint8_t &r, uint8_t &g, uint8_t &b)
{
    switch (l)
    {
        case Metar::WindLevel::Low:     r = 0;   g = 255; b = 0; break;   // green
        case Metar::WindLevel::Caution: r = 255; g = 210; b = 0; break;   // yellow
        case Metar::WindLevel::High:    r = 255; g = 110; b = 0; break;   // orange
        case Metar::WindLevel::Severe:  r = 255; g = 0;   b = 0; break;   // red
        default:                        r = g = b = 255;         break;
    }
}

void NeoMatrixDisplay::displayWeather()
{
    if (_matrix == nullptr)
        return;

    const Metar::Observation &w = _weather;
    const uint16_t text = panelColor(g_config.text_color_r,
                                     g_config.text_color_g,
                                     g_config.text_color_b);
    _matrix->fillScreen(0);
    if (g_config.display_border)
        drawOuterBorder(panelColor(255, 255, 255));

    // Header: station on the left, flight category on the right, both size 2.
    const int16_t left = kInset + 1;
    drawTextLine(left, kInset, String(w.icao), text, 2);
    const char *cat = Metar::categoryName(w.category);
    if (*cat)
    {
        uint8_t r, g, b;
        categoryColor(w.category, r, g, b);
        const int16_t cw = (int16_t)strlen(cat) * kCharW2;
        drawTextLine(_matrixWidth - kInset - 1 - cw, kInset, String(cat), panelColor(r, g, b), 2);
    }

    // Body: one reading per row, skipping any the station did not report so the
    // rows stay packed rather than leaving holes.
    static constexpr int kBodyY   = 19;
    static constexpr int kRowStep = 9;
    const int maxCols = (_matrixWidth - 2 * kInset) / kCharW1;

    char     lines[5][32];
    uint16_t colors[5];
    int      n = 0;
    char wind[32], vis[32], sky[32], ceiling[32], tp[32];
    Metar::formatWind(w, wind, sizeof wind);
    Metar::formatVisibility(w, vis, sizeof vis);
    Metar::formatSky(w, sky, sizeof sky);
    Metar::formatCeiling(w, ceiling, sizeof ceiling);
    Metar::formatTempPressure(w, tp, sizeof tp);

    // Wind, visibility and ceiling are coloured by how much they matter (see MetarFeed.h
    // for the boundaries): visibility and ceiling in the flight-category colours the
    // header uses, wind on its own green-to-red scale.  Everything else keeps the
    // user's text colour.
    uint8_t r, g, b;
    auto categoryColour = [&](Metar::Category c) {
        if (c == Metar::Category::Unknown) return text;
        categoryColor(c, r, g, b);
        return panelColor(r, g, b);
    };

    if (wind[0])
    {
        windColor(Metar::windLevel(w), r, g, b);
        colors[n] = Metar::windLevel(w) == Metar::WindLevel::None ? text : panelColor(r, g, b);
        snprintf(lines[n++], sizeof lines[0], "%s", wind);
    }
    if (vis[0])
    {
        // Present weather rides on the visibility row: "Vis 1100m -DZ BR".
        colors[n] = categoryColour(Metar::visibilityCategory(w));
        if (w.wx[0]) snprintf(lines[n++], sizeof lines[0], "%s %s", vis, w.wx);
        else         snprintf(lines[n++], sizeof lines[0], "%s", vis);
    }
    else if (w.wx[0])
    {
        colors[n] = text;
        snprintf(lines[n++], sizeof lines[0], "%s", w.wx);
    }
    if (sky[0])
    {
        colors[n] = text;
        snprintf(lines[n++], sizeof lines[0], "%s", sky);
    }
    if (ceiling[0])
    {
        colors[n] = categoryColour(Metar::ceilingCategory(w));
        snprintf(lines[n++], sizeof lines[0], "%s", ceiling);
    }

    // Last row: temperature, pressure, and when the observation was made.  The time is
    // UTC, as a METAR gives it, and turns red when old enough that the weather outside
    // may no longer be what is shown.
    char zulu[8] = "";
    bool stale   = false;
    if (w.obsTime > 0)
    {
        const time_t t = (time_t)w.obsTime;
        struct tm tmv;
        if (gmtime_r(&t, &tmv))
            snprintf(zulu, sizeof zulu, "%02d%02dZ", tmv.tm_hour, tmv.tm_min);
        const time_t nowT = time(nullptr);
        // Before NTP has synced the clock reads 1970; that says nothing about staleness.
        stale = nowT > 1600000000 &&
                (uint32_t)(nowT - t) > TimingConfiguration::METAR_STALE_SECONDS;
    }

    for (int i = 0; i < n; ++i)
        drawTextLine(left, kBodyY + i * kRowStep, truncate(String(lines[i]), maxCols), colors[i], 1);

    const int16_t lastY = kBodyY + n * kRowStep;
    int16_t       x     = left;
    if (tp[0])
    {
        drawTextLine(x, lastY, String(tp), text, 1);
        x += ((int16_t)strlen(tp) + 1) * kCharW1;
    }
    if (zulu[0] && x + (int16_t)strlen(zulu) * kCharW1 <= _matrixWidth - kInset)
        drawTextLine(x, lastY, String(zulu), stale ? panelColor(255, 0, 0) : text, 1);
}

void NeoMatrixDisplay::displayClock(const struct tm &now)
{
    if (_matrix == nullptr)
        return;

    _matrix->fillScreen(0);
    if (g_config.display_border)
        drawOuterBorder(panelColor(255, 255, 255));

    char text[8];
    snprintf(text, sizeof text, "%02d:%02d", now.tm_hour, now.tm_min);

    // Largest size whose five glyphs fit.  The built-in font is 5 px wide plus 1 px
    // of spacing at size 1, and the last glyph's spacing is blank, so the visible
    // width is 5 * 6 * size - size.
    uint8_t size = 4;
    while (size > 1 && (5 * 6 * size - size > _matrixWidth - 2 * kInset ||
                        8 * size > _matrixHeight - 2 * kInset))
        --size;
    const int16_t w = 5 * 6 * size - size;
    const int16_t h = 8 * size;
    drawTextLine((_matrixWidth - w) / 2, (_matrixHeight - h) / 2, String(text),
                 panelColor(g_config.text_color_r, g_config.text_color_g, g_config.text_color_b),
                 size);
}

void NeoMatrixDisplay::displayMessage(const String &message)
{
    if (_matrix == nullptr)
        return;

    _matrix->fillScreen(0);

    const uint16_t textColor = panelColor(g_config.text_color_r,
                                          g_config.text_color_g,
                                          g_config.text_color_b);
    const int maxCols = _matrixWidth / kCharW1;
    const int16_t y   = (_matrixHeight - kCharH1) / 2;
    drawTextLine(0, y, truncate(message, maxCols), textColor, 1);
}

void NeoMatrixDisplay::showLoading()
{
    displayLoadingScreen();
}
