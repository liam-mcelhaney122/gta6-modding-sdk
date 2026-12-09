// Manual transmission: gauge geometry and draw lists (mt_gauges.hpp). No SDK calls.
#include "mt_gauges.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mt::gauge {

namespace {
constexpr double kPi = 3.14159265358979323846;

std::string label(double v) {
    char b[32];
    if (std::fabs(v - std::round(v)) < 1e-9) std::snprintf(b, sizeof b, "%.0f", std::round(v));
    else std::snprintf(b, sizeof b, "%.1f", v);
    return b;
}

void push_circle(std::vector<Cmd>& out, Kind k, double cx, double cy, double r, std::uint32_t c, double w = 0) {
    Cmd m(k);
    m.x0 = cx; m.y0 = cy; m.r0 = r; m.color = c; m.width = w;
    out.push_back(std::move(m));
}
void push_arc(std::vector<Cmd>& out, double cx, double cy, double r, double deg0, double deg1, std::uint32_t c, double w) {
    if (!(deg1 - deg0 > 0.05)) return;   // gauges.js arcPath: a zero-length arc draws nothing
    Cmd m(Kind::Arc);
    m.x0 = cx; m.y0 = cy; m.r0 = r; m.a0 = to_screen_radians(deg0); m.a1 = to_screen_radians(deg1); m.color = c; m.width = w;
    out.push_back(std::move(m));
}
void push_line(std::vector<Cmd>& out, Point a, Point b, std::uint32_t c, double w) {
    Cmd m(Kind::Line);
    m.x0 = a.x; m.y0 = a.y; m.x1 = b.x; m.y1 = b.y; m.color = c; m.width = w;
    out.push_back(std::move(m));
}
void push_text(std::vector<Cmd>& out, double x, double y, double size, std::uint32_t c, std::uint32_t align, std::string s) {
    Cmd m(Kind::Text);
    m.x0 = x; m.y0 = y; m.width = size; m.color = c; m.align = align; m.text = std::move(s);
    out.push_back(std::move(m));
}
void push_poly(std::vector<Cmd>& out, std::vector<Point> pts, std::uint32_t c) {
    Cmd m(Kind::ConvexPoly);
    m.points = std::move(pts);
    m.color = c;
    out.push_back(std::move(m));
}
void push_needle(std::vector<Cmd>& out, double cx, double cy, double r, double deg, double inner, double outer, double hi,
                 double ho, std::uint32_t c) {
    const double a = deg * kPi / 180.0, cs = std::cos(a), sn = std::sin(a);
    std::vector<Point> pts;
    for (const Point& p : needle_polygon(inner, outer, hi, ho))   // rotate clockwise by deg (SVG rotate)
        pts.push_back({ cx + (p.x * cs - p.y * sn) * r, cy + (p.x * sn + p.y * cs) * r });
    push_poly(out, std::move(pts), c);
}

// seven segments: A top, B upper right, C lower right, D bottom, E lower left, F upper left, G middle
constexpr unsigned char kSeg[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };   // bit 0 = A ... 6 = G
}  // namespace

std::uint32_t rgba(int r, int g, int b, int a) {
    return static_cast<std::uint32_t>(r & 0xFF) | (static_cast<std::uint32_t>(g & 0xFF) << 8) |
           (static_cast<std::uint32_t>(b & 0xFF) << 16) | (static_cast<std::uint32_t>(a & 0xFF) << 24);
}
std::uint32_t with_alpha(std::uint32_t c, double alpha) {
    const double a = std::clamp(std::isfinite(alpha) ? alpha : 1.0, 0.0, 1.0) * static_cast<double>(c >> 24);
    return (c & 0x00FFFFFFu) | (static_cast<std::uint32_t>(std::lround(a)) << 24);
}
std::uint32_t from_settings_rgba(std::uint32_t c) {
    return rgba(static_cast<int>(c >> 24), static_cast<int>(c >> 16), static_cast<int>(c >> 8), static_cast<int>(c));
}

