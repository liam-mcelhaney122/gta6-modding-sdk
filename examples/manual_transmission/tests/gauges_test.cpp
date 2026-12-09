// Unit tests of the gauge geometry (src/mt_gauges.cpp): the gauges.js functions and constants, scales, layout, the
// sheared vector glyphs and the draw lists.
#include "mt_check.hpp"
#include "mt_gauges.hpp"

#include <cmath>

using namespace mt::gauge;

namespace {

constexpr double kPi = 3.14159265358979323846;

int count(const std::vector<Cmd>& c, Kind k) {
    int n = 0;
    for (const Cmd& m : c) n += m.kind == k ? 1 : 0;
    return n;
}
bool has_text(const std::vector<Cmd>& c, const char* s, std::uint32_t color = 0) {
    for (const Cmd& m : c)
        if (m.kind == Kind::Text && m.text == s && (color == 0 || m.color == color)) return true;
    return false;
}

void test_functions() {
    const TachGeometry& t = kTach;
    CHECK(value_to_angle(0, 0, 9000, t.startDeg, t.endDeg) == -150 && value_to_angle(9000, 0, 9000, t.startDeg, t.endDeg) == 90,
          "tach sweep -150..90");
    CHECK(value_to_angle(4500, 0, 9000, t.startDeg, t.endDeg) == -30, "middle at -30");
    CHECK(value_to_angle(NAN, 0, 9000, -135, 135) == -135 && value_to_angle(1, 5, 5, -135, 135) == -135, "NaN / empty -> start");
    CHECK(value_to_angle(1e9, 0, 9000, -135, 135) == 135, "clamped");
    const Point p = polar(110, 110, 95, 0), q = polar(110, 110, 95, 90);
    CHECK(mt_test::approx(p.x, 110, 1e-9) && mt_test::approx(p.y, 15, 1e-9) && mt_test::approx(q.x, 205, 1e-9), "polar: 0 up, 90 right");
    const Point r = polar(0, 0, 1, 37);
    CHECK(mt_test::approx(r.x, std::cos(to_screen_radians(37)), 1e-12) && mt_test::approx(r.y, std::sin(to_screen_radians(37)), 1e-12),
          "polar and the draw API's radians agree");
    const auto ticks = tick_layout(0, 9000, 1000, 500, t.startDeg, t.endDeg);
    int majors = 0;
    for (const Tick& k : ticks) majors += k.major ? 1 : 0;
    CHECK(ticks.size() == 19 && majors == 10 && ticks.back().angle == 90, "0-9000 by 1000 / 500: 10 + 9 ticks");
    struct S { double v; int cells; const char* dim; const char* bright; };
    const S cases[] = { { 67, 3, "0", "67" }, { 5, 3, "00", "5" }, { 0, 3, "00", "0" }, { NAN, 3, "00", "0" }, { -4, 3, "00", "0" },
                        { 1234, 3, "", "999" }, { 2.6, 3, "00", "3" }, { 141, 4, "0", "141" } };
    for (const S& c : cases) {
        const SpeedSplit sp = split_speed(c.v, c.cells);
        CHECK(sp.dim == c.dim && sp.bright == c.bright, "splitSpeed(%g) = '%s' + '%s'", c.v, sp.dim.c_str(), sp.bright.c_str());
    }
    const auto n = needle_polygon(t.needleInner, t.needleOuter, t.needleHalfWidthInner, t.needleHalfWidthOuter);
    CHECK(n.size() == 4 && n[0].x == -0.006 && n[0].y == -0.57 && n[1].x == -0.022 && n[1].y == -0.97 && n[2].x == 0.022 && n[3].x == 0.006,
          "needlePolygon (TACH_GEOMETRY)");
    CHECK(mt_test::approx(shear_dx(10), 10 * std::tan(12 * kPi / 180), 1e-12), "SKEW_DEG -12: the top leans right");
    CHECK(from_settings_rgba(0xFF6A00FFu) == rgba(255, 106, 0, 255) && with_alpha(kMagenta, 0.18) == rgba(255, 45, 135, 46), "colours");
    CHECK(kFace == rgba(0x1a, 0x1f, 0x2e, 230) && kGrey == rgba(0x5a, 0x5f, 0x6a, 255) && kWhite == rgba(0xf2, 0xf2, 0xf2, 255) &&
              kMagenta == rgba(0xff, 0x2d, 0x87, 255),
          "COLORS");
}

void test_scales_and_layout() {
    const TachScale m = tach_scale(6494, 6494);
    CHECK(m.max_rpm == 8000 && m.redline_rpm == 6494 && m.major == 1000 && m.minor == 500, "mock car tach 0-8000");
    const TachScale d = tach_scale(NAN, NAN);
    CHECK(d.max_rpm == 9000 && d.redline_rpm == 7500, "unknown: the design's 9000 / 7500");
    CHECK(tach_scale(10500, 11000).major == 2000, "high-revving car: steps of 2000");
    CHECK(speed_scale(NAN, false).max == 320 && speed_scale(NAN, false).major == 40 && speed_scale(NAN, true).max == 200, "speed defaults");
    CHECK(speed_scale(680.0 / (0.80 * 3.70 / 0.34), false).max == 320, "mock car: 320 km/h");
    const Layout a = layout(1920, 1080, 1, 1);
    CHECK(a.u == 1 && a.tach_r == 116 && a.speedo_r == 80 && a.speedo_cx == 1808 && a.speedo_cy == 968, "1080p speedometer");
    CHECK(mt_test::approx(a.tach_cx, 1808 - 88 - 16 - 127.6, 1e-9) && mt_test::approx(a.tach_cy, 1080 - 24 - 127.6, 1e-9), "1080p tachometer");
    CHECK(layout(3840, 2160, 1, 1).u == 2 && layout(1920, 1080, 1, 1.5).u == 1.5, "4K and gauge_scale");
    CHECK(layout(1280, 720, 2, 1).u == 1, "a small high-DPI window: the DPI floor");
    const Layout n = layout(800, 600, 1, 2);
    CHECK(n.tach_cx - 1.1 * n.tach_r >= 0 && n.tach_cy - 1.1 * n.tach_r >= 0, "a small window keeps both gauges on screen");
}

void test_glyphs() {
    std::vector<Cmd> c;
    CHECK(glyph(c, '8', 0, 100, 30, 60, kWhite) == 7 && glyph(c, '1', 0, 100, 30, 60, kWhite) == 2, "seven segments");
    CHECK(glyph(c, 'N', 0, 100, 30, 60, kWhite) == 3 && glyph(c, 'R', 0, 100, 30, 60, kWhite) == 5 && glyph(c, '-', 0, 100, 30, 60, kWhite) == 1,
          "N, R, -");
    CHECK(glyph(c, 'x', 0, 100, 30, 60, kWhite) == 0, "unknown glyph: nothing");
    bool convex = true;
    for (const Cmd& m : c) {
        if (m.kind != Kind::ConvexPoly) continue;
        int sign = 0;
        for (size_t i = 0; i < m.points.size(); ++i) {
            const Point& a = m.points[i];
            const Point& b = m.points[(i + 1) % m.points.size()];
            const Point& d = m.points[(i + 2) % m.points.size()];
            const double z = (b.x - a.x) * (d.y - b.y) - (b.y - a.y) * (d.x - b.x);
            if (std::fabs(z) < 1e-9) continue;
            const int s = z > 0 ? 1 : -1;
            if (sign && s != sign) convex = false;
            sign = s;
        }
    }
    CHECK(convex, "glyph polygons are convex");
    std::vector<Cmd> one;
    glyph(one, '1', 0, 100, 30, 60, kWhite);   // B (upper) then C (lower), both on the right
    double top_x = 0, bot_x = 0;
    for (const Point& p : one[0].points) top_x += p.x;
    for (const Point& p : one[1].points) bot_x += p.x;
    CHECK(top_x > bot_x, "the upper segment of a '1' sits right of the lower one (italic)");
    std::vector<Cmd> sp;
    glyph_text(sp, "067", 500, 500, 60, 120, 3, kWhite, kGrey, 1);
    CHECK(sp.size() == 6 + 3 + 6 && sp.front().color == kGrey && sp.back().color == kWhite, "dim leading zero, bright digits");
}

void test_draw_lists() {
    HudView v;
    v.have_rpm = true;
    v.redline_rpm = v.rev_limit_rpm = 6494;
    v.gear = "3";
    v.speed_mps = 100.0 / 3.6;
    v.needle = from_settings_rgba(0xFF6A00FFu);
    const Layout l = layout(1920, 1080, 1, 1);
    std::vector<Cmd> tach;
    build_tachometer(tach, v, l.tach_cx, l.tach_cy, l.tach_r);
    CHECK(tach.front().kind == Kind::Arc && tach.front().color == kGrey, "tachometer: no face, the grey arc first");
    CHECK(mt_test::approx(tach.front().a0, to_screen_radians(-150), 1e-12), "the arc starts at -150");
    CHECK(tach[1].kind == Kind::Arc && tach[1].color == kMagenta && mt_test::approx(tach[1].a1, to_screen_radians(90), 1e-12) &&
              mt_test::approx(tach[1].width, 0.055 * l.tach_r, 1e-9),
          "magenta redline segment to 90 deg, thicker");
    CHECK(has_text(tach, "7", kMagenta) && has_text(tach, "8", kMagenta) && has_text(tach, "6", kWhite), "labels from the redline are magenta");
    CHECK(has_text(tach, "KM/H", kGrey), "unit label");
    const Cmd* needle = nullptr;
    for (const Cmd& m : tach) if (m.kind == Kind::ConvexPoly && m.color == v.needle) { needle = &m; break; }
    const Point tip = polar(l.tach_cx, l.tach_cy, 0.97 * l.tach_r, -150);
    CHECK(needle && needle->points.size() == 4 && mt_test::approx((needle->points[1].x + needle->points[2].x) / 2, tip.x, 1e-9) &&
              mt_test::approx((needle->points[1].y + needle->points[2].y) / 2, tip.y, 1e-9),
          "needle at 0 rpm points to -150 deg, in the needle colour");
    int glow = 0;
    for (const Cmd& m : tach) glow += m.kind == Kind::CircleFilled && m.r0 == 0.10 * l.tach_r ? 1 : 0;
    CHECK(glow == 0, "shift light off: no glow");
    v.shift_light = true;
    std::vector<Cmd> lit;
    build_tachometer(lit, v, l.tach_cx, l.tach_cy, l.tach_r);
    glow = 0;
    for (const Cmd& m : lit) glow += m.kind == Kind::CircleFilled && m.r0 == 0.10 * l.tach_r ? 1 : 0;
    CHECK(glow == 1, "shift light on: glow");

    std::vector<Cmd> sp;
    build_speedometer(sp, v, l.speedo_cx, l.speedo_cy, l.speedo_r);
    CHECK(sp.front().kind == Kind::CircleFilled && sp.front().color == kFace, "speedometer: face disc");
    CHECK(sp[2].kind == Kind::Arc && sp[2].color == kMagenta &&
              mt_test::approx(sp[2].a1, to_screen_radians(value_to_angle(100, 0, 320, -135, 135)), 1e-9),
          "progress arc to 100 km/h");
    CHECK(has_text(sp, "SPEED") && has_text(sp, "KM/H") && has_text(sp, "320"), "labels");
    HudView z = v;
    z.speed_mps = 0;
    std::vector<Cmd> zs;
    build_speedometer(zs, z, l.speedo_cx, l.speedo_cy, l.speedo_r);
    CHECK(count(zs, Kind::Arc) == 1, "at 0 km/h only the track arc");
    HudView u = v;
    u.speed_mps = NAN;
    u.mph = true;
    u.message = "manual transmission off: x";
    const auto all = build_hud(u, l);
    CHECK(has_text(all, "MPH") && has_text(all, "manual transmission off: x") && has_text(all, "200"), "mph scale, message");
}

}  // namespace

void run_gauges_tests() {
    test_functions();
    test_scales_and_layout();
    test_glyphs();
    test_draw_lists();
}
