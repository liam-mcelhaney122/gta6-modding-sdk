// gta6mod/menu.hpp: a game-style mod menu drawn by the game itself (gta6mod/draw.hpp), driven by keyboard or pad
// (the g6_input_api actions). Header-only C++20. Python: gta6mod.menu, Luau: @gta6/menu (same behaviour).
//
//   g6::Menu menu(host_api, "My Trainer");          // in g6_plugin_load
//
//   bool god = false;  float speed = 1.0f;  int weather = 0;
//
//   void tick(void*) {                              // your script tick
//       if (!menu.begin()) return;                  // false while the menu is closed (F4 or RB + Left opens it)
//       menu.toggle("God mode", god, "You take no damage");
//       if (menu.button("Heal")) heal();
//       menu.slider("Speed", speed, 0.5f, 3.0f, 0.25f);
//       menu.choice("Weather", weather, { "Sunny", "Rain", "Fog" });
//       if (menu.submenu("Vehicles")) {             // true while that page is the one shown
//           if (menu.button("Spawn a car")) spawn();
//           menu.end_submenu();
//       }
//       menu.end();                                 // draws the menu
//   }
//
// Controls (defaults; players can rebind them in gta6mod_input.ini under the action names below):
//   open/close  F4, or RB + D-pad left        up / down   arrows, Num8 / Num2, D-pad
//   change      Left / Right, Num4 / Num6, D-pad   select   Enter, Num5, A        back   Backspace, Num0, B
// While the menu is open those keys are held back from the game (claims; needs LarpCity's input page, else the game
// sees them too). Rows are built fresh every tick, so the menu always shows your current values.
#pragma once
#include "gta6mod/draw.hpp"
#include "gta6mod/draw_png.hpp"
#include "gta6mod/gta6mod.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace g6 {

// classic: a coloured header bar, the look of the Python and Luau menus.
// native:  closer to the game's own menus: a dark panel, an uppercase title over a thin accent strip, check boxes,
//          slider bars, "< value >" only on the selected row, a scroll bar and control hints. C++ only for now.
enum class MenuTheme { classic, native };

struct MenuStyle {
    float x = 80.0f, y = 80.0f;           // top-left corner on the 1920 x 1080 canvas
    float width = 480.0f;
    int visible_rows = 10;                // rows shown at once; the list scrolls past that
    draw::Color accent = draw::Color::hex(0x2F6FB0);       // header bar (native: strip, selection bar, check boxes)
    draw::Color background = draw::Color(10, 10, 14, 190);
    draw::Color highlight = draw::Color(240, 240, 240, 235);
    draw::Color text = draw::white;
    draw::Color selected_text = draw::Color(20, 20, 24);
    draw::Color dim_text = draw::Color(200, 200, 200);
    const char* font = nullptr;           // nullptr = Segoe UI (native: Bahnschrift, then Segoe UI)
    MenuTheme theme = MenuTheme::classic;
    const char* subtitle = nullptr;       // native: a small line above the title (e.g. your mod's name)
    const char* open_keys = nullptr;      // the open/close binding; nullptr = "KEY_F4, PAD_RB+PAD_LEFT"
};

// A ready-made native look: pass it to the Menu constructor and change what you like.
inline MenuStyle native_menu_style(draw::Color accent = draw::Color::hex(0xE8457A)) {
    MenuStyle s;
    s.theme = MenuTheme::native;
    s.x = 96.0f;
    s.y = 96.0f;
    s.width = 540.0f;
    s.visible_rows = 11;
    s.accent = accent;
    s.background = draw::Color(8, 8, 10, 165);
    s.highlight = draw::Color(245, 245, 245, 242);
    s.selected_text = draw::Color(12, 12, 14);
    s.dim_text = draw::Color(190, 190, 196);
    return s;
}

class Menu {
public:
    // Layout constants (canvas units).
    static constexpr float kHeaderH = 84.0f, kSubtitleH = 38.0f, kRowH = 42.0f, kPad = 16.0f, kFooterH = 40.0f;
    static constexpr std::uint64_t kRepeatDelayMs = 400, kRepeatEveryMs = 90;

    Menu() = default;
    Menu(const g6_host_api* host, std::string title, MenuStyle style = {}) { init(host, std::move(title), style); }
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;
    ~Menu() { release_actions(); }