double value_to_angle(double value, double min, double max, double s0, double s1) {
    if (!std::isfinite(min)) min = 0;
    if (!std::isfinite(max)) max = 1;
    if (!std::isfinite(value) || !(max > min)) return s0;
    return s0 + std::clamp((value - min) / (max - min), 0.0, 1.0) * (s1 - s0);
}

Point polar(double cx, double cy, double r, double angle_deg) {
    const double a = angle_deg * kPi / 180.0;
    return { cx + r * std::sin(a), cy - r * std::cos(a) };
}

double to_screen_radians(double angle_deg) { return (angle_deg - 90.0) * kPi / 180.0; }

std::vector<Tick> tick_layout(double min, double max, double major_step, double minor_step, double s0, double s1) {
    std::vector<Tick> out;
    if (!std::isfinite(min) || !std::isfinite(max) || !(max > min)) return out;
    const double eps = 1e-9;
    if (major_step > 0 && (max - min) / major_step < 10000)
        for (int i = 0;; ++i) {
            const double v = min + i * major_step;
            if (v > max + eps) break;
            out.push_back({ v, value_to_angle(v, min, max, s0, s1), true });
        }
    if (minor_step > 0 && (max - min) / minor_step < 10000)
        for (int i = 0;; ++i) {
            const double v = min + i * minor_step;
            if (v > max + eps) break;
            if (major_step > 0) {
                const double q = (v - min) / major_step;
                if (std::fabs(q - std::round(q)) < 1e-6) continue;
            }
            out.push_back({ v, value_to_angle(v, min, max, s0, s1), false });
        }
    std::stable_sort(out.begin(), out.end(), [](const Tick& a, const Tick& b) { return a.value < b.value; });
    return out;
}

SpeedSplit split_speed(double value, int cells) {
    const int width = cells > 0 ? std::min(cells, 9) : 3;
    long long cap = 1;
    for (int i = 0; i < width; ++i) cap *= 10;
    --cap;
    long long n = std::isfinite(value) ? std::llround(value) : 0;
    n = std::clamp<long long>(n, 0, cap);
    SpeedSplit s;
    s.bright = std::to_string(n);
    s.dim.assign(static_cast<size_t>(width) - std::min<size_t>(s.bright.size(), static_cast<size_t>(width)), '0');
    return s;
}

std::vector<Point> needle_polygon(double inner, double outer, double hi, double ho) {
    return { { -hi, -inner }, { -ho, -outer }, { ho, -outer }, { hi, -inner } };
}

double shear_dx(double dy) { return std::tan(-kSkewDeg * kPi / 180.0) * dy; }

TachScale tach_scale(double redline_rpm, double rev_limit_rpm) {
    const bool lim_ok = std::isfinite(rev_limit_rpm) && rev_limit_rpm > 0;
    const bool red_ok = std::isfinite(redline_rpm) && redline_rpm > 0;
    if (!lim_ok && !red_ok) return { 9000, 7500, 1000, 500 };
    const double top = lim_ok ? rev_limit_rpm : redline_rpm;
    const double max = std::clamp(std::ceil(top * 1.1 / 1000.0) * 1000.0, 4000.0, 20000.0);
    const double red = std::min(red_ok ? redline_rpm : top, max);
    return max > 10000 ? TachScale{ max, red, 2000, 1000 } : TachScale{ max, red, 1000, 500 };
}

SpeedScale speed_scale(double top_speed_mps, bool mph) {
    const bool ok = std::isfinite(top_speed_mps) && top_speed_mps > 0;
    if (mph) {
        const double max = ok ? std::clamp(std::ceil(top_speed_mps * 3.6 / kKmhPerMph * 1.1 / 20.0) * 20.0, 80.0, 260.0) : 200.0;
        return { max, 20, 10, true };
    }
    const double max = ok ? std::clamp(std::ceil(top_speed_mps * 3.6 * 1.1 / 40.0) * 40.0, 120.0, 400.0) : 320.0;
    return { max, 40, 20, false };
}

