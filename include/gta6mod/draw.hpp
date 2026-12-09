// gta6mod/draw.hpp: C++ helpers over the g6_draw_api C ABI (gta6mod.h "Draw layer", sdk/docs/draw.md). Header-only.
//
// Boxes, text and images drawn BY THE GAME (its script draw list), on a 1920 x 1080 canvas, (0,0) top-left.
// What you draw lasts one frame: draw it again on every script tick.
//
//   g6::draw::Draw draw(host_api);                       // null table or no draw layer -> every call does nothing
//
//   void tick() {
//       draw.rect(100, 100, 400, 60, g6::draw::Color(0, 0, 0, 160));            // dark see-through box
//       draw.text("Hello from my mod", 120, 112, g6::draw::white);              // default style: Segoe UI, 32 units
//       draw.text("Speed: 120 km/h", 120, 180, g6::draw::yellow, { .size = 40, .bold = true, .shadow = true });
//   }
//
//   // an image of your own (RGBA bytes), kept until the Image object goes away:
//   g6::draw::Image logo = draw.image(64, 64, pixels);
//   logo.draw(1800, 40, 64, 64);
//
// Call drawing functions from a script tick (the game script thread). Each returns true when the game will draw
// it; draw.status() says why not (gta6mod.h g6_status).
#pragma once
#include "gta6mod/gta6mod.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace g6::draw {

// A colour, 0..255 per channel. Color(255, 0, 0) is opaque red; the fourth value is the opacity (0 = invisible).
struct Color {
    std::uint8_t r = 255, g = 255, b = 255, a = 255;
    constexpr Color() = default;
    constexpr Color(std::uint8_t r_, std::uint8_t g_, std::uint8_t b_, std::uint8_t a_ = 255) : r(r_), g(g_), b(b_), a(a_) {}
    // from 0xRRGGBB, e.g. Color::hex(0xE5B53A)
    static constexpr Color hex(std::uint32_t rgb, std::uint8_t alpha = 255) {
        return Color(static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8), static_cast<std::uint8_t>(rgb), alpha);
    }
    constexpr Color with_alpha(std::uint8_t alpha) const { return Color(r, g, b, alpha); }
    constexpr std::uint32_t rgba() const {
        return (std::uint32_t{ r } << 24) | (std::uint32_t{ g } << 16) | (std::uint32_t{ b } << 8) | std::uint32_t{ a };
    }
};

inline constexpr Color white{ 255, 255, 255 };
inline constexpr Color black{ 0, 0, 0 };
inline constexpr Color red{ 224, 50, 50 };
inline constexpr Color green{ 80, 200, 90 };
inline constexpr Color blue{ 70, 130, 230 };
inline constexpr Color yellow{ 240, 200, 80 };
inline constexpr Color grey{ 150, 150, 150 };
inline constexpr Color transparent{ 0, 0, 0, 0 };

enum class Align { left, center, right };

// How text looks. Every field has a default, so { .size = 40, .bold = true } is enough.
struct TextStyle {
    float size = 32.0f;              // line height in canvas units
    const char* font = nullptr;      // any installed font family; nullptr = "Segoe UI"
    bool bold = false;
    bool italic = false;
    bool shadow = false;             // a dark drop shadow (easier to read over the game)
    Align align = Align::left;       // what x means: the left edge, the centre or the right edge
    std::uint32_t weight = 0;        // 100..900 to override bold; 0 = bold ? 700 : 400

    g6_draw_text_style to_c() const {
        g6_draw_text_style s{};
        s.size = sizeof s;
        s.font = font;
        s.height = size;
        s.weight = weight ? weight : (bold ? 700u : 400u);
        s.flags = (italic ? G6_DRAW_TEXT_ITALIC : 0u) | (shadow ? G6_DRAW_TEXT_SHADOW : 0u) |
                  (align == Align::center ? G6_DRAW_TEXT_CENTER : align == Align::right ? G6_DRAW_TEXT_RIGHT : 0u);
        return s;
    }
};

struct Size { float w = 0.0f, h = 0.0f; };

struct Screen {
    float width = G6_DRAW_CANVAS_W, height = G6_DRAW_CANVAS_H;   // the canvas (always 1920 x 1080)
    std::uint32_t pixel_width = 1920, pixel_height = 1080;       // the game's real resolution
    std::uint32_t items_left = 0;                                // draw-list entries left this frame
};

class Draw;

// An image you made (Draw::image). Destroyed when the object goes away; move-only.
class Image {
public:
    Image() = default;
    Image(Image&& o) noexcept : api_(o.api_), id_(o.id_), w_(o.w_), h_(o.h_) { o.id_ = 0; }
    Image& operator=(Image&& o) noexcept {
        if (this != &o) { reset(); api_ = o.api_; id_ = o.id_; w_ = o.w_; h_ = o.h_; o.id_ = 0; }
        return *this;
    }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    ~Image() { reset(); }

    explicit operator bool() const noexcept { return id_ != 0; }
    std::uint32_t width() const noexcept { return w_; }     // pixels
    std::uint32_t height() const noexcept { return h_; }

