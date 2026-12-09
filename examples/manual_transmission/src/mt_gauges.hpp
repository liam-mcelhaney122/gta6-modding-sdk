// Manual transmission: tachometer and speedometer geometry, as pure functions that build a list of draw commands.
// The plugin replays the list through g6_ui_draw_api (one command = one draw call), so the geometry is tested without
// a renderer and the mock transcript shows exactly these commands.
//
// The design is gauges/gauges.js: every size is a fraction of the gauge radius R (TACH_GEOMETRY, DIAL_GEOMETRY),
// angles in degrees with 0 up and clockwise positive, colours COLORS, italic = a SKEW_DEG (-12 deg) shear about the
// text baseline. The big italic digits (gear, speed readouts) are drawn as sheared seven-segment polygons, the gear
// letters N and R as sheared strokes: the overlay's bitmap font cannot be sheared and goes soft when scaled.
#pragma once
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace mt::gauge {

inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
inline constexpr double kKmhPerMph = 1.609344;
inline constexpr double kSkewDeg = -12.0;   // SKEW_DEG

// gauges.js TACH_GEOMETRY (style A: open arc, 240 deg) and DIAL_GEOMETRY (style B: round, 270 deg)
struct TachGeometry {
    double startDeg = -150, sweepDeg = 240, endDeg = 90;
    double arcRadius = 0.95, arcStroke = 0.03, redlineStroke = 0.055;
    double tickOuter = 0.90, tickMajorInner = 0.82, tickMinorInner = 0.86, tickMajorWidth = 0.012, tickMinorWidth = 0.006;
    double labelRadius = 0.74, labelFont = 0.12;
    double needleInner = 0.57, needleOuter = 0.97, needleHalfWidthInner = 0.006, needleHalfWidthOuter = 0.022;
    double gearCircleRadius = 0.23, gearCircleStroke = 0.014, gearFont = 0.36;
    double digitCx = 0.30, digitCy = 0.63, digitWidth = 1.10, digitFont = 0.85;
    int digitCells = 3;
    double unitX = 0.95, unitY = 0.20, unitFont = 0.20;
    double shiftX = 0, shiftY = -0.45, shiftRadius = 0.045, shiftGlowRadius = 0.10, shiftOffOpacity = 0.18, shiftGlowOpacity = 0.35;
    double faceRadius = 1.04;
};
struct DialGeometry {
    double startDeg = -135, sweepDeg = 270, endDeg = 135;
    double progressRadius = 0.94, progressStroke = 0.045, trackStroke = 0.012;
    double tickOuter = 0.86, tickMajorInner = 0.78, tickMinorInner = 0.82, tickMajorWidth = 0.010, tickMinorWidth = 0.005;
    double labelRadius = 0.67, labelFont = 0.105;
    double needleInner = 0.44, needleOuter = 0.90, needleHalfWidthInner = 0.006, needleHalfWidthOuter = 0.010;
    double centerCircleRadius = 0.44, centerCircleStroke = 0.016;
    double numberFont = 0.42, numberY = 0.0;
    double unitX = 0, unitY = 0.66, unitFont = 0.11;
    double nameX = 0, nameY = 0.89, nameFont = 0.13;
    double faceRadius = 1.04;
};
inline constexpr TachGeometry kTach{};
inline constexpr DialGeometry kDial{};

// colours (COLORS), packed like G6_UI_RGBA: r in bits 0-7 ... a in 24-31
std::uint32_t rgba(int r, int g, int b, int a);
std::uint32_t with_alpha(std::uint32_t c, double alpha);
std::uint32_t from_settings_rgba(std::uint32_t rrggbbaa);   // a settings colour 0xRRGGBBAA -> the draw packing
inline const std::uint32_t kFace = 0x2E1F1Au | (230u << 24);      // #1a1f2e, 0.9
inline const std::uint32_t kGrey = 0x6A5F5Au | (255u << 24);      // #5a5f6a
inline const std::uint32_t kWhite = 0xF2F2F2u | (255u << 24);     // #f2f2f2
inline const std::uint32_t kMagenta = 0x872DFFu | (255u << 24);   // #ff2d87

// ---- gauges.js pure functions
double value_to_angle(double value, double min, double max, double sweep_start, double sweep_end);
struct Point { double x, y; };
Point polar(double cx, double cy, double r, double angle_deg);   // angle 0 = up, clockwise positive, y down
double to_screen_radians(double angle_deg);                      // the draw API's angle (0 = +x, clockwise)
struct Tick { double value, angle; bool major; };
std::vector<Tick> tick_layout(double min, double max, double major_step, double minor_step, double s0, double s1);
struct SpeedSplit { std::string dim, bright; };
SpeedSplit split_speed(double value, int cells);                 // 67 -> {"0","67"}; NaN/negative -> 0; capped
// the 4 corners of the tapered needle pointing up, as offsets from the centre in units of R
std::vector<Point> needle_polygon(double inner, double outer, double half_inner, double half_outer);
// x offset of a point `dy` above the baseline under the italic shear (positive dy = up): x += tan(12 deg) * dy
double shear_dx(double dy);

// ---- scales from the car (readings), defaults otherwise
struct TachScale { double max_rpm, redline_rpm, major, minor; };
TachScale tach_scale(double redline_rpm, double rev_limit_rpm);   // NaN = unknown -> 9000 / 7500
struct SpeedScale { double max, major, minor; bool mph; };
SpeedScale speed_scale(double top_speed_mps, bool mph);           // NaN = unknown -> 320 km/h / 200 mph

// ---- layout: the tachometer left of the smaller speedometer, lower right
struct Layout {
    double u;                               // 1 at 1080p and gauge_scale 1
    double tach_cx, tach_cy, tach_r;        // pixel centre and radius R
    double speedo_cx, speedo_cy, speedo_r;
};
Layout layout(double display_w, double display_h, double dpi_scale, double gauge_scale);

// ---- draw commands
enum class Kind : std::uint8_t { CircleFilled, Circle, Arc, Line, Text, ConvexPoly, Polyline };
inline constexpr std::uint32_t kAlignCenterMiddle = 0x1u | 0x4u;   // G6_UI_ALIGN_*
inline constexpr std::uint32_t kAlignRightMiddle = 0x2u | 0x4u;
inline constexpr std::uint32_t kAlignLeftBottom = 0x0u | 0x8u;

struct Cmd {
    explicit Cmd(Kind k) : kind(k) {}
    Kind kind;
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // centre / line ends
    double r0 = 0;                          // radius
    double a0 = 0, a1 = 0;                  // arc angles (screen radians)
    double width = 0;                       // line / outline thickness; text size
    std::uint32_t color = 0;
    std::uint32_t align = 0;
    std::string text;
    std::vector<Point> points;
};

// Sheared (italic) vector glyphs: '0'-'9', '-', 'N', 'R'. (x, baseline) is the glyph box's bottom left; h the glyph
// height, w its width. Other characters draw nothing. Returns the number of commands added.
int glyph(std::vector<Cmd>& out, char c, double x, double baseline, double w, double h, std::uint32_t color);
// A string of such glyphs centred on (cx, cy) in `cells` equal cells across `width` (or its own width when cells 0).
void glyph_text(std::vector<Cmd>& out, const std::string& s, double cx, double cy, double height, double width, int cells,
                std::uint32_t color, std::uint32_t dim_color = 0, size_t dim_count = 0);

struct HudView {
    double rpm = 0;
    bool have_rpm = false;                   // false: the needle rests at 0
    double redline_rpm = kNaN, rev_limit_rpm = kNaN;
    std::string gear = "-";
    bool shift_light = false;
    double speed_mps = kNaN;                 // NaN = unknown ("---")
    double top_speed_mps = kNaN;
    bool mph = false;
    std::uint32_t needle = kWhite;           // draw packing (needle_color)
    std::string message;                     // one line above the gauges ("" = none)
};

void build_tachometer(std::vector<Cmd>& out, const HudView& v, double cx, double cy, double r);
void build_speedometer(std::vector<Cmd>& out, const HudView& v, double cx, double cy, double r);
std::vector<Cmd> build_hud(const HudView& v, const Layout& l);

}  // namespace mt::gauge