Layout layout(double w, double h, double dpi, double gauge_scale) {
    if (!std::isfinite(w) || w < 1) w = 1920;
    if (!std::isfinite(h) || h < 1) h = 1080;
    if (!std::isfinite(dpi) || dpi <= 0) dpi = 1;
    if (!std::isfinite(gauge_scale) || gauge_scale <= 0) gauge_scale = 1;
    // resolution scaling (1 at 1080p); the DPI only sets a floor for readability
    double u = gauge_scale * std::max(h / 1080.0, 0.5 * dpi);
    // at u = 1: the tachometer R = 116 px (gauges.js: 256 px for a 220-unit view box), the speedometer R = 80 px,
    // 24 px margins, 16 px between them: 2*1.1*116 + 2*1.1*80 + 16 + 24 = 471 px wide. At most 60 % of the screen.
    u = std::min({ u, 0.6 * w / 471.0, 0.5 * h / (2.2 * 116.0 + 24.0) });
    Layout l{};
    l.u = u;
    l.tach_r = 116.0 * u;
    l.speedo_r = 80.0 * u;
    const double m = 24.0 * u;
    l.speedo_cx = w - m - 1.1 * l.speedo_r;
    l.speedo_cy = h - m - 1.1 * l.speedo_r;
    l.tach_cx = l.speedo_cx - 1.1 * l.speedo_r - 16.0 * u - 1.1 * l.tach_r;
    l.tach_cy = h - m - 1.1 * l.tach_r;
    return l;
}

int glyph(std::vector<Cmd>& out, char c, double x, double base, double w, double h, std::uint32_t color) {
    const double t = std::max(1.0, 0.16 * w);   // stroke
    const double g = 0.12 * t;                   // gap between segments
    const size_t before = out.size();
    // a point of the upright box (u right from x, v up from the baseline), sheared
    auto P = [&](double u, double v) { return Point{ x + u + shear_dx(v), base - v }; };
    auto hseg = [&](double v) {   // horizontal segment centred at height v
        const double a = t / 2 + g, b = w - t / 2 - g;
        push_poly(out, { P(a, v), P(a + t / 2, v + t / 2), P(b - t / 2, v + t / 2), P(b, v), P(b - t / 2, v - t / 2), P(a + t / 2, v - t / 2) },
                  color);
    };
    auto vseg = [&](double u, double v0, double v1) {   // vertical segment centred at u, from v0 up to v1
        const double a = v0 + g, b = v1 - g;
        push_poly(out, { P(u, a), P(u + t / 2, a + t / 2), P(u + t / 2, b - t / 2), P(u, b), P(u - t / 2, b - t / 2), P(u - t / 2, a + t / 2) },
                  color);
    };
    auto stroke = [&](double u0, double v0, double u1, double v1) {   // a straight stroke as a quad
        const Point a = P(u0, v0), b = P(u1, v1);
        const double dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
        if (len <= 0) return;
        const double nx = -dy / len * t / 2, ny = dx / len * t / 2;
        push_poly(out, { { a.x + nx, a.y + ny }, { b.x + nx, b.y + ny }, { b.x - nx, b.y - ny }, { a.x - nx, a.y - ny } }, color);
    };
    const double L = t / 2, R = w - t / 2, top = h - t / 2, mid = h / 2, bot = t / 2;
    if (c >= '0' && c <= '9') {
        const unsigned s = kSeg[c - '0'];
        if (s & 0x01) hseg(top);
        if (s & 0x02) vseg(R, mid, top);
        if (s & 0x04) vseg(R, bot, mid);
        if (s & 0x08) hseg(bot);
        if (s & 0x10) vseg(L, bot, mid);
        if (s & 0x20) vseg(L, mid, top);
        if (s & 0x40) hseg(mid);
    } else if (c == '-') {
        hseg(mid);
    } else if (c == 'N') {
        stroke(L, 0, L, h);
        stroke(R, 0, R, h);
        stroke(L, h - t / 2, R, t / 2);
    } else if (c == 'R') {
        stroke(L, 0, L, h);                  // stem
        stroke(L, top, R - t / 2, top);      // bowl: top, right, middle
        stroke(R, top - t / 2, R, mid + t / 2);
        stroke(L, mid, R - t / 2, mid);
        stroke(0.45 * w, mid, R, 0);         // leg
    }
    return static_cast<int>(out.size() - before);
}