    // Draw it with its top-left corner at (x, y), stretched to w x h canvas units, multiplied by `tint`.
    bool draw(float x, float y, float w, float h, Color tint = white) const {
        return api_ && id_ && api_->image(id_, x, y, w, h, tint.rgba()) == G6_OK;
    }
    // Rotated (degrees, clockwise) and/or a part of the image (u0, v0, u1, v1 in 0..1).
    bool draw_ex(float x, float y, float w, float h, float rotation_deg, Color tint = white, float u0 = 0.0f,
                 float v0 = 0.0f, float u1 = 1.0f, float v1 = 1.0f) const {
        if (!api_ || !id_) return false;
        g6_draw_sprite s{};
        s.size = sizeof s;
        s.x = x; s.y = y; s.w = w; s.h = h;
        s.u0 = u0; s.v0 = v0; s.u1 = u1; s.v1 = v1;
        s.rotation_deg = rotation_deg;
        s.tint = tint.rgba();
        return api_->image_ex(id_, &s) == G6_OK;
    }
    void reset() noexcept {
        if (api_ && id_) api_->image_destroy(id_);
        id_ = 0;
    }

private:
    friend class Draw;
    Image(const g6_draw_api* api, g6_draw_image id, std::uint32_t w, std::uint32_t h) : api_(api), id_(id), w_(w), h_(h) {}
    const g6_draw_api* api_ = nullptr;
    g6_draw_image id_ = 0;
    std::uint32_t w_ = 0, h_ = 0;
};

class Draw {
public:
    Draw() = default;
    explicit Draw(const g6_host_api* host) : api_(g6_draw_get(host)) {}
    explicit Draw(const g6_draw_api* api) : api_(api) {}

    // True when the game will draw what you ask (the runtime's draw layer is running).
    bool available() const { return api_ && api_->caps() != 0; }
    explicit operator bool() const { return available(); }
    const g6_draw_api* api() const noexcept { return api_; }
    // Why the last call returned false.
    g6_status status() const noexcept { return last_; }

    bool rect(float x, float y, float w, float h, Color c) const { return ok(api_ ? api_->rect(x, y, w, h, c.rgba()) : G6_E_NOT_IMPLEMENTED); }
    // A rectangle outline `thickness` units wide (four rects; a thickness of half the box or more fills it).
    bool outline(float x, float y, float w, float h, float thickness, Color c) const {
        if (!(w > 0.0f) || !(h > 0.0f) || !(thickness > 0.0f)) return ok(G6_E_INVALID_ARG);
        const float t = thickness * 2.0f >= w || thickness * 2.0f >= h ? 0.0f : thickness;
        if (t == 0.0f) return rect(x, y, w, h, c);
        const bool a = rect(x, y, w, t, c), b = rect(x, y + h - t, w, t, c);
        const bool l = rect(x, y + t, t, h - 2 * t, c), r = rect(x + w - t, y + t, t, h - 2 * t, c);
        return a && b && l && r;
    }

    bool text(std::string_view s, float x, float y, Color c = white, const TextStyle& style = {}) const {
        if (!api_) return ok(G6_E_NOT_IMPLEMENTED);
        const std::string z(s);   // the C ABI takes NUL-terminated UTF-8
        const g6_draw_text_style cs = style.to_c();
        return ok(api_->text(z.c_str(), x, y, c.rgba(), &cs));
    }
    // The size text() would cover, in canvas units ({0, 0} when it cannot be measured).
    Size text_size(std::string_view s, const TextStyle& style = {}) const {
        Size out;
        if (!api_) return out;
        const std::string z(s);
        const g6_draw_text_style cs = style.to_c();
        ok(api_->text_size(z.c_str(), &cs, &out.w, &out.h));
        return out;
    }

    // An image from 8-bit RGBA pixels (width * height * 4 bytes, rows top to bottom). Empty Image on failure.
    Image image(std::uint32_t width, std::uint32_t height, const void* rgba, std::uint32_t stride = 0) const {
        g6_draw_image id = 0;
        if (!api_ || !ok(api_->image_create(width, height, rgba, stride, &id))) return {};
        return Image(api_, id, width, height);
    }

    // Draw order for what you draw next in this tick: 0..11 (the game's SET_SCRIPT_GFX_DRAW_ORDER values).
    bool layer(int n) const { return ok(api_ ? api_->set_layer(n) : G6_E_NOT_IMPLEMENTED); }

    Screen screen() const {
        Screen out;
        if (!api_) return out;
        g6_draw_screen s{};
        s.size = sizeof s;
        api_->screen(&s);
        out.width = s.canvas_w;
        out.height = s.canvas_h;
        out.pixel_width = s.pixel_w;
        out.pixel_height = s.pixel_h;
        out.items_left = s.items_left;
        return out;
    }

private:
    bool ok(g6_status s) const { last_ = s; return s == G6_OK; }
    const g6_draw_api* api_ = nullptr;
    mutable g6_status last_ = G6_OK;
};

}  // namespace g6::draw