    void init(const g6_host_api* host, std::string title, MenuStyle style = {}) {
        release_actions();
        draw_ = draw::Draw(host);
        in_ = g6_input_get(host);
        title_ = std::move(title);
        style_ = style;
        if (!in_) return;
        const std::string id = "menu." + slug(title_);
        owner_ = id;
        const char* const names[kActions] = { "open", "up", "down", "left", "right", "select", "back" };
        const char* const binds[kActions] = {
            style_.open_keys ? style_.open_keys : "KEY_F4, PAD_RB+PAD_LEFT", "KEY_UP, KEY_NUM8, PAD_UP, PAD_LS_UP>0.60", "KEY_DOWN, KEY_NUM2, PAD_DOWN, PAD_LS_DOWN>0.60",
            "KEY_LEFT, KEY_NUM4, PAD_LEFT, PAD_LS_LEFT>0.60", "KEY_RIGHT, KEY_NUM6, PAD_RIGHT, PAD_LS_RIGHT>0.60", "KEY_ENTER, KEY_NUM5, PAD_A",
            "KEY_BACKSPACE, KEY_NUM0, PAD_B" };
        for (int i = 0; i < kActions; ++i) {
            const std::string name = id + "." + names[i];
            const std::string label = title_ + " menu: " + names[i];
            g6_input_action_desc d{ sizeof d, G6_INPUT_DIGITAL, name.c_str(), binds[i], label.c_str() };
            if (in_->action_register(&d, &act_[i]) != G6_OK) in_->action_find(name.c_str(), &act_[i]);
        }
    }

    bool is_open() const noexcept { return open_; }
    void set_open(bool open) {
        if (open == open_) return;
        open_ = open;
        claim(open);
        // Input ABI 1.1: while this menu is open, the actions of other mods read released (sdk/docs/input.md, "Modal").
        if (g6_input_has_modal(in_) && !owner_.empty()) in_->modal_set(owner_.c_str(), open ? 1 : 0);
        if (open) { path_.clear(); sels_.assign(1, 0); top_ = 0; last_count_ = 0; }
    }
    const std::string& title() const noexcept { return title_; }
    MenuStyle& style() noexcept { return style_; }

    // Button glyphs for the native theme's hints: PNG files in `folder` (ending in a backslash) named
    //   keyboard_enter.png keyboard_arrows_vertical.png keyboard_arrows_horizontal.png keyboard_backspace.png
    //   xbox_button_color_a.png xbox_dpad_round_vertical.png xbox_dpad_round_horizontal.png xbox_button_color_b.png
    // (the CC0 Kenney Input Prompts in sdk/third_party/kenney_input_prompts). Call it from g6_plugin_load: it decodes
    // the files there (not on a game thread); the game images are made on the first draw. Returns how many loaded.
    // A device whose four glyphs are not all there gets text hints instead.
    int load_glyphs(const std::wstring& folder) {
        static constexpr const wchar_t* kFiles[kGlyphs] = {
            L"keyboard_enter.png", L"keyboard_arrows_vertical.png", L"keyboard_arrows_horizontal.png", L"keyboard_backspace.png",
            L"xbox_button_color_a.png", L"xbox_dpad_round_vertical.png", L"xbox_dpad_round_horizontal.png", L"xbox_button_color_b.png" };
        int n = 0;
        for (int i = 0; i < kGlyphs; ++i) {
            glyph_img_[i].reset();
            if (draw::load_png((folder + kFiles[i]).c_str(), glyph_px_[i])) ++n;
        }
        return n;
    }