void glyph_text(std::vector<Cmd>& out, const std::string& s, double cx, double cy, double height, double width, int cells,
                std::uint32_t color, std::uint32_t dim_color, size_t dim_count) {
    if (s.empty() || !(height > 0)) return;
    const double gw = 0.55 * height;                                      // glyph width
    const double cell = cells > 0 ? width / cells : gw * 1.25;
    const double total = cell * static_cast<double>(cells > 0 ? cells : static_cast<int>(s.size()));
    const double x0 = cx - total / 2 - shear_dx(height / 2);             // centred on the sheared box's middle
    const double base = cy + height / 2;
    const size_t first = cells > 0 && static_cast<size_t>(cells) > s.size() ? static_cast<size_t>(cells) - s.size() : 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const double x = x0 + (static_cast<double>(first + i) + 0.5) * cell - gw / 2;
        glyph(out, s[i], x, base, gw, height, i < dim_count ? dim_color : color);
    }
}

void build_tachometer(std::vector<Cmd>& out, const HudView& v, double cx, double cy, double r) {
    const TachGeometry& g = kTach;
    const TachScale s = tach_scale(v.redline_rpm, v.rev_limit_rpm);
    const auto ticks = tick_layout(0, s.max_rpm, s.major, s.minor, g.startDeg, g.endDeg);
    const bool has_red = s.redline_rpm < s.max_rpm;
    const double a_red = has_red ? value_to_angle(s.redline_rpm, 0, s.max_rpm, g.startDeg, g.endDeg) : g.endDeg;
    // no face (faceOpacity 0 in the reference)
    push_arc(out, cx, cy, g.arcRadius * r, g.startDeg, a_red, kGrey, g.arcStroke * r);
    if (has_red) push_arc(out, cx, cy, g.arcRadius * r, a_red, g.endDeg, kMagenta, g.redlineStroke * r);
    for (const Tick& k : ticks)
        if (!k.major) push_line(out, polar(cx, cy, g.tickOuter * r, k.angle), polar(cx, cy, g.tickMinorInner * r, k.angle), kGrey, g.tickMinorWidth * r);
    for (const Tick& k : ticks)
        if (k.major) push_line(out, polar(cx, cy, g.tickOuter * r, k.angle), polar(cx, cy, g.tickMajorInner * r, k.angle), kGrey, g.tickMajorWidth * r);
    for (const Tick& k : ticks)
        if (k.major) {
            const Point p = polar(cx, cy, g.labelRadius * r, k.angle);
            const bool hot = has_red && k.value >= s.redline_rpm - 1e-9;
            push_text(out, p.x, p.y, g.labelFont * r, hot ? kMagenta : kWhite, kAlignCenterMiddle, label(k.value / 1000.0));
        }
    const double sx = cx + g.shiftX * r, sy = cy + g.shiftY * r;
    if (v.shift_light) push_circle(out, Kind::CircleFilled, sx, sy, g.shiftGlowRadius * r, with_alpha(kMagenta, g.shiftGlowOpacity));
    push_circle(out, Kind::CircleFilled, sx, sy, g.shiftRadius * r, v.shift_light ? kMagenta : with_alpha(kMagenta, g.shiftOffOpacity));
    push_needle(out, cx, cy, r, value_to_angle(v.have_rpm ? v.rpm : 0.0, 0, s.max_rpm, g.startDeg, g.endDeg), g.needleInner, g.needleOuter,
                g.needleHalfWidthInner, g.needleHalfWidthOuter, v.needle);
    push_circle(out, Kind::Circle, cx, cy, g.gearCircleRadius * r, kWhite, g.gearCircleStroke * r);
    const std::string gear = v.gear.empty() ? "-" : v.gear.substr(0, 2);
    const double gh = 0.72 * g.gearFont * r;   // cap height of a font of that size
    glyph_text(out, gear, cx, cy, gh, 0, 0, kWhite);
    // the speed readout: 3 cells, dim leading zeros, italic; the unit right-aligned above it
    const bool known = std::isfinite(v.speed_mps);
    const double speed = known ? std::max(0.0, v.speed_mps * 3.6 / (v.mph ? kKmhPerMph : 1.0)) : 0.0;
    const SpeedSplit sp = split_speed(speed, g.digitCells);
    const double dh = 0.72 * g.digitFont * r;
    if (known) glyph_text(out, sp.dim + sp.bright, cx + g.digitCx * r, cy + g.digitCy * r, dh, g.digitWidth * r, g.digitCells, kWhite, kGrey, sp.dim.size());
    else glyph_text(out, std::string(static_cast<size_t>(g.digitCells), '-'), cx + g.digitCx * r, cy + g.digitCy * r, dh, g.digitWidth * r, g.digitCells, kGrey);
    push_text(out, cx + g.unitX * r, cy + g.unitY * r, g.unitFont * r, kGrey, kAlignRightMiddle, v.mph ? "MPH" : "KM/H");
}