    // ---- per tick
    // Reads the controls. Returns true while the menu is open: then add rows and call end().
    bool begin() {
        rows_.clear();
        building_.clear();
        count_ = 0;
        accept_ = back_ = false;
        step_ = 0;
        pending_open_.clear();
        open_pending_ = false;
        if (!in_) return open_;
        if (pressed(kOpen) == Press::first) {
            pad_mode_ = pad_in_use();
            set_open(!open_);
            return false;   // the menu shows from the next tick on, so the opening keys do nothing else
        }
        if (!open_) return false;
        if (sels_.empty()) sels_.assign(1, 0);
        int& sel = sels_.back();
        const int n = last_count_;
        if (n > 0) {
            if (pressed(kUp) != Press::none) { sel = next_selectable(sel, -1); moved_ = true; }
            if (pressed(kDown) != Press::none) { sel = next_selectable(sel, +1); moved_ = true; }
        }
        if (pressed(kLeft) != Press::none) step_ = -1;
        if (pressed(kRight) != Press::none) step_ = +1;
        accept_ = pressed(kSelect) == Press::first;
        back_ = pressed(kBack) == Press::first;
        if (step_ != 0 || accept_ || back_ || moved_) pad_mode_ = pad_in_use();   // hints follow the last device used
        moved_ = false;
        return true;
    }

    // A row that does something when selected. True on the tick it is chosen.
    bool button(std::string_view label, std::string_view description = {}) {
        if (!add(label, {}, description)) return false;
        rows_.back().kind = Kind::button;
        return is_selected() && accept_;
    }

    // On / Off. Select, Left or Right flips it. True when it changed.
    bool toggle(std::string_view label, bool& value, std::string_view description = {}) {
        if (!add(label, value ? "On" : "Off", description, value ? Mark::on : Mark::off)) return false;
        rows_.back().kind = Kind::toggle;
        if (!is_selected() || !(accept_ || step_ != 0)) return false;
        value = !value;
        rows_.back().value = value ? "On" : "Off";
        rows_.back().mark = value ? Mark::on : Mark::off;
        return true;
    }

    // A number changed with Left / Right by `step`, kept in [min, max]. True when it changed.
    bool slider(std::string_view label, float& value, float min, float max, float step, const char* format = "%.2f",
                std::string_view description = {}) {
        char buf[64];
        std::snprintf(buf, sizeof buf, format, static_cast<double>(value));
        if (!add(label, arrows(buf), description)) return false;
        if (min > max) std::swap(min, max);
        set_slider(rows_.back(), buf, value, min, max);
        if (!is_selected() || step_ == 0) return false;
        const float old = value;
        value = std::clamp(value + static_cast<float>(step_) * step, min, max);
        std::snprintf(buf, sizeof buf, format, static_cast<double>(value));
        rows_.back().value = arrows(buf);
        set_slider(rows_.back(), buf, value, min, max);
        return value != old;
    }
    bool slider(std::string_view label, int& value, int min, int max, int step = 1, std::string_view description = {}) {
        if (!add(label, arrows(std::to_string(value)), description)) return false;
        if (min > max) std::swap(min, max);
        set_slider(rows_.back(), std::to_string(value), static_cast<float>(value), static_cast<float>(min), static_cast<float>(max));
        if (!is_selected() || step_ == 0) return false;
        const int old = value;
        value = std::clamp(value + step_ * step, min, max);
        rows_.back().value = arrows(std::to_string(value));
        set_slider(rows_.back(), std::to_string(value), static_cast<float>(value), static_cast<float>(min), static_cast<float>(max));
        return value != old;
    }

    // One of several options; Left / Right cycles. True when it changed.
    bool choice(std::string_view label, int& index, std::span<const char* const> options, std::string_view description = {}) {
        const int n = static_cast<int>(options.size());
        if (n == 0) return false;
        index = std::clamp(index, 0, n - 1);
        if (!add(label, arrows(options[static_cast<std::size_t>(index)]), description)) return false;
        rows_.back().kind = Kind::choice;
        rows_.back().plain = options[static_cast<std::size_t>(index)];
        if (!is_selected() || step_ == 0) return false;
        index = (index + step_ + n) % n;
        rows_.back().value = arrows(options[static_cast<std::size_t>(index)]);
        rows_.back().plain = options[static_cast<std::size_t>(index)];
        return true;
    }
    bool choice(std::string_view label, int& index, std::initializer_list<const char*> options, std::string_view description = {}) {
        return choice(label, index, std::span<const char* const>(options.begin(), options.size()), description);
    }

    // A row showing a value; selecting it does nothing.
    void info(std::string_view label, std::string_view value) {
        if (add(label, std::string(value), {})) rows_.back().kind = Kind::info;
    }

    // A row showing a value that does something when selected (a key binding: "Shift up" / "E"). True on the tick
    // it is chosen. C++ only so far (the Python and Luau menus have no such row).
    bool action(std::string_view label, std::string_view value, std::string_view description = {}) {
        if (!add(label, std::string(value), description)) return false;
        rows_.back().kind = Kind::info;
        return is_selected() && accept_;
    }

    // A heading between rows. It cannot be selected: up and down skip it.
    void section(std::string_view label) {
        if (add(label, {}, {})) { rows_.back().kind = Kind::section; rows_.back().selectable = false; }
    }

    // A row that opens a page. Returns true while that page is the one shown: add its rows, then call end_submenu().
    bool submenu(std::string_view label, std::string_view description = {}) {
        if (add(label, ">", description)) {
            rows_.back().kind = Kind::submenu;
            if (is_selected() && accept_) { pending_open_ = std::string(label); open_pending_ = true; }
        }
        building_.emplace_back(label);
        if (path_starts_with(building_)) return true;
        building_.pop_back();
        return false;
    }
    void end_submenu() { if (!building_.empty()) building_.pop_back(); }

    // Navigation and drawing. Call once after the rows (only when begin() returned true).
    void end() {
        if (!open_) return;
        last_count_ = count_;
        selectable_.assign(rows_.size(), 1);
        for (std::size_t i = 0; i < rows_.size(); ++i) selectable_[i] = rows_[i].selectable ? 1 : 0;
        int& sel = sels_.back();
        if (count_ > 0) {
            sel = std::clamp(sel, 0, count_ - 1);
            if (!selectable_[static_cast<std::size_t>(sel)]) sel = next_selectable(sel, +1);
        }
        if (style_.theme == MenuTheme::native) render_native();
        else render();
        if (open_pending_) {
            path_.push_back(pending_open_);
            sels_.push_back(0);
            last_count_ = 0;
            top_ = 0;
        } else if (back_) {
            if (path_.empty()) set_open(false);
            else { path_.pop_back(); sels_.pop_back(); last_count_ = 0; top_ = 0; }
        }
    }

private:
    enum { kOpen, kUp, kDown, kLeft, kRight, kSelect, kBack, kActions };
    enum { kGlyphs = 8 };
    enum class Press { none, first, repeat };
    enum class Mark { none, on, off };
    enum class Kind { button, toggle, slider, choice, info, submenu, section };
    struct Row {
        std::string label, value, description;
        Mark mark = Mark::none;
        Kind kind = Kind::button;
        bool selectable = true;
        std::string plain;        // the value without arrows (native theme)
        float frac = 0.0f;        // slider position 0..1
    };