void build_speedometer(std::vector<Cmd>& out, const HudView& v, double cx, double cy, double r) {
    const DialGeometry& g = kDial;
    const SpeedScale s = speed_scale(v.top_speed_mps, v.mph);
    const auto ticks = tick_layout(0, s.max, s.major, s.minor, g.startDeg, g.endDeg);
    const bool known = std::isfinite(v.speed_mps);
    const double speed = known ? std::max(0.0, v.speed_mps * 3.6 / (s.mph ? kKmhPerMph : 1.0)) : 0.0;
    const double a = value_to_angle(speed, 0, s.max, g.startDeg, g.endDeg);
    push_circle(out, Kind::CircleFilled, cx, cy, g.faceRadius * r, kFace);
    push_arc(out, cx, cy, g.progressRadius * r, g.startDeg, g.endDeg, kGrey, g.trackStroke * r);
    push_arc(out, cx, cy, g.progressRadius * r, g.startDeg, a, kMagenta, g.progressStroke * r);
    for (const Tick& k : ticks)
        if (!k.major) push_line(out, polar(cx, cy, g.tickOuter * r, k.angle), polar(cx, cy, g.tickMinorInner * r, k.angle), with_alpha(kWhite, 0.6), g.tickMinorWidth * r);
    for (const Tick& k : ticks)
        if (k.major) push_line(out, polar(cx, cy, g.tickOuter * r, k.angle), polar(cx, cy, g.tickMajorInner * r, k.angle), kWhite, g.tickMajorWidth * r);
    for (const Tick& k : ticks)
        if (k.major) {
            const Point p = polar(cx, cy, g.labelRadius * r, k.angle);
            push_text(out, p.x, p.y, g.labelFont * r, kWhite, kAlignCenterMiddle, label(k.value));
        }
    push_needle(out, cx, cy, r, a, g.needleInner, g.needleOuter, g.needleHalfWidthInner, g.needleHalfWidthOuter, v.needle);
    push_circle(out, Kind::CircleFilled, cx, cy, g.centerCircleRadius * r, kFace);
    push_circle(out, Kind::Circle, cx, cy, g.centerCircleRadius * r, with_alpha(kWhite, 0.6), g.centerCircleStroke * r);
    const double nh = 0.72 * g.numberFont * r;
    glyph_text(out, known ? split_speed(speed, 4).bright : std::string("--"), cx, cy + g.numberY * r, nh, 0, 0, kWhite);
    push_text(out, cx + g.unitX * r, cy + g.unitY * r, g.unitFont * r, kGrey, kAlignCenterMiddle, s.mph ? "MPH" : "KM/H");
    push_text(out, cx + g.nameX * r, cy + g.nameY * r, g.nameFont * r, kWhite, kAlignCenterMiddle, "SPEED");
}

std::vector<Cmd> build_hud(const HudView& v, const Layout& l) {
    std::vector<Cmd> out;
    out.reserve(512);
    build_tachometer(out, v, l.tach_cx, l.tach_cy, l.tach_r);
    build_speedometer(out, v, l.speedo_cx, l.speedo_cy, l.speedo_r);
    if (!v.message.empty())
        push_text(out, l.tach_cx - 1.1 * l.tach_r, l.tach_cy - 1.1 * l.tach_r, 13.0 * l.u, with_alpha(kWhite, 0.9), kAlignLeftBottom, v.message);
    return out;
}

}  // namespace mt::gauge