    static void set_slider(Row& r, const std::string& shown, float v, float lo, float hi) {
        r.kind = Kind::slider;
        r.plain = shown;
        r.frac = hi > lo ? std::clamp((v - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    }

    // The next row in `dir` (+1 / -1) that can be selected, wrapping; `from` when there is none.
    int next_selectable(int from, int dir) const {
        const int n = last_count_;
        if (n <= 0) return from;
        int i = from;
        for (int k = 0; k < n; ++k) {
            i = (i + dir + n) % n;
            if (static_cast<std::size_t>(i) >= selectable_.size() || selectable_[static_cast<std::size_t>(i)]) return i;
        }
        return from;
    }

    static std::string slug(std::string_view s) {
        std::string o;
        for (char c : s) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (std::isalnum(u)) o.push_back(static_cast<char>(std::tolower(u)));
            else if (!o.empty() && o.back() != '_') o.push_back('_');
        }
        while (!o.empty() && o.back() == '_') o.pop_back();
        return o.empty() ? "menu" : o.substr(0, 40);
    }
    static std::string arrows(std::string_view v) { return "< " + std::string(v) + " >"; }

    Press pressed(int which) {
        if (!in_ || !act_[which]) return Press::none;
        g6_input_action_state s{};
        s.size = sizeof s;
        if (in_->action_state(act_[which], &s) != G6_OK) return Press::none;
        if (s.just_pressed) { next_repeat_[which] = kRepeatDelayMs; return Press::first; }
        if (!s.pressed || which == kOpen || which == kSelect || which == kBack) return Press::none;
        if (s.held_ms >= next_repeat_[which]) { next_repeat_[which] = s.held_ms + kRepeatEveryMs; return Press::repeat; }
        return Press::none;
    }

    // True when a pad button or the left stick is down right now (the control that fired came from a pad).
    bool pad_in_use() const {
        if (!in_) return false;
        g6_pad_state p{};
        p.size = sizeof p;
        if (in_->pad_state(G6_PAD_ANY, &p) != G6_OK || !p.connected) return false;
        constexpr std::uint32_t kMenuButtons = G6_PAD_UP | G6_PAD_DOWN | G6_PAD_LEFT | G6_PAD_RIGHT | G6_PAD_A | G6_PAD_B | G6_PAD_RB;
        return (p.buttons & kMenuButtons) != 0 || std::fabs(p.lx) > 0.6f || std::fabs(p.ly) > 0.6f;
    }

    void claim(bool on) {
        if (!in_) return;
        for (int i = kUp; i < kActions; ++i) if (act_[i]) in_->claim_set(act_[i], on ? 1 : 0);
    }
    void release_actions() {
        if (in_) {
            claim(false);
            if (open_ && g6_input_has_modal(in_) && !owner_.empty()) in_->modal_set(owner_.c_str(), 0);
            for (g6_input_action& a : act_) { if (a) in_->action_unregister(a); a = 0; }
        }
        in_ = nullptr;
    }

    bool path_starts_with(const std::vector<std::string>& p) const {
        if (p.size() > path_.size()) return false;
        return std::equal(p.begin(), p.end(), path_.begin());
    }
    bool on_shown_page() const { return building_ == path_; }

    // Adds a row when it belongs to the shown page. Returns whether it does.
    bool add(std::string_view label, std::string value, std::string_view description, Mark mark = Mark::none) {
        if (!open_ || !on_shown_page()) return false;
        Row r;
        r.label = std::string(label);
        r.value = std::move(value);
        r.description = std::string(description);
        r.mark = mark;
        rows_.push_back(std::move(r));
        ++count_;
        return true;
    }
    bool is_selected() const { return !sels_.empty() && count_ - 1 == sels_.back(); }

    void render() {
        const MenuStyle& st = style_;
        const float x = st.x, w = st.width;
        float y = st.y;
        draw::TextStyle title{ .size = 44, .font = st.font, .bold = true, .shadow = true, .align = draw::Align::center };
        draw::TextStyle small_text{ .size = 24, .font = st.font, .bold = true };
        draw::TextStyle row{ .size = 27, .font = st.font };
        draw::TextStyle row_right = row;
        row_right.align = draw::Align::right;

        draw_.rect(x, y, w, kHeaderH, st.accent);
        draw_.text(title_, x + w / 2, y + (kHeaderH - 54) / 2, st.text, title);
        y += kHeaderH;

        draw_.rect(x, y, w, kSubtitleH, draw::Color(0, 0, 0, 225));
        const std::string page = path_.empty() ? std::string("MAIN") : upper(path_.back());
        draw_.text(page, x + kPad, y + 5, st.dim_text, small_text);
        const int sel = sels_.back();
        if (count_ > 0) {
            char pos[32];
            std::snprintf(pos, sizeof pos, "%d / %d", sel + 1, count_);
            draw::TextStyle r = small_text;
            r.align = draw::Align::right;
            draw_.text(pos, x + w - kPad, y + 5, st.dim_text, r);
        }
        y += kSubtitleH;

        const int vis = std::max(1, st.visible_rows);
        if (sel < top_) top_ = sel;
        if (sel >= top_ + vis) top_ = sel - vis + 1;
        top_ = std::clamp(top_, 0, std::max(0, count_ - vis));
        const int last = std::min(count_, top_ + vis);
        draw_.rect(x, y, w, kRowH * static_cast<float>(std::max(1, last - top_)), st.background);
        if (count_ == 0) draw_.text("(empty)", x + kPad, y + 6, st.dim_text, row);
        for (int i = top_; i < last; ++i) {
            const Row& r = rows_[static_cast<std::size_t>(i)];
            const bool s = i == sel && r.selectable;
            if (r.kind == Kind::section) {
                draw_.text(upper(r.label), x + kPad, y + 10, st.dim_text, small_text);
                y += kRowH;
                continue;
            }
            if (s) draw_.rect(x, y, w, kRowH, st.highlight);
            const draw::Color tc = s ? st.selected_text : st.text;
            draw_.text(r.label, x + kPad, y + 6, tc, row);
            if (!r.value.empty()) {
                draw::Color vc = tc;
                if (r.mark == Mark::on) vc = s ? draw::Color(30, 140, 60) : draw::green;
                if (r.mark == Mark::off) vc = s ? draw::Color(160, 40, 40) : draw::Color(230, 90, 90);
                draw_.text(r.value, x + w - kPad, y + 6, vc, row_right);
            }
            y += kRowH;
        }
        if (count_ > vis) {   // scroll hint
            draw_.rect(x, y, w, 26, draw::Color(0, 0, 0, 225));
            draw::TextStyle c = small_text;
            c.size = 20;
            c.align = draw::Align::center;
            draw_.text(top_ > 0 && last < count_ ? "\xE2\x96\xB2  \xE2\x96\xBC" : top_ > 0 ? "\xE2\x96\xB2" : "\xE2\x96\xBC", x + w / 2, y + 2,
                       st.dim_text, c);
            y += 26;
        }
        if (count_ > 0 && !rows_[static_cast<std::size_t>(sel)].description.empty()) {
            y += 6;
            draw_.rect(x, y, w, kFooterH, draw::Color(0, 0, 0, 200));
            draw::TextStyle d = row;
            d.size = 24;
            draw_.text(rows_[static_cast<std::size_t>(sel)].description, x + kPad, y + 7, st.text, d);
        }
    }
    // ---- native theme
    static constexpr float kNHeaderH = 112.0f, kNCrumbH = 38.0f, kNRowH = 46.0f, kNPad = 22.0f;

    void render_native() {
        const MenuStyle& st = style_;
        const char* font = st.font ? st.font : "Bahnschrift";
        const float x = st.x, w = st.width;
        float y = st.y;
        draw::TextStyle sub{ .size = 22, .font = font, .bold = true };
        draw::TextStyle title{ .size = 54, .font = font, .bold = true, .shadow = true };
        draw::TextStyle crumb{ .size = 20, .font = font, .bold = true };
        draw::TextStyle crumb_r = crumb;
        crumb_r.align = draw::Align::right;
        draw::TextStyle row{ .size = 26, .font = font };
        draw::TextStyle row_r = row;
        row_r.align = draw::Align::right;
        draw::TextStyle section{ .size = 19, .font = font, .bold = true };

        // header: accent strip, a small subtitle and the title, on a dark panel
        draw_.rect(x, y, w, 5, st.accent);
        draw_.rect(x, y + 5, w, kNHeaderH - 5, draw::Color(0, 0, 0, 185));
        if (st.subtitle && st.subtitle[0]) draw_.text(upper(st.subtitle), x + kNPad, y + 18, st.accent, sub);
        draw_.text(upper(title_), x + kNPad, y + 42, st.text, title);
        y += kNHeaderH;

        // breadcrumb and position
        draw_.rect(x, y, w, kNCrumbH, draw::Color(0, 0, 0, 215));
        std::string crumbs = "MAIN";
        if (!path_.empty()) {
            crumbs.clear();
            for (std::size_t i = 0; i < path_.size(); ++i) crumbs += (i ? "  \xE2\x80\xBA  " : "") + upper(path_[i]);
        }
        draw_.text(crumbs, x + kNPad, y + 8, st.dim_text, crumb);
        const int sel = sels_.back();
        int selectable_total = 0, selectable_pos = 0;
        for (int i = 0; i < count_; ++i) {
            if (!rows_[static_cast<std::size_t>(i)].selectable) continue;
            ++selectable_total;
            if (i <= sel) selectable_pos = selectable_total;
        }
        if (selectable_total > 0) {
            char pos[32];
            std::snprintf(pos, sizeof pos, "%d / %d", selectable_pos, selectable_total);
            draw_.text(pos, x + w - kNPad, y + 8, st.dim_text, crumb_r);
        }
        y += kNCrumbH;

        // rows
        const int vis = std::max(1, st.visible_rows);
        if (sel < top_) top_ = sel;
        if (sel >= top_ + vis) top_ = sel - vis + 1;
        top_ = std::clamp(top_, 0, std::max(0, count_ - vis));
        const int last = std::min(count_, top_ + vis);
        const float list_h = kNRowH * static_cast<float>(std::max(1, last - top_));
        draw_.rect(x, y, w, list_h, st.background);
        if (count_ == 0) draw_.text("Nothing here yet", x + kNPad, y + 9, st.dim_text, row);
        const float list_y = y;
        for (int i = top_; i < last; ++i) {
            const Row& r = rows_[static_cast<std::size_t>(i)];
            const bool s = i == sel && r.selectable;
            const float ty = y + 9;
            if (r.kind == Kind::section) {
                draw_.text(upper(r.label), x + kNPad, y + 16, st.accent, section);
                y += kNRowH;
                continue;
            }
            if (s) {
                draw_.rect(x, y, w, kNRowH, st.highlight);
                draw_.rect(x, y, 6, kNRowH, st.accent);
            } else if (i + 1 < last && rows_[static_cast<std::size_t>(i + 1)].kind != Kind::section) {
                draw_.rect(x + kNPad, y + kNRowH - 1, w - 2 * kNPad, 1, draw::Color(255, 255, 255, 22));
            }
            const draw::Color tc = s ? st.selected_text : st.text;
            const draw::Color vc = s ? st.selected_text : st.dim_text;
            const float right = x + w - kNPad;
            draw_.text(r.label, x + kNPad + (s ? 6.0f : 0.0f), ty, tc, row);
            switch (r.kind) {
            case Kind::toggle: {   // a check box: border, then a fill in the accent colour when on
                const float b = 22.0f, bx = right - b, by = y + (kNRowH - b) / 2;
                draw_.rect(bx, by, b, b, s ? st.selected_text : draw::Color(235, 235, 235));
                draw_.rect(bx + 3, by + 3, b - 6, b - 6, r.mark == Mark::on ? st.accent : (s ? st.highlight : draw::Color(20, 20, 24)));
                break;
            }
            case Kind::slider: {   // the value, then a bar
                const float bw = 120.0f, bh = 6.0f, bx = right - bw, by = y + (kNRowH - bh) / 2;
                draw_.rect(bx, by, bw, bh, s ? draw::Color(0, 0, 0, 60) : draw::Color(255, 255, 255, 45));
                if (r.frac > 0.0f) draw_.rect(bx, by, bw * r.frac, bh, st.accent);
                draw_.text(s ? "\xE2\x80\xB9 " + r.plain + " \xE2\x80\xBA" : r.plain, bx - 14, ty, vc, row_r);
                break;
            }
            case Kind::choice:
                draw_.text(s ? "\xE2\x80\xB9  " + r.plain + "  \xE2\x80\xBA" : r.plain, right, ty, vc, row_r);
                break;
            case Kind::submenu:
                draw_.text("\xE2\x80\xBA", right, ty - 2, vc, row_r);
                break;
            case Kind::info:
                if (!r.value.empty()) draw_.text(r.value, right, ty, vc, row_r);
                break;
            default:
                break;
            }
            y += kNRowH;
        }
        if (count_ > vis) {   // a scroll bar at the right edge of the list
            const float track_h = list_h - 8.0f, thumb_h = std::max(18.0f, track_h * static_cast<float>(vis) / static_cast<float>(count_));
            const float thumb_y = list_y + 4.0f + (track_h - thumb_h) * static_cast<float>(top_) / static_cast<float>(std::max(1, count_ - vis));
            draw_.rect(x + w - 6, list_y + 4, 3, track_h, draw::Color(255, 255, 255, 30));
            draw_.rect(x + w - 6, thumb_y, 3, thumb_h, draw::Color(255, 255, 255, 170));
        }

        // description and control hints
        y += 8;
        const std::string& desc = count_ > 0 ? rows_[static_cast<std::size_t>(sel)].description : std::string();
        if (!desc.empty()) {
            draw::TextStyle d = row;
            d.size = 23;
            draw_.rect(x, y, w, 2, st.accent);
            draw_.rect(x, y + 2, w, 44, draw::Color(0, 0, 0, 200));
            draw_.text(desc, x + kNPad, y + 11, st.text, d);
            y += 52;
        }
        draw::TextStyle hint{ .size = 19, .font = font, .bold = true, .shadow = true, .align = draw::Align::right };
        if (render_glyph_hints(x, w, y, font)) return;
        if (!pad_mode_) {
            draw_.text(path_.empty() ? "ENTER  SELECT     \xE2\x86\x90 \xE2\x86\x92  CHANGE     BACKSPACE  CLOSE"
                                     : "ENTER  SELECT     \xE2\x86\x90 \xE2\x86\x92  CHANGE     BACKSPACE  BACK",
                       x + w, y + 2, draw::Color(255, 255, 255, 200), hint);
            return;
        }
        // Xbox controller: coloured button badges, laid out from the right edge
        struct Hint { const char* badge; draw::Color color; draw::Color ink; const char* word; };
        const Hint hints[] = {
            { "A", draw::Color(16, 124, 16), draw::white, "SELECT" },
            { "\xE2\x9C\x9B", draw::Color(60, 60, 66), draw::white, "MOVE" },
            { "B", draw::Color(196, 40, 40), draw::white, path_.empty() ? "CLOSE" : "BACK" },
        };
        draw::TextStyle word = hint;
        word.align = draw::Align::left;
        draw::TextStyle badge_text{ .size = 18, .font = font, .bold = true, .align = draw::Align::center };
        float hx = x + w;
        for (int i = static_cast<int>(sizeof hints / sizeof hints[0]) - 1; i >= 0; --i) {
            const Hint& h = hints[i];
            const float ww = draw_.text_size(h.word, word).w;
            const float b = 24.0f;
            hx -= ww;
            draw_.text(h.word, hx, y + 2, draw::Color(255, 255, 255, 210), word);
            hx -= 6.0f + b;
            draw_.rect(hx, y + 2, b, b, h.color);
            draw_.text(h.badge, hx + b / 2, y + 3, h.ink, badge_text);
            hx -= 22.0f;
        }
    }

    // Hints with button glyphs (load_glyphs), right-aligned: [glyph] WORD for select, move, change, back.
    bool render_glyph_hints(float x, float w, float y, const char* font) {
        const int base = pad_mode_ ? 4 : 0;
        for (int i = base; i < base + 4; ++i) if (!glyph_px_[i]) return false;
        for (int i = base; i < base + 4; ++i)
            if (!glyph_img_[i]) { glyph_img_[i] = draw::image(draw_, glyph_px_[i]); if (!glyph_img_[i]) return false; }
        const char* const words[4] = { "SELECT", "MOVE", "CHANGE", path_.empty() ? "CLOSE" : "BACK" };
        const draw::TextStyle word{ .size = 19, .font = font, .bold = true, .shadow = true };
        constexpr float kGlyph = 44.0f;
        float hx = x + w;
        for (int i = 3; i >= 0; --i) {
            hx -= draw_.text_size(words[i], word).w;
            draw_.text(words[i], hx, y + 11, draw::Color(255, 255, 255, 215), word);
            hx -= 4.0f + kGlyph;
            glyph_img_[base + i].draw(hx, y, kGlyph, kGlyph);
            hx -= 18.0f;
        }
        return true;
    }

    static std::string upper(std::string s) {
        for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return s;
    }

    draw::Draw draw_;
    const g6_input_api* in_ = nullptr;
    g6_input_action act_[kActions] = {};
    std::uint64_t next_repeat_[kActions] = {};
    std::string title_;
    std::string owner_;                   // action namespace "menu.<title>": the input modal's owner
    MenuStyle style_;
    bool open_ = false;
    std::vector<std::string> path_;       // open pages below the main page
    std::vector<int> sels_{ 0 };          // selected row per open page (main first)
    std::vector<std::string> building_;   // the page the rows being added belong to
    std::vector<Row> rows_;               // rows of the shown page, this tick
    std::vector<char> selectable_;        // which rows of the shown page could be selected, last tick
    int count_ = 0, last_count_ = 0, top_ = 0, step_ = 0;
    bool accept_ = false, back_ = false;
    std::string pending_open_;
    bool open_pending_ = false;
    draw::Pixels glyph_px_[kGlyphs];      // keyboard select, move, change, back; pad select, move, change, back
    draw::Image glyph_img_[kGlyphs];
    bool pad_mode_ = false;               // the last menu control came from a pad: hints show pad buttons
    bool moved_ = false;
};

}  // namespace g6
