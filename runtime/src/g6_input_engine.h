/*
 * g6_input_engine.h — the input layer's pure logic (sdk/docs/input.md), shared by gta6mod_mock.dll
 * (runtime/src/mock_backend.c) and gta6mod_runtime.dll (runtime/loader/src/input.cpp). No OS calls: the
 * caller samples the host into a g6ie_raw and hands it to g6ie_update once per script tick.
 *
 * Header-only, C11 and C++20: functions are `static inline`. Python has a line-for-line twin
 * (sdk/python/gta6mod/input_engine.py); sdk/tests/python/test_input.py runs both on the same scenarios.
 *
 * Binding text (one action): bindings separated by ',', each binding one to four inputs joined by '+'
 * (modifiers first, the trigger last), each input one token:
 *   PAD_A PAD_B PAD_X PAD_Y PAD_LB PAD_RB PAD_LS PAD_RS PAD_START PAD_BACK PAD_UP PAD_DOWN PAD_LEFT PAD_RIGHT
 *   PAD_LT PAD_RT (triggers), PAD_LS_UP/DOWN/LEFT/RIGHT, PAD_RS_UP/DOWN/LEFT/RIGHT (half stick axes)
 *     PADn_... (n = 0..3) = that XInput slot only; PAD_... = any pad
 *     an axis may carry a threshold: PAD_LT>0.30 (default 0.12 for triggers, 0.50 for sticks)
 *   KEY_<name> (KEY_A..KEY_Z, KEY_0..KEY_9, KEY_F1..KEY_F24, KEY_LSHIFT, ... see kKeyNames) or KEY_0xNN
 *   "" or "none": no binding.
 */
#ifndef G6_INPUT_ENGINE_H
#define G6_INPUT_ENGINE_H

#include "gta6mod/gta6mod.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define G6IE_MAX_ACTIONS  256u
#define G6IE_MAX_BINDINGS 8u
#define G6IE_MAX_CHORD    4u
#define G6IE_NAME         64u
#define G6IE_TEXT         256u
#define G6IE_MAX_OVERRIDES 256u
#define G6IE_MAX_CLAIM_MAP 64u
#define G6IE_MAX_CLAIM_ACTIONS 8u
#define G6IE_MAX_CHORDS_ARMED 64u

#define G6IE_IN_BUTTON 1u
#define G6IE_IN_AXIS   2u
#define G6IE_IN_KEY    3u
#define G6IE_SLOT_ANY  0xFFu

/* axis codes */
enum { G6IE_AX_LT = 0, G6IE_AX_RT, G6IE_AX_LS_UP, G6IE_AX_LS_DOWN, G6IE_AX_LS_LEFT, G6IE_AX_LS_RIGHT,
       G6IE_AX_RS_UP, G6IE_AX_RS_DOWN, G6IE_AX_RS_LEFT, G6IE_AX_RS_RIGHT, G6IE_AX_COUNT };

#define G6IE_TRIGGER_THRESHOLD 0.12f   /* about XInput's XINPUT_GAMEPAD_TRIGGER_THRESHOLD (30/255); our choice */
#define G6IE_STICK_THRESHOLD   0.50f   /* our choice */

typedef struct g6ie_input {
    uint8_t  type;       /* G6IE_IN_* */
    uint8_t  slot;       /* pads: 0..3 or G6IE_SLOT_ANY */
    uint16_t code;       /* button bit, axis code, or virtual key */
    float    threshold;  /* axes */
} g6ie_input;

typedef struct g6ie_binding {
    uint8_t    n;                       /* inputs; in[n-1] is the trigger */
    uint8_t    armed;                   /* trigger down after the modifiers were held at its press */
    uint8_t    trig_was_down;
    uint8_t    latched;                 /* suppressed by a more specific chord until the trigger is up */
    g6ie_input in[G6IE_MAX_CHORD];
} g6ie_binding;

typedef struct g6ie_action {
    uint32_t     used;
    uint32_t     gen;
    uint32_t     kind;
    void*        owner;
    char         name[G6IE_NAME];
    char         label[G6IE_NAME];
    char         defaults[G6IE_TEXT];   /* canonical */
    uint32_t     nb;
    g6ie_binding b[G6IE_MAX_BINDINGS];
    uint32_t     pressed, just_pressed, just_released, claimed;
    float        value;
    uint64_t     press_t, held_ms;
} g6ie_action;

typedef struct g6ie_override { char name[G6IE_NAME]; char text[G6IE_TEXT]; } g6ie_override;

typedef struct g6ie_claim_entry {
    g6ie_input in;
    char       token[32];
    uint32_t   n;
    uint32_t   actions[G6IE_MAX_CLAIM_ACTIONS];   /* game action script keys (joaat of INPUT_*) */
    char       text[G6IE_TEXT];
    uint32_t   sticky;                            /* claimed last tick, input still down */
} g6ie_claim_entry;

typedef struct g6ie_raw {
    g6_pad_state pads[G6_INPUT_MAX_PADS];   /* XInput slots */
    g6_pad_state page;             /* LarpCity's merged pad (docs/larp_input_page_v2.md): every host pad, SDL and HID
                                      ones too; connected = 0 without the page. Counts for PAD_ (any slot) only. */
    uint8_t      keys[256];        /* 1 = down */
} g6ie_raw;

#define G6IE_MAX_INJECTORS 32u

typedef struct g6ie_injector {
    uint32_t     used;
    char         name[G6IE_NAME];
    g6_pad_state pad;              /* G6_PAD_* buttons, clamped axes */
    uint64_t     frame;            /* input frame it was set in; lasts for that frame and the next */
} g6ie_injector;

/* One holder of the input modal (gta6mod.h modal_set): an action namespace, and the plugin that took it (its modals
   end when it unloads). */
typedef struct g6ie_modal {
    uint32_t used;
    char     owner[G6IE_NAME];
    void*    plugin;
} g6ie_modal;

typedef struct g6ie_engine {
    g6ie_action      a[G6IE_MAX_ACTIONS];
    g6ie_override    ov[G6IE_MAX_OVERRIDES];
    uint32_t         nov;
    g6ie_claim_entry cm[G6IE_MAX_CLAIM_MAP];
    uint32_t         ncm;
    g6ie_raw         raw;          /* this frame's snapshot, gate applied */
    g6ie_raw         phys;         /* this frame's snapshot before the gate (claim stickiness) */
    uint32_t         gate;
    uint64_t         frame, time_ms;
    uint32_t         next_gen;
    uint32_t         unsaved;      /* an action registered without an ini line, or a rebind */
    /* host claim words last computed (g6ie_page_claims): what the page holds back, sticky inputs included */
    uint32_t         pc_buttons, pc_flags, pc_keys[8];
    g6ie_injector    inj[G6IE_MAX_INJECTORS];
    g6ie_modal       modal[G6_INPUT_MAX_MODALS];   /* input ABI 1.1: owners holding the input modal */
    g6ie_modal       keymap[G6_INPUT_MAX_KEYMAP_HOLDS];   /* input ABI 1.2: owners holding the host keymap off */
} g6ie_engine;

/* ------------------------------------------------------------------ names */
typedef struct g6ie_name { const char* name; uint16_t code; } g6ie_name;

static const g6ie_name g6ie_kButtons[] = {
    { "A", G6_PAD_A }, { "B", G6_PAD_B }, { "X", G6_PAD_X }, { "Y", G6_PAD_Y }, { "LB", G6_PAD_LB }, { "RB", G6_PAD_RB },
    { "LS", G6_PAD_LS }, { "RS", G6_PAD_RS }, { "START", G6_PAD_START }, { "BACK", G6_PAD_BACK }, { "UP", G6_PAD_UP },
    { "DOWN", G6_PAD_DOWN }, { "LEFT", G6_PAD_LEFT }, { "RIGHT", G6_PAD_RIGHT },
};
static const g6ie_name g6ie_kAxes[] = {
    { "LT", G6IE_AX_LT }, { "RT", G6IE_AX_RT }, { "LS_UP", G6IE_AX_LS_UP }, { "LS_DOWN", G6IE_AX_LS_DOWN },
    { "LS_LEFT", G6IE_AX_LS_LEFT }, { "LS_RIGHT", G6IE_AX_LS_RIGHT }, { "RS_UP", G6IE_AX_RS_UP },
    { "RS_DOWN", G6IE_AX_RS_DOWN }, { "RS_LEFT", G6IE_AX_RS_LEFT }, { "RS_RIGHT", G6IE_AX_RS_RIGHT },
};
/* Windows virtual-key codes. Letters and digits are their ASCII codes; F1..F24 are 0x70..0x87. */
static const g6ie_name g6ie_kKeyNames[] = {
    { "BACKSPACE", 0x08 }, { "TAB", 0x09 }, { "ENTER", 0x0D }, { "PAUSE", 0x13 }, { "CAPSLOCK", 0x14 }, { "ESC", 0x1B },
    { "SPACE", 0x20 }, { "PGUP", 0x21 }, { "PGDN", 0x22 }, { "END", 0x23 }, { "HOME", 0x24 }, { "LEFT", 0x25 },
    { "UP", 0x26 }, { "RIGHT", 0x27 }, { "DOWN", 0x28 }, { "INSERT", 0x2D }, { "DELETE", 0x2E },
    { "NUM0", 0x60 }, { "NUM1", 0x61 }, { "NUM2", 0x62 }, { "NUM3", 0x63 }, { "NUM4", 0x64 }, { "NUM5", 0x65 },
    { "NUM6", 0x66 }, { "NUM7", 0x67 }, { "NUM8", 0x68 }, { "NUM9", 0x69 }, { "NUMMUL", 0x6A }, { "NUMADD", 0x6B },
    { "NUMSUB", 0x6D }, { "NUMDOT", 0x6E }, { "NUMDIV", 0x6F },
    { "LSHIFT", 0xA0 }, { "RSHIFT", 0xA1 }, { "LCTRL", 0xA2 }, { "RCTRL", 0xA3 }, { "LALT", 0xA4 }, { "RALT", 0xA5 },
    { "SEMICOLON", 0xBA }, { "EQUALS", 0xBB }, { "COMMA", 0xBC }, { "MINUS", 0xBD }, { "PERIOD", 0xBE },
    { "SLASH", 0xBF }, { "GRAVE", 0xC0 }, { "LBRACKET", 0xDB }, { "BACKSLASH", 0xDC }, { "RBRACKET", 0xDD },
    { "QUOTE", 0xDE },
};

static inline int g6ie_streq_ci(const char* a, const char* b, size_t n) {
    size_t i;
    for (i = 0; i < n; ++i) {
        char x = a[i], y = b[i];
        if (x >= 'a' && x <= 'z') x = (char)(x - 32);
        if (y >= 'a' && y <= 'z') y = (char)(y - 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
    return b[n] == 0;
}

static inline int g6ie_lookup(const g6ie_name* t, size_t n, const char* s, size_t len, uint16_t* out) {
    size_t i;
    for (i = 0; i < n; ++i)
        if (strlen(t[i].name) == len && g6ie_streq_ci(s, t[i].name, len)) { *out = t[i].code; return 1; }
    return 0;
}

static inline const char* g6ie_name_of(const g6ie_name* t, size_t n, uint16_t code) {
    size_t i;
    for (i = 0; i < n; ++i) if (t[i].code == code) return t[i].name;
    return NULL;
}

#define G6IE_COUNT(a) (sizeof(a) / sizeof((a)[0]))

static inline float g6ie_default_threshold(uint16_t axis) {
    return axis <= G6IE_AX_RT ? G6IE_TRIGGER_THRESHOLD : G6IE_STICK_THRESHOLD;
}

/* One token (no surrounding blanks), e.g. "PAD1_LT>0.4". 1 = ok. */
static inline int g6ie_parse_input(const char* s, size_t len, g6ie_input* out) {
    size_t i, nlen = len;
    const char* gt = NULL;
    memset(out, 0, sizeof *out);
    for (i = 0; i < len; ++i) if (s[i] == '>') { gt = s + i; nlen = i; break; }
    if (nlen > 4 && g6ie_streq_ci(s, "KEY_", 4)) {
        const char* k = s + 4;
        size_t kl = nlen - 4;
        uint16_t code = 0;
        if (gt) return 0;
        out->type = G6IE_IN_KEY;
        if (kl == 1 && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= 'a' && k[0] <= 'z') || (k[0] >= '0' && k[0] <= '9'))) {
            out->code = (uint16_t)(k[0] >= 'a' && k[0] <= 'z' ? k[0] - 32 : k[0]);
            return 1;
        }
        if ((kl == 2 || kl == 3) && (k[0] == 'F' || k[0] == 'f')) {
            unsigned n = 0;
            for (i = 1; i < kl; ++i) { if (k[i] < '0' || k[i] > '9') { n = 0; break; } n = n * 10 + (unsigned)(k[i] - '0'); }
            if (n >= 1 && n <= 24) { out->code = (uint16_t)(0x6F + n); return 1; }
        }
        if (kl > 2 && k[0] == '0' && (k[1] == 'x' || k[1] == 'X')) {
            unsigned v = 0;
            if (kl > 4) return 0;
            for (i = 2; i < kl; ++i) {
                char c = k[i];
                unsigned d = c >= '0' && c <= '9' ? (unsigned)(c - '0') : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10)
                           : c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 99u;
                if (d > 15) return 0;
                v = v * 16 + d;
            }
            if (v < 0x08 || v > 0xFE) return 0;   /* no mouse buttons */
            out->code = (uint16_t)v;
            return 1;
        }
        if (g6ie_lookup(g6ie_kKeyNames, G6IE_COUNT(g6ie_kKeyNames), k, kl, &code)) { out->code = code; return 1; }
        return 0;
    }
    if (nlen > 4 && g6ie_streq_ci(s, "PAD", 3)) {
        const char* p = s + 3;
        size_t pl = nlen - 3;
        uint16_t code = 0;
        out->slot = G6IE_SLOT_ANY;
        if (p[0] >= '0' && p[0] <= '3') { out->slot = (uint8_t)(p[0] - '0'); ++p; --pl; }
        if (pl < 2 || p[0] != '_') return 0;
        ++p; --pl;
        if (g6ie_lookup(g6ie_kButtons, G6IE_COUNT(g6ie_kButtons), p, pl, &code)) {
            if (gt) return 0;
            out->type = G6IE_IN_BUTTON;
            out->code = code;
            return 1;
        }
        if (g6ie_lookup(g6ie_kAxes, G6IE_COUNT(g6ie_kAxes), p, pl, &code)) {
            out->type = G6IE_IN_AXIS;
            out->code = code;
            out->threshold = g6ie_default_threshold(code);
            if (gt) {
                char buf[24];
                char* end = NULL;
                double t;
                size_t tl = len - nlen - 1;
                if (tl == 0 || tl >= sizeof buf) return 0;
                memcpy(buf, gt + 1, tl);
                buf[tl] = 0;
                t = strtod(buf, &end);
                if (!end || *end || !(t > 0.0) || t > 1.0) return 0;
                out->threshold = (float)t;
            }
            return 1;
        }
    }
    return 0;
}

static inline int g6ie_input_eq(const g6ie_input* a, const g6ie_input* b) {
    return a->type == b->type && a->slot == b->slot && a->code == b->code;   /* threshold not part of identity */
}

/* Canonical token. Returns the length written (0 on overflow). */
static inline size_t g6ie_format_input(const g6ie_input* in, char* out, size_t cap) {
    char slot[4] = "";
    const char* nm;
    int n = 0;
    if (in->type != G6IE_IN_KEY && in->slot != G6IE_SLOT_ANY) { slot[0] = (char)('0' + in->slot); slot[1] = 0; }
    if (in->type == G6IE_IN_BUTTON) {
        nm = g6ie_name_of(g6ie_kButtons, G6IE_COUNT(g6ie_kButtons), in->code);
        n = snprintf(out, cap, "PAD%s_%s", slot, nm ? nm : "?");
    } else if (in->type == G6IE_IN_AXIS) {
        nm = g6ie_name_of(g6ie_kAxes, G6IE_COUNT(g6ie_kAxes), in->code);
        if (in->threshold != g6ie_default_threshold(in->code))
            n = snprintf(out, cap, "PAD%s_%s>%.2f", slot, nm ? nm : "?", (double)in->threshold);
        else
            n = snprintf(out, cap, "PAD%s_%s", slot, nm ? nm : "?");
    } else if (in->type == G6IE_IN_KEY) {
        nm = g6ie_name_of(g6ie_kKeyNames, G6IE_COUNT(g6ie_kKeyNames), in->code);
        if ((in->code >= 'A' && in->code <= 'Z') || (in->code >= '0' && in->code <= '9'))
            n = snprintf(out, cap, "KEY_%c", (char)in->code);
        else if (in->code >= 0x70 && in->code <= 0x87)
            n = snprintf(out, cap, "KEY_F%u", (unsigned)(in->code - 0x6F));
        else if (nm)
            n = snprintf(out, cap, "KEY_%s", nm);
        else
            n = snprintf(out, cap, "KEY_0x%02X", (unsigned)in->code);
    }
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

static inline int g6ie_blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/* Parse a bindings text into out[0..cap). Returns the count (0 = unbound) or -1 (err says why). */
static inline int g6ie_parse_bindings(const char* text, g6ie_binding* out, uint32_t cap, char* err, size_t errcap) {
    uint32_t nb = 0;
    const char* p = text ? text : "";
    if (err && errcap) err[0] = 0;
    while (g6ie_blank(*p)) ++p;
    if (!*p) return 0;
    {
        const char* q = p;
        size_t l;
        while (*q && !g6ie_blank(*q)) ++q;
        l = (size_t)(q - p);
        while (g6ie_blank(*q)) ++q;
        if (l == 4 && g6ie_streq_ci(p, "none", 4) && !*q) return 0;
    }
    for (;;) {
        const char* end = p;
        g6ie_binding b;
        memset(&b, 0, sizeof b);
        while (*end && *end != ',') ++end;
        {
            const char* t = p;
            while (t < end) {
                const char* te;
                const char* s;
                size_t l;
                while (t < end && g6ie_blank(*t)) ++t;
                te = t;
                while (te < end && *te != '+') ++te;
                s = te;
                while (s > t && g6ie_blank(s[-1])) --s;
                l = (size_t)(s - t);
                if (l == 0) { if (err) snprintf(err, errcap, "empty input in \"%.*s\"", (int)(end - p), p); return -1; }
                if (b.n >= G6IE_MAX_CHORD) { if (err) snprintf(err, errcap, "more than %u inputs in one binding", G6IE_MAX_CHORD); return -1; }
                if (!g6ie_parse_input(t, l, &b.in[b.n])) { if (err) snprintf(err, errcap, "unknown input \"%.*s\"", (int)l, t); return -1; }
                {
                    uint32_t k;
                    for (k = 0; k < b.n; ++k)
                        if (g6ie_input_eq(&b.in[k], &b.in[b.n])) { if (err) snprintf(err, errcap, "input \"%.*s\" twice in one binding", (int)l, t); return -1; }
                }
                ++b.n;
                if (te < end) {
                    t = te + 1;
                    { const char* u = t; while (u < end && g6ie_blank(*u)) ++u; if (u == end) { if (err) snprintf(err, errcap, "binding ends with '+'"); return -1; } }
                } else {
                    t = end;
                }
            }
        }
        if (b.n == 0) { if (err) snprintf(err, errcap, "empty binding"); return -1; }
        if (nb >= cap) { if (err) snprintf(err, errcap, "more than %u bindings", cap); return -1; }
        b.trig_was_down = 1;   /* a trigger already down when the binding appears counts only from its next press */
        out[nb++] = b;
        if (!*end) break;
        p = end + 1;
    }
    return (int)nb;
}

static inline size_t g6ie_format_bindings(const g6ie_binding* b, uint32_t n, char* out, size_t cap) {
    size_t used = 0;
    uint32_t i, k;
    if (!cap) return 0;
    out[0] = 0;
    for (i = 0; i < n; ++i) {
        for (k = 0; k < b[i].n; ++k) {
            char tok[40];
            size_t l = g6ie_format_input(&b[i].in[k], tok, sizeof tok);
            const char* sep = k ? "+" : (i ? ", " : "");
            size_t sl = strlen(sep);
            if (!l || used + sl + l + 1 > cap) { out[0] = 0; return 0; }
            memcpy(out + used, sep, sl); used += sl;
            memcpy(out + used, tok, l); used += l;
            out[used] = 0;
        }
    }
    return used;
}

/* Canonical form of a text (dst may be the text's own buffer after parsing). -1 = does not parse. */
static inline int g6ie_canonical(const char* text, char* out, size_t cap, char* err, size_t errcap) {
    g6ie_binding b[G6IE_MAX_BINDINGS];
    int n = g6ie_parse_bindings(text, b, G6IE_MAX_BINDINGS, err, errcap);
    if (n < 0) return -1;
    if (n == 0) { if (cap) out[0] = 0; return 0; }
    if (!g6ie_format_bindings(b, (uint32_t)n, out, cap)) { if (err) snprintf(err, errcap, "bindings text too long"); return -1; }
    return n;
}

/* ------------------------------------------------------------------ values */
static inline float g6ie_axis_of(const g6_pad_state* p, uint16_t axis) {
    float v = 0.f;
    switch (axis) {
    case G6IE_AX_LT: v = p->lt; break;
    case G6IE_AX_RT: v = p->rt; break;
    case G6IE_AX_LS_UP: v = p->ly; break;
    case G6IE_AX_LS_DOWN: v = -p->ly; break;
    case G6IE_AX_LS_LEFT: v = -p->lx; break;
    case G6IE_AX_LS_RIGHT: v = p->lx; break;
    case G6IE_AX_RS_UP: v = p->ry; break;
    case G6IE_AX_RS_DOWN: v = -p->ry; break;
    case G6IE_AX_RS_LEFT: v = -p->rx; break;
    case G6IE_AX_RS_RIGHT: v = p->rx; break;
    default: break;
    }
    if (!(v > 0.f)) return 0.f;   /* also NaN */
    return v > 1.f ? 1.f : v;
}

/* Value 0..1 of one input in `r`. */
static inline float g6ie_value(const g6ie_raw* r, const g6ie_input* in) {
    uint32_t s;
    if (in->type == G6IE_IN_KEY) return in->code < 256 && r->keys[in->code] ? 1.f : 0.f;
    if (in->type == G6IE_IN_BUTTON) {
        if (in->slot != G6IE_SLOT_ANY)
            return in->slot < G6_INPUT_MAX_PADS && r->pads[in->slot].connected && (r->pads[in->slot].buttons & in->code) ? 1.f : 0.f;
        if (r->page.connected && (r->page.buttons & in->code)) return 1.f;
        for (s = 0; s < G6_INPUT_MAX_PADS; ++s) if (r->pads[s].connected && (r->pads[s].buttons & in->code)) return 1.f;
        return 0.f;
    }
    if (in->type == G6IE_IN_AXIS) {
        float best = 0.f;
        if (in->slot != G6IE_SLOT_ANY)
            return in->slot < G6_INPUT_MAX_PADS && r->pads[in->slot].connected ? g6ie_axis_of(&r->pads[in->slot], in->code) : 0.f;
        for (s = 0; s < G6_INPUT_MAX_PADS; ++s)
            if (r->pads[s].connected) { float v = g6ie_axis_of(&r->pads[s], in->code); if (v > best) best = v; }
        if (r->page.connected) { float v = g6ie_axis_of(&r->page, in->code); if (v > best) best = v; }
        return best;
    }
    return 0.f;
}

static inline int g6ie_down(const g6ie_raw* r, const g6ie_input* in) {
    const float v = g6ie_value(r, in);
    return in->type == G6IE_IN_AXIS ? v >= in->threshold : v >= 0.5f;
}

/* ------------------------------------------------------------------ actions */
static inline void g6ie_init(g6ie_engine* e) { memset(e, 0, sizeof *e); e->next_gen = 1; }

static inline g6_input_action g6ie_id(const g6ie_engine* e, uint32_t i) {
    return (g6_input_action)((e->a[i].gen << 9) | (i + 1u));
}

static inline g6ie_action* g6ie_get(g6ie_engine* e, g6_input_action id) {
    const uint32_t i = (id & 0x1FFu) - 1u;
    if ((id & 0x1FFu) == 0 || i >= G6IE_MAX_ACTIONS || !e->a[i].used || e->a[i].gen != (id >> 9)) return NULL;
    return &e->a[i];
}

static inline int g6ie_valid_name(const char* s) {
    size_t n = 0;
    if (!s) return 0;
    for (; s[n]; ++n) {
        const char c = s[n];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) return 0;
    }
    return n >= 1 && n < G6IE_NAME;
}

static inline const g6ie_override* g6ie_find_override(const g6ie_engine* e, const char* name) {
    uint32_t i;
    for (i = 0; i < e->nov; ++i) if (strcmp(e->ov[i].name, name) == 0) return &e->ov[i];
    return NULL;
}

static inline void g6ie_copy(char* dst, size_t cap, const char* src) {
    size_t k = 0;
    if (!cap) return;
    for (; src && src[k] && k + 1 < cap; ++k) dst[k] = src[k];
    dst[k] = 0;
}

/* Puts `text` in force on `a` (state released). -1 = does not parse. */
static inline int g6ie_apply(g6ie_action* a, const char* text) {
    g6ie_binding b[G6IE_MAX_BINDINGS];
    const int n = g6ie_parse_bindings(text, b, G6IE_MAX_BINDINGS, NULL, 0);
    if (n < 0) return -1;
    memcpy(a->b, b, sizeof b);
    a->nb = (uint32_t)n;
    return n;
}

/* Registering an existing name again (a reloaded mod) keeps its id, takes the new defaults and owner; a
   different kind is refused. The ini line for the name, if any, wins over the defaults. */
static inline g6_status g6ie_register(g6ie_engine* e, const g6_input_action_desc* d, void* owner, g6_input_action* out,
                                      char* err, size_t errcap) {
    char canon[G6IE_TEXT];
    const g6ie_override* ov;
    uint32_t i, freei = G6IE_MAX_ACTIONS;
    g6ie_action* a = NULL;
    if (out) *out = 0;
    if (err && errcap) err[0] = 0;
    if (!d || d->size < sizeof(g6_input_action_desc) || !g6ie_valid_name(d->name) ||
        (d->kind != G6_INPUT_DIGITAL && d->kind != G6_INPUT_ANALOG)) {
        if (err) snprintf(err, errcap, "bad descriptor (size, name [a-z0-9_.-]{1,63}, or kind)");
        return G6_E_INVALID_ARG;
    }
    if (g6ie_canonical(d->bindings, canon, sizeof canon, err, errcap) < 0) return G6_E_INVALID_ARG;
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        if (e->a[i].used && strcmp(e->a[i].name, d->name) == 0) { a = &e->a[i]; break; }
        if (!e->a[i].used && freei == G6IE_MAX_ACTIONS) freei = i;
    }
    if (a) {
        if (a->kind != d->kind) { if (err) snprintf(err, errcap, "'%s' is registered with another kind", d->name); return G6_E_INVALID_ARG; }
    } else {
        if (freei == G6IE_MAX_ACTIONS) { if (err) snprintf(err, errcap, "action table full (%u)", G6IE_MAX_ACTIONS); return G6_E_INTERNAL; }
        a = &e->a[freei];
        memset(a, 0, sizeof *a);
        a->used = 1;
        a->gen = e->next_gen++ & 0x7FFFFFu;
        if (!a->gen) a->gen = e->next_gen++ & 0x7FFFFFu;
        a->kind = d->kind;
        g6ie_copy(a->name, sizeof a->name, d->name);
    }
    a->owner = owner;
    g6ie_copy(a->label, sizeof a->label, d->label ? d->label : "");
    g6ie_copy(a->defaults, sizeof a->defaults, canon);
    ov = g6ie_find_override(e, a->name);
    if (!ov || g6ie_apply(a, ov->text) < 0) {
        g6ie_apply(a, a->defaults);
        if (!ov) e->unsaved = 1;
    }
    a->pressed = a->just_pressed = a->just_released = 0;
    a->value = 0.f;
    if (out) *out = g6ie_id(e, (uint32_t)(a - e->a));
    return G6_OK;
}

static inline g6_status g6ie_unregister(g6ie_engine* e, g6_input_action id) {
    g6ie_action* a = g6ie_get(e, id);
    if (!a) return G6_E_INVALID_ARG;
    a->used = 0;
    return G6_OK;
}

static inline uint32_t g6ie_unregister_owner(g6ie_engine* e, void* owner) {
    uint32_t i, n = 0;
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) if (e->a[i].used && e->a[i].owner == owner) { e->a[i].used = 0; ++n; }
    for (i = 0; i < G6_INPUT_MAX_MODALS; ++i) if (e->modal[i].used && e->modal[i].plugin == owner) e->modal[i].used = 0;
    for (i = 0; i < G6_INPUT_MAX_KEYMAP_HOLDS; ++i)
        if (e->keymap[i].used && e->keymap[i].plugin == owner) e->keymap[i].used = 0;
    return n;
}

/* ---------------------------------------------------------------- the input modal (input ABI 1.1) */
/* 1 when `name` (an action name or an injection source) belongs to `owner`: equal, or "owner." followed by more. */
static inline int g6ie_belongs(const char* owner, const char* name) {
    const size_t n = strlen(owner);
    return strncmp(name, owner, n) == 0 && (name[n] == 0 || name[n] == '.');
}
static inline uint32_t g6ie_modal_count(const g6ie_engine* e) {
    uint32_t i, n = 0;
    for (i = 0; i < G6_INPUT_MAX_MODALS; ++i) n += e->modal[i].used ? 1u : 0u;
    return n;
}
/* 1 when `name` reads live under the modal: no modal is held, or `name` belongs to one of the holders. */
static inline int g6ie_modal_live(const g6ie_engine* e, const char* name) {
    uint32_t i, any = 0;
    for (i = 0; i < G6_INPUT_MAX_MODALS; ++i) {
        if (!e->modal[i].used) continue;
        any = 1;
        if (g6ie_belongs(e->modal[i].owner, name)) return 1;
    }
    return !any;
}
/* A table of owners (the modal, the host keymap holds): take (active 1) or give back `owner`. */
static inline g6_status g6ie_hold_set(g6ie_modal* t, uint32_t n, const char* owner, int32_t active, void* plugin) {
    uint32_t i, freei = n;
    if (!g6ie_valid_name(owner)) return G6_E_INVALID_ARG;
    for (i = 0; i < n; ++i) {
        if (t[i].used && strcmp(t[i].owner, owner) == 0) {
            if (!active) t[i].used = 0;
            return G6_OK;
        }
        if (!t[i].used && freei == n) freei = i;
    }
    if (!active) return G6_OK;
    if (freei == n) return G6_E_INTERNAL;
    t[freei].used = 1;
    t[freei].plugin = plugin;
    g6ie_copy(t[freei].owner, sizeof t[freei].owner, owner);
    return G6_OK;
}
static inline int32_t g6ie_hold_held(const g6ie_modal* t, uint32_t n, const char* owner) {
    uint32_t i, count = 0;
    for (i = 0; i < n; ++i) {
        if (!t[i].used) continue;
        if (!owner) ++count;
        else if (strcmp(t[i].owner, owner) == 0) return 1;
    }
    return owner ? 0 : (int32_t)count;
}
static inline g6_status g6ie_modal_set(g6ie_engine* e, const char* owner, int32_t active, void* plugin) {
    return g6ie_hold_set(e->modal, G6_INPUT_MAX_MODALS, owner, active, plugin);
}
static inline int32_t g6ie_modal_held(const g6ie_engine* e, const char* owner) {
    return g6ie_hold_held(e->modal, G6_INPUT_MAX_MODALS, owner);
}
static inline void g6ie_modal_clear(g6ie_engine* e) {
    uint32_t i;
    for (i = 0; i < G6_INPUT_MAX_MODALS; ++i) e->modal[i].used = 0;
}

/* ---------------------------------------------------------------- the host keymap (input ABI 1.2) */
static inline g6_status g6ie_keymap_set(g6ie_engine* e, const char* owner, int32_t active, void* plugin) {
    return g6ie_hold_set(e->keymap, G6_INPUT_MAX_KEYMAP_HOLDS, owner, active, plugin);
}
static inline int32_t g6ie_keymap_held(const g6ie_engine* e, const char* owner) {
    return g6ie_hold_held(e->keymap, G6_INPUT_MAX_KEYMAP_HOLDS, owner);
}
static inline void g6ie_keymap_clear(g6ie_engine* e) {
    uint32_t i;
    for (i = 0; i < G6_INPUT_MAX_KEYMAP_HOLDS; ++i) e->keymap[i].used = 0;
}
/* Whether the host keymap is held off this frame: some owner holds it and the gate is not UNFOCUSED or STOPPED
   (the overlay menu and the modal keep it: the title then gets no keyboard pad while a menu has the input). */
static inline int g6ie_keymap_live(const g6ie_engine* e) {
    return g6ie_keymap_held(e, NULL) > 0 && !(e->gate & (G6_INPUT_GATE_UNFOCUSED | G6_INPUT_GATE_STOPPED));
}

static inline g6_status g6ie_find(g6ie_engine* e, const char* name, g6_input_action* out) {
    uint32_t i;
    if (out) *out = 0;
    if (!name || !out) return G6_E_INVALID_ARG;
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i)
        if (e->a[i].used && strcmp(e->a[i].name, name) == 0) { *out = g6ie_id(e, i); return G6_OK; }
    return G6_E_INVALID_ARG;
}

/* Sets (text != NULL) or removes (NULL) the override for `name`. 0 = table full. */
static inline int g6ie_set_override(g6ie_engine* e, const char* name, const char* text) {
    uint32_t i;
    for (i = 0; i < e->nov; ++i) {
        if (strcmp(e->ov[i].name, name) != 0) continue;
        if (text) g6ie_copy(e->ov[i].text, sizeof e->ov[i].text, text);
        else { e->ov[i] = e->ov[e->nov - 1]; --e->nov; }
        return 1;
    }
    if (!text) return 1;
    if (e->nov >= G6IE_MAX_OVERRIDES) return 0;
    g6ie_copy(e->ov[e->nov].name, sizeof e->ov[e->nov].name, name);
    g6ie_copy(e->ov[e->nov].text, sizeof e->ov[e->nov].text, text);
    ++e->nov;
    return 1;
}

static inline g6_status g6ie_rebind(g6ie_engine* e, g6_input_action id, const char* text, char* err, size_t errcap) {
    char canon[G6IE_TEXT];
    g6ie_action* a = g6ie_get(e, id);
    if (!a) return G6_E_INVALID_ARG;
    if (!text) {
        g6ie_set_override(e, a->name, NULL);
        g6ie_apply(a, a->defaults);
    } else {
        if (g6ie_canonical(text, canon, sizeof canon, err, errcap) < 0) return G6_E_INVALID_ARG;
        if (!g6ie_set_override(e, a->name, canon)) return G6_E_INTERNAL;
        g6ie_apply(a, canon);
    }
    e->unsaved = 1;
    return G6_OK;
}

static inline g6_status g6ie_bindings_text(g6ie_engine* e, g6_input_action id, char* buf, size_t cap) {
    const g6ie_action* a = g6ie_get(e, id);
    if (!a || !buf || !cap) return G6_E_INVALID_ARG;
    if (a->nb == 0) { buf[0] = 0; return G6_OK; }
    return g6ie_format_bindings(a->b, a->nb, buf, cap) ? G6_OK : G6_E_INVALID_ARG;
}

/* ------------------------------------------------------------------ the frame */
static inline uint32_t g6ie_mods_held(const g6ie_raw* r, const g6ie_binding* b) {
    uint32_t k;
    for (k = 0; k + 1 < b->n; ++k) if (!g6ie_down(r, &b->in[k])) return 0;
    return 1;
}

/* Modifiers of `small` are a strict subset of those of `big` (same trigger checked by the caller). */
static inline int g6ie_strict_subset(const g6ie_binding* small, const g6ie_binding* big) {
    uint32_t i, k;
    if (small->n >= big->n) return 0;
    for (i = 0; i + 1 < small->n; ++i) {
        int found = 0;
        for (k = 0; k + 1 < big->n; ++k) if (g6ie_input_eq(&small->in[i], &big->in[k])) { found = 1; break; }
        if (!found) return 0;
    }
    return 1;
}

static inline void g6ie_gate_pad(g6_pad_state* p) {
    const uint32_t c = p->connected, q = p->sequence, sz = p->size;
    memset(p, 0, sizeof *p);
    p->size = sz;
    p->connected = c;
    p->sequence = q;
}

static inline void g6ie_gate_raw(g6ie_raw* r) {
    uint32_t s;
    for (s = 0; s < G6_INPUT_MAX_PADS; ++s) g6ie_gate_pad(&r->pads[s]);
    g6ie_gate_pad(&r->page);
    memset(r->keys, 0, sizeof r->keys);
}

/* One input frame: `raw` is the host's state (NULL = nothing down), `gate` the G6_INPUT_GATE_* bits (non-zero:
   everything reads released). */
static inline void g6ie_update(g6ie_engine* e, const g6ie_raw* raw, uint32_t gate, uint64_t now_ms) {
    const g6ie_binding* chords[G6IE_MAX_CHORDS_ARMED];
    uint32_t nchords = 0, i, j, k;
    if (raw) e->phys = *raw; else memset(&e->phys, 0, sizeof e->phys);
    e->raw = e->phys;
    e->gate = gate;
    if (gate) g6ie_gate_raw(&e->raw);
    ++e->frame;
    e->time_ms = now_ms;
    /* 1. arm each binding */
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        g6ie_action* a = &e->a[i];
        int shut;
        if (!a->used) continue;
        shut = gate || !g6ie_modal_live(e, a->name);   /* the gate, or the input modal of another owner */
        for (j = 0; j < a->nb; ++j) {
            g6ie_binding* b = &a->b[j];
            const int down = shut ? 0 : g6ie_down(&e->raw, &b->in[b->n - 1]);
            const uint32_t held = g6ie_mods_held(&e->raw, b);
            if (!down) { b->armed = 0; b->latched = 0; }
            else if (!b->trig_was_down) b->armed = (uint8_t)held;
            else if (!held) b->armed = 0;
            /* while gated, count every trigger as held: one still down when the gate opens needs a new press */
            b->trig_was_down = (uint8_t)(shut ? 1 : down);
            if (b->armed && b->n > 1 && nchords < G6IE_MAX_CHORDS_ARMED) chords[nchords++] = b;
        }
    }
    /* 2. the most specific chord wins; the loser stays out until its trigger is released */
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        g6ie_action* a = &e->a[i];
        if (!a->used) continue;
        for (j = 0; j < a->nb; ++j) {
            g6ie_binding* b = &a->b[j];
            if (!b->armed || b->latched) continue;
            for (k = 0; k < nchords; ++k)
                if (chords[k] != b && g6ie_input_eq(&chords[k]->in[chords[k]->n - 1], &b->in[b->n - 1]) &&
                    g6ie_strict_subset(b, chords[k])) { b->latched = 1; break; }
        }
    }
    /* 3. action state */
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        g6ie_action* a = &e->a[i];
        uint32_t pressed = 0;
        float value = 0.f;
        if (!a->used) continue;
        for (j = 0; j < a->nb; ++j) {
            const g6ie_binding* b = &a->b[j];
            const int live = b->armed && !b->latched;
            if (live) pressed = 1;
            /* (the gate already zeroed e->raw; the modal of another owner reads 0 here) */
            if (a->kind == G6_INPUT_ANALOG && g6ie_modal_live(e, a->name)) {
                float v = 0.f;
                if (b->n == 1 ? !b->latched : live) v = g6ie_value(&e->raw, &b->in[b->n - 1]);
                if (v > value) value = v;
            }
        }
        if (a->kind == G6_INPUT_DIGITAL) value = pressed ? 1.f : 0.f;
        a->just_pressed = pressed && !a->pressed;
        a->just_released = !pressed && a->pressed;
        if (a->just_pressed) a->press_t = now_ms;
        a->held_ms = (pressed || a->just_released) ? now_ms - a->press_t : 0;
        a->pressed = pressed;
        a->value = value;
    }
}

static inline g6_status g6ie_state(g6ie_engine* e, g6_input_action id, g6_input_action_state* out) {
    const g6ie_action* a = g6ie_get(e, id);
    if (!out || out->size < sizeof(g6_input_action_state)) return G6_E_INVALID_ARG;
    if (!a) return G6_E_INVALID_ARG;
    out->pressed = a->pressed;
    out->just_pressed = a->just_pressed;
    out->just_released = a->just_released;
    out->value = a->value;
    out->claimed = a->claimed;
    out->held_ms = a->held_ms;
    out->frame = e->frame;
    return G6_OK;
}

static inline g6_status g6ie_pad_state(const g6ie_engine* e, uint32_t slot, g6_pad_state* out) {
    uint32_t s;
    if (!out || out->size < sizeof(g6_pad_state)) return G6_E_INVALID_ARG;
    if (slot < G6_INPUT_MAX_PADS) {
        *out = e->raw.pads[slot];
        out->size = sizeof(g6_pad_state);
        return G6_OK;
    }
    if (slot != G6_PAD_ANY) return G6_E_INVALID_ARG;
    memset(out, 0, sizeof *out);
    out->size = sizeof(g6_pad_state);
    for (s = 0; s <= G6_INPUT_MAX_PADS; ++s) {
        const g6_pad_state* p = s < G6_INPUT_MAX_PADS ? &e->raw.pads[s] : &e->raw.page;
        float* dst[6];
        const float src[6] = { p->lt, p->rt, p->lx, p->ly, p->rx, p->ry };
        uint32_t k;
        if (!p->connected) continue;
        dst[0] = &out->lt; dst[1] = &out->rt; dst[2] = &out->lx; dst[3] = &out->ly; dst[4] = &out->rx; dst[5] = &out->ry;
        out->connected = 1;
        out->buttons |= p->buttons;
        out->sequence += p->sequence;
        for (k = 0; k < 6; ++k) {
            const float a = src[k] < 0 ? -src[k] : src[k], b = *dst[k] < 0 ? -*dst[k] : *dst[k];
            if (a > b) *dst[k] = src[k];
        }
    }
    return G6_OK;
}

/* Keys some binding uses: out[vk] = 1. */
static inline void g6ie_key_interest(const g6ie_engine* e, uint8_t out[256]) {
    uint32_t i, j, k;
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        const g6ie_action* a = &e->a[i];
        if (!a->used) continue;
        for (j = 0; j < a->nb; ++j)
            for (k = 0; k < a->b[j].n; ++k)
                if (a->b[j].in[k].type == G6IE_IN_KEY && a->b[j].in[k].code < 256) out[a->b[j].in[k].code] = 1;
    }
}

/* ------------------------------------------------------------------ claims */
static inline g6_status g6ie_claim_set(g6ie_engine* e, g6_input_action id, int32_t active) {
    g6ie_action* a = g6ie_get(e, id);
    if (!a) return G6_E_INVALID_ARG;
    a->claimed = active ? 1u : 0u;
    return G6_OK;
}

/* Whether `in` belongs to a binding of a claimed action. */
static inline int g6ie_input_claimed(const g6ie_engine* e, const g6ie_input* in) {
    uint32_t i, j, k;
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        const g6ie_action* a = &e->a[i];
        if (!a->used || !a->claimed || !g6ie_modal_live(e, a->name)) continue;   /* suspended under another owner's modal */
        for (j = 0; j < a->nb; ++j)
            for (k = 0; k < a->b[j].n; ++k) {
                const g6ie_input* x = &a->b[j].in[k];
                /* a claim of PAD_RB also covers PAD0_RB and the reverse: same button, either slot form */
                if (x->type == in->type && x->code == in->code &&
                    (x->type == G6IE_IN_KEY || x->slot == in->slot || x->slot == G6IE_SLOT_ANY || in->slot == G6IE_SLOT_ANY))
                    return 1;
            }
    }
    return 0;
}

/* The game actions to disable this tick (claim fallback (b), docs/input.md): those the [claim_actions] map gives
   for every input of a claimed action, and for an input that stays down after its claim ended (until it is
   released, so the game does not see a fresh press). Call once per tick after g6ie_update. Returns the count. */
static inline uint32_t g6ie_claim_disables(g6ie_engine* e, uint32_t* out, uint32_t cap) {
    uint32_t i, k, n = 0;
    for (i = 0; i < e->ncm; ++i) {
        g6ie_claim_entry* c = &e->cm[i];
        const int claimed = g6ie_input_claimed(e, &c->in);
        const int down = g6ie_down(&e->phys, &c->in);
        const int on = claimed || (c->sticky && down);
        c->sticky = (uint32_t)(on && down);
        if (!on) continue;
        for (k = 0; k < c->n; ++k) {
            uint32_t m, dup = 0;
            for (m = 0; m < n; ++m) if (out[m] == c->actions[k]) { dup = 1; break; }
            if (!dup && n < cap) out[n++] = c->actions[k];
        }
    }
    return n;
}

/* ------------------------------------------------------------------ ini */
/* joaat, lower-cased (GET_HASH_KEY). */
static inline uint32_t g6ie_joaat_n(const char* s, size_t n) {
    uint32_t h = 0;
    size_t i;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32);
        h += c; h += h << 10; h ^= h >> 6;
    }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}

/* "INPUT_VEH_HORN, 0x1234ABCD" -> script keys. -1 = a bad item. */
static inline int g6ie_parse_game_actions(const char* text, uint32_t* out, uint32_t cap) {
    uint32_t n = 0;
    const char* p = text;
    while (*p) {
        const char* s;
        const char* q;
        size_t l;
        while (g6ie_blank(*p) || *p == ',') ++p;
        if (!*p) break;
        s = p;
        while (*p && *p != ',') ++p;
        q = p;
        while (q > s && g6ie_blank(q[-1])) --q;
        l = (size_t)(q - s);
        if (n >= cap) return -1;
        if (l > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            char buf[16];
            char* end = NULL;
            unsigned long long v;
            if (l >= sizeof buf) return -1;
            memcpy(buf, s, l);
            buf[l] = 0;
            v = strtoull(buf, &end, 16);
            if (!end || *end || v > 0xFFFFFFFFull) return -1;
            out[n++] = (uint32_t)v;
        } else if (l > 6 && g6ie_streq_ci(s, "INPUT_", 6)) {
            size_t i;
            for (i = 0; i < l; ++i) {
                const char c = s[i];
                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return -1;
            }
            out[n++] = g6ie_joaat_n(s, l);
        } else {
            return -1;
        }
    }
    return (int)n;
}

/* Reads gta6mod_input.ini text: [bindings] name = text, [claim_actions] INPUT_TOKEN = game actions. Replaces
   the overrides and the claim map, re-applies the overrides to registered actions. Bad lines are skipped and
   counted; the first one is described in `err`. Returns the number of bad lines. */
static inline uint32_t g6ie_ini_parse(g6ie_engine* e, const char* text, char* err, size_t errcap) {
    enum { NONE, BINDINGS, CLAIMS } sec = NONE;
    uint32_t bad = 0, line = 0, i;
    const char* p = text ? text : "";
    if (err && errcap) err[0] = 0;
    e->nov = 0;
    e->ncm = 0;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;
    while (*p) {
        const char* ls = p;
        const char* le;
        const char* eq;
        char key[G6IE_TEXT], val[G6IE_TEXT];
        size_t kl, vl;
        while (*p && *p != '\n') ++p;
        le = p;
        if (*p) ++p;
        ++line;
        while (ls < le && g6ie_blank(*ls)) ++ls;
        while (le > ls && g6ie_blank(le[-1])) --le;
        if (ls == le || *ls == ';' || *ls == '#') continue;
        if (*ls == '[') {
            const size_t l = (size_t)(le - ls);
            sec = l == 10 && g6ie_streq_ci(ls, "[bindings]", 10) ? BINDINGS
                : l == 15 && g6ie_streq_ci(ls, "[claim_actions]", 15) ? CLAIMS : NONE;
            continue;
        }
        if (sec == NONE) continue;
        eq = ls;
        while (eq < le && *eq != '=') ++eq;
        if (eq == le) { if (!bad++ && err) snprintf(err, errcap, "line %u: no '='", line); continue; }
        {
            const char* ke = eq;
            const char* vs = eq + 1;
            while (ke > ls && g6ie_blank(ke[-1])) --ke;
            while (vs < le && g6ie_blank(*vs)) ++vs;
            kl = (size_t)(ke - ls);
            vl = (size_t)(le - vs);
            if (kl == 0 || kl >= sizeof key || vl >= sizeof val) { if (!bad++ && err) snprintf(err, errcap, "line %u: too long", line); continue; }
            memcpy(key, ls, kl); key[kl] = 0;
            memcpy(val, vs, vl); val[vl] = 0;
        }
        if (sec == BINDINGS) {
            char canon[G6IE_TEXT], why[128];
            if (!g6ie_valid_name(key)) { if (!bad++ && err) snprintf(err, errcap, "line %u: bad action name '%s'", line, key); continue; }
            if (g6ie_canonical(val, canon, sizeof canon, why, sizeof why) < 0) {
                if (!bad++ && err) snprintf(err, errcap, "line %u (%s): %s", line, key, why);
                continue;
            }
            if (!g6ie_set_override(e, key, canon)) { if (!bad++ && err) snprintf(err, errcap, "line %u: too many lines", line); }
        } else {
            g6ie_claim_entry c;
            int n;
            memset(&c, 0, sizeof c);
            if (!g6ie_parse_input(key, kl, &c.in)) { if (!bad++ && err) snprintf(err, errcap, "line %u: unknown input '%s'", line, key); continue; }
            n = g6ie_parse_game_actions(val, c.actions, G6IE_MAX_CLAIM_ACTIONS);
            if (n < 0) { if (!bad++ && err) snprintf(err, errcap, "line %u (%s): want INPUT_* names or 0x hashes, at most %u", line, key, G6IE_MAX_CLAIM_ACTIONS); continue; }
            if (e->ncm >= G6IE_MAX_CLAIM_MAP) { if (!bad++ && err) snprintf(err, errcap, "line %u: too many claim lines", line); continue; }
            c.n = (uint32_t)n;
            g6ie_format_input(&c.in, c.token, sizeof c.token);
            g6ie_copy(c.text, sizeof c.text, val);
            e->cm[e->ncm++] = c;
        }
    }
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
        g6ie_action* a = &e->a[i];
        const g6ie_override* ov;
        if (!a->used) continue;
        ov = g6ie_find_override(e, a->name);
        if (!ov || g6ie_apply(a, ov->text) < 0) { g6ie_apply(a, a->defaults); if (!ov) e->unsaved = 1; }
    }
    return bad;
}

static inline int g6ie_cmp_names(const char* a, const char* b) { return strcmp(a, b); }

/* The file text: every registered action (its bindings in force) and every other [bindings] line read, sorted by
   name, then the [claim_actions] lines. Returns the length, 0 when cap is too small. */
static inline size_t g6ie_ini_write(const g6ie_engine* e, char* out, size_t cap) {
    const char* names[G6IE_MAX_ACTIONS + G6IE_MAX_OVERRIDES];
    uint32_t n = 0, i, j;
    size_t used = 0;
#define G6IE_PUT(...) do { int w_ = snprintf(out + used, cap - used, __VA_ARGS__); \
                           if (w_ < 0 || (size_t)w_ >= cap - used) return 0; used += (size_t)w_; } while (0)
    if (!cap) return 0;
    out[0] = 0;
    for (i = 0; i < G6IE_MAX_ACTIONS; ++i) if (e->a[i].used) names[n++] = e->a[i].name;
    for (i = 0; i < e->nov; ++i) {
        int dup = 0;
        for (j = 0; j < n; ++j) if (strcmp(names[j], e->ov[i].name) == 0) { dup = 1; break; }
        if (!dup) names[n++] = e->ov[i].name;
    }
    for (i = 1; i < n; ++i)
        for (j = i; j > 0 && g6ie_cmp_names(names[j - 1], names[j]) > 0; --j) { const char* t = names[j]; names[j] = names[j - 1]; names[j - 1] = t; }
    G6IE_PUT("; gta6mod input bindings (sdk/docs/input.md). One line per mod action: name = bindings.\n"
             "; Bindings: comma-separated; a chord joins inputs with '+' (modifiers first). Inputs: PAD_A .. PAD_RB, PAD_LT>0.30,\n"
             "; PAD_LS_UP, PAD0_RB (one XInput slot), KEY_A, KEY_F5, KEY_LSHIFT, KEY_0x45. \"none\" = unbound.\n"
             "; Defaults are each mod's choice, not the game's (its own default buttons are unknown, G-096).\n"
             "[bindings]\n");
    for (i = 0; i < n; ++i) {
        const g6ie_action* a = NULL;
        uint32_t k;
        char text[G6IE_TEXT];
        for (k = 0; k < G6IE_MAX_ACTIONS; ++k) if (e->a[k].used && strcmp(e->a[k].name, names[i]) == 0) { a = &e->a[k]; break; }
        if (a) {
            if (a->nb == 0) g6ie_copy(text, sizeof text, "none");
            else if (!g6ie_format_bindings(a->b, a->nb, text, sizeof text)) return 0;
            if (a->label[0]) G6IE_PUT("; %s (default: %s)\n", a->label, a->defaults[0] ? a->defaults : "none");
            else G6IE_PUT("; default: %s\n", a->defaults[0] ? a->defaults : "none");
        } else {
            const g6ie_override* ov = g6ie_find_override(e, names[i]);
            g6ie_copy(text, sizeof text, ov && ov->text[0] ? ov->text : "none");
        }
        G6IE_PUT("%s = %s\n", names[i], text);
    }
    G6IE_PUT("\n; While a mod claims an action, the game actions listed for each of its inputs are disabled every tick\n"
             "; (DISABLE_CONTROL_ACTION): INPUT = INPUT_NAME, 0xHASH. Which game action a pad button or key triggers is not\n"
             "; known yet (gap G-096), so nothing is listed by default and a claim does not stop the game seeing the input.\n"
             "[claim_actions]\n");
    for (i = 0; i < e->ncm; ++i) G6IE_PUT("%s = %s\n", e->cm[i].token, e->cm[i].text);
#undef G6IE_PUT
    return used;
}


/* ------------------------------------------------------------------ LarpCity's shared input page v2
 * docs/larp_input_page_v2.md is the contract. Button bits on the page are GameInput's (LarpCity's), never
 * XInput's: g6ie_gi_from_xinput / g6ie_xinput_from_gi convert. Every field is a naturally aligned 32-bit word,
 * read and written as one access (volatile) with compiler barriers around the ordered ones; x64 keeps stores in
 * order and loads in order, so a barrier is all Release/Acquire need there. */
#define G6IE_PAGE_ADDRESS     0x5A524F580000ull
#define G6IE_PAGE_MAGIC       0x5A524F58u
#define G6IE_PAGE_EXT_MAGIC   0x4C433647u
#define G6IE_PAGE_CLAIM_LT    0x1u
#define G6IE_PAGE_CLAIM_RT    0x2u
#define G6IE_PAGE_HOST_KEYMAP_OFF 0x4u   /* extension 2: LarpCity's key-to-pad mapping steps aside */

typedef struct g6ie_page {
    uint32_t magic, version, buttons, menu_open, heartbeat;         /* 0x00 v1 */
    uint32_t r0[11];                                                /* 0x14 */
    uint32_t ext_magic, ext_version, claim_buttons, claim_heartbeat; /* 0x40 */
    uint32_t claim_flags, r1;                                       /* 0x50 */
    float    pad0[6];                                               /* 0x58 lt rt lx ly rx ry, before claims */
    uint32_t published_seq, pad_source, r2[2];                      /* 0x70 */
    uint32_t claim_keys[8];                                         /* 0x80 */
    uint32_t keys_down[8];                                          /* 0xA0 */
    uint32_t inject_seq, inject_buttons;                            /* 0xC0 */
    float    inject_axes[6];                                        /* 0xC8 */
    uint32_t inject_slot, r3;                                       /* 0xE0 */
    uint32_t r4[6];                                                 /* 0xE8 */
    uint32_t keys_pressed[8];                                       /* 0x100 extension 2: taps, LarpCity ORs, we take */
} g6ie_page;

#if defined(__cplusplus)
static_assert(offsetof(g6ie_page, ext_magic) == 0x40 && offsetof(g6ie_page, pad0) == 0x58 &&
              offsetof(g6ie_page, published_seq) == 0x70 && offsetof(g6ie_page, claim_keys) == 0x80 &&
              offsetof(g6ie_page, keys_down) == 0xA0 && offsetof(g6ie_page, inject_seq) == 0xC0 &&
              offsetof(g6ie_page, inject_axes) == 0xC8 && offsetof(g6ie_page, inject_slot) == 0xE0 &&
              offsetof(g6ie_page, keys_pressed) == 0x100 && sizeof(g6ie_page) == 0x120,
              "page layout: docs/larp_input_page_v2.md");
#else
_Static_assert(offsetof(g6ie_page, ext_magic) == 0x40 && offsetof(g6ie_page, pad0) == 0x58 &&
               offsetof(g6ie_page, published_seq) == 0x70 && offsetof(g6ie_page, claim_keys) == 0x80 &&
               offsetof(g6ie_page, keys_down) == 0xA0 && offsetof(g6ie_page, inject_seq) == 0xC0 &&
               offsetof(g6ie_page, inject_axes) == 0xC8 && offsetof(g6ie_page, inject_slot) == 0xE0 &&
               offsetof(g6ie_page, keys_pressed) == 0x100 && sizeof(g6ie_page) == 0x120,
               "page layout: docs/larp_input_page_v2.md");
#endif

#if defined(_MSC_VER)
#include <intrin.h>
#define G6IE_BARRIER() _ReadWriteBarrier()
#define G6IE_XCHG0(p) ((uint32_t)_InterlockedExchange((volatile long*)(p), 0))
#else
#define G6IE_BARRIER() __asm__ __volatile__("" ::: "memory")
#define G6IE_XCHG0(p) __atomic_exchange_n((p), 0u, __ATOMIC_ACQ_REL)
#endif

typedef volatile g6ie_page g6ie_vpage;

/* XInput wButtons (G6_PAD_*) <-> GameInput button bits (the page's). */
static const uint16_t g6ie_kBitMap[14][2] = {
    { G6_PAD_START, 0x1 }, { G6_PAD_BACK, 0x2 }, { G6_PAD_A, 0x4 }, { G6_PAD_B, 0x8 }, { G6_PAD_X, 0x10 },
    { G6_PAD_Y, 0x20 }, { G6_PAD_UP, 0x40 }, { G6_PAD_DOWN, 0x80 }, { G6_PAD_LEFT, 0x100 }, { G6_PAD_RIGHT, 0x200 },
    { G6_PAD_LB, 0x400 }, { G6_PAD_RB, 0x800 }, { G6_PAD_LS, 0x1000 }, { G6_PAD_RS, 0x2000 },
};
static inline uint32_t g6ie_gi_from_xinput(uint32_t x) {
    uint32_t i, g = 0;
    for (i = 0; i < 14; ++i) if (x & g6ie_kBitMap[i][0]) g |= g6ie_kBitMap[i][1];
    return g;
}
static inline uint32_t g6ie_xinput_from_gi(uint32_t g) {
    uint32_t i, x = 0;
    for (i = 0; i < 14; ++i) if (g & g6ie_kBitMap[i][1]) x |= g6ie_kBitMap[i][0];
    return x;
}

/* The page carries the v1 header and extension version 1 or later (the caller has checked the memory is mapped
   and readable, e.g. VirtualQuery). */
static inline int g6ie_page_ok(const g6ie_vpage* p) {
    uint32_t m, em, ev;
    if (!p) return 0;
    m = p->magic;
    G6IE_BARRIER();
    if (m != G6IE_PAGE_MAGIC) return 0;
    em = p->ext_magic;
    G6IE_BARRIER();
    ev = p->ext_version;
    return em == G6IE_PAGE_EXT_MAGIC && ev >= 1;
}

static inline float g6ie_finite_clamp(float v, float lo, float hi) {
    if (!(v == v) || v > 3.0e38f || v < -3.0e38f) return 0.f;
    return v < lo ? lo : v > hi ? hi : v;
}

/* LarpCity's published state. published_seq (0x70) is a seqlock over host pad 0's axes (0x58..0x6F), the source
   (0x74) and keys_down: read it, the fields, it again; a read that moved or was odd is retried (up to four times).
   0x08 (the host pads' buttons OR-ed over the slots) is outside the lock (Z-ROX v1) and read with each try.
   On success: pad = those buttons (as G6_PAD_*) and pad 0's axes, connected when a host pad is in slot 0
   (source 1..3) or some host pad holds a button; keys = LarpCity's key set (empty while it is unfocused or its
   overlay or prewarm owns the input; the axes then read 0 too). Returns 1. When no try was consistent, returns 0
   and leaves pad and keys unchanged: the caller keeps its last good snapshot. */
static inline int g6ie_page_read(const g6ie_vpage* p, g6_pad_state* pad, uint8_t keys[256]) {
    int tries;
    uint32_t i, words[8] = { 0 }, buttons = 0, seq = 0, source = 0;
    float ax[6] = { 0 };
    for (tries = 0; tries < 4; ++tries) {
        const uint32_t s1 = p->published_seq;
        G6IE_BARRIER();
        if (s1 & 1u) continue;
        buttons = p->buttons;
        source = p->pad_source;
        for (i = 0; i < 6; ++i) ax[i] = p->pad0[i];
        for (i = 0; i < 8; ++i) words[i] = p->keys_down[i];
        G6IE_BARRIER();
        seq = p->published_seq;
        if (seq == s1) break;
    }
    if (tries == 4) return 0;
    memset(pad, 0, sizeof *pad);
    pad->size = sizeof *pad;
    pad->connected = (source >= 1 && source <= 3) || buttons != 0;
    pad->sequence = seq;
    pad->buttons = g6ie_xinput_from_gi(buttons);
    pad->lt = g6ie_finite_clamp(ax[0], 0.f, 1.f);
    pad->rt = g6ie_finite_clamp(ax[1], 0.f, 1.f);
    pad->lx = g6ie_finite_clamp(ax[2], -1.f, 1.f);
    pad->ly = g6ie_finite_clamp(ax[3], -1.f, 1.f);
    pad->rx = g6ie_finite_clamp(ax[4], -1.f, 1.f);
    pad->ry = g6ie_finite_clamp(ax[5], -1.f, 1.f);
    if (keys) for (i = 0; i < 256; ++i) keys[i] = (uint8_t)((words[i / 32] >> (i % 32)) & 1u);
    return 1;
}

/* The page's extension version (0 when the extension is missing). */
static inline uint32_t g6ie_page_ext(const g6ie_vpage* p) {
    uint32_t em, ev;
    if (!p) return 0;
    em = p->ext_magic;
    G6IE_BARRIER();
    ev = p->ext_version;
    return em == G6IE_PAGE_EXT_MAGIC ? ev : 0u;
}

/* Extension 2: takes LarpCity's keys_pressed (0x100, the keys that went down since we last took them, set by its 8 ms
   poll) and marks them down in `keys`, so a tap between two snapshots reads down for one input frame. Each word is
   exchanged with 0 atomically (LarpCity ORs into it atomically). Returns the number of keys taken. Nothing on an
   extension-1 page. Mouse buttons (VK 0x01-0x07) never appear there; they are ignored if they do. */
static inline uint32_t g6ie_page_take_taps(g6ie_vpage* p, uint8_t keys[256]) {
    uint32_t i, b, n = 0;
    if (g6ie_page_ext(p) < 2) return 0;
    for (i = 0; i < 8; ++i) {
        uint32_t w = G6IE_XCHG0(&p->keys_pressed[i]);
        if (i == 0) w &= ~0xFFu;
        for (b = 0; b < 32 && w; ++b)
            if (w >> b & 1u) { if (keys) keys[i * 32 + b] = 1; ++n; w &= ~(1u << b); }
    }
    return n;
}

/* This tick's combined claims for the page (rule 2 of the spec: the runtime is the one writer): every input of a
   claimed action, plus each input written last tick that is still physically down (released claims stay held back
   until let go). Stick half-axes cannot be held back by the page (no field for them). Gated: nothing, except the
   host keymap hold (G6IE_PAGE_HOST_KEYMAP_OFF, g6ie_keymap_live). Result in e->pc_*; returns 1 when anything is
   claimed. */
static inline int g6ie_page_claims(g6ie_engine* e) {
    uint32_t buttons = 0, flags = 0, keys[8] = { 0 }, i, j, k, any = 0;
    if (!e->gate) {
        for (i = 0; i < G6IE_MAX_ACTIONS; ++i) {
            const g6ie_action* a = &e->a[i];
            if (!a->used || !a->claimed || !g6ie_modal_live(e, a->name)) continue;   /* suspended under another owner's modal */
            for (j = 0; j < a->nb; ++j)
                for (k = 0; k < a->b[j].n; ++k) {
                    const g6ie_input* in = &a->b[j].in[k];
                    if (in->type == G6IE_IN_BUTTON) buttons |= g6ie_gi_from_xinput(in->code);
                    else if (in->type == G6IE_IN_AXIS && in->code == G6IE_AX_LT) flags |= G6IE_PAGE_CLAIM_LT;
                    else if (in->type == G6IE_IN_AXIS && in->code == G6IE_AX_RT) flags |= G6IE_PAGE_CLAIM_RT;
                    else if (in->type == G6IE_IN_KEY && in->code < 256) keys[in->code / 32] |= 1u << (in->code % 32);
                }
        }
        /* sticky: what was held back last tick and is still down stays held back */
        {
            uint32_t s, down_gi = 0;
            float lt = 0.f, rt = 0.f;
            for (s = 0; s <= G6_INPUT_MAX_PADS; ++s) {
                const g6_pad_state* p = s < G6_INPUT_MAX_PADS ? &e->phys.pads[s] : &e->phys.page;
                if (!p->connected) continue;
                down_gi |= g6ie_gi_from_xinput(p->buttons);
                if (p->lt > lt) lt = p->lt;
                if (p->rt > rt) rt = p->rt;
            }
            buttons |= e->pc_buttons & down_gi;
            if ((e->pc_flags & G6IE_PAGE_CLAIM_LT) && lt >= G6IE_TRIGGER_THRESHOLD) flags |= G6IE_PAGE_CLAIM_LT;
            if ((e->pc_flags & G6IE_PAGE_CLAIM_RT) && rt >= G6IE_TRIGGER_THRESHOLD) flags |= G6IE_PAGE_CLAIM_RT;
            for (i = 0; i < 256; ++i)
                if ((e->pc_keys[i / 32] >> (i % 32)) & 1u && e->phys.keys[i]) keys[i / 32] |= 1u << (i % 32);
        }
    }
    if (g6ie_keymap_live(e)) flags |= G6IE_PAGE_HOST_KEYMAP_OFF;   /* not sticky: the hold itself is the state */
    e->pc_buttons = buttons;
    e->pc_flags = flags;
    keys[0] &= ~0xFFu;   /* mouse buttons (VK 0x01-0x06) are not claimable (spec, claim_keys) */
    for (i = 0; i < 8; ++i) { e->pc_keys[i] = keys[i]; any |= keys[i]; }
    return (buttons | flags | any) != 0;
}

/* Writer state of the one mod-side writer. */
typedef struct g6ie_page_writer {
    uint32_t claims_live;     /* claims were written and the heartbeat runs */
    uint32_t inject_live;     /* the inject block holds something */
    uint32_t heartbeat;
} g6ie_page_writer;

/* Writes e->pc_* (g6ie_page_claims) and bumps claim_heartbeat while anything is claimed; the first tick without a
   claim writes zeros once and stops the heartbeat (the host lets the claims lapse within 1 s anyway). */
static inline void g6ie_page_write_claims(g6ie_vpage* p, const g6ie_engine* e, g6ie_page_writer* w) {
    uint32_t i, flags = e->pc_flags, any;
    if (p->ext_version < 2) flags &= ~G6IE_PAGE_HOST_KEYMAP_OFF;   /* an extension-1 host has no such bit */
    any = e->pc_buttons | flags;
    for (i = 0; i < 8; ++i) any |= e->pc_keys[i];
    if (!any && !w->claims_live) return;
    p->claim_buttons = e->pc_buttons;
    p->claim_flags = flags;
    for (i = 0; i < 8; ++i) p->claim_keys[i] = e->pc_keys[i];
    G6IE_BARRIER();
    if (any) p->claim_heartbeat = ++w->heartbeat;
    w->claims_live = any ? 1u : 0u;
}

/* Sets (state) or ends (NULL) the injection of `source` in input frame `frame`. */
static inline g6_status g6ie_inject_set(g6ie_engine* e, const char* source, const g6_pad_state* st, uint64_t frame) {
    uint32_t i, freei = G6IE_MAX_INJECTORS;
    g6ie_injector* x = NULL;
    if (!g6ie_valid_name(source) || (st && st->size < sizeof(g6_pad_state))) return G6_E_INVALID_ARG;
    for (i = 0; i < G6IE_MAX_INJECTORS; ++i) {
        if (e->inj[i].used && strcmp(e->inj[i].name, source) == 0) { x = &e->inj[i]; break; }
        if (!e->inj[i].used && freei == G6IE_MAX_INJECTORS) freei = i;
    }
    if (!st) { if (x) x->used = 0; return G6_OK; }
    if (!x) {
        if (freei == G6IE_MAX_INJECTORS) return G6_E_INTERNAL;
        x = &e->inj[freei];
        memset(x, 0, sizeof *x);
        x->used = 1;
        g6ie_copy(x->name, sizeof x->name, source);
    }
    memset(&x->pad, 0, sizeof x->pad);
    x->pad.size = sizeof x->pad;
    x->pad.buttons = st->buttons & 0xF3FFu;
    x->pad.lt = g6ie_finite_clamp(st->lt, 0.f, 1.f);
    x->pad.rt = g6ie_finite_clamp(st->rt, 0.f, 1.f);
    x->pad.lx = g6ie_finite_clamp(st->lx, -1.f, 1.f);
    x->pad.ly = g6ie_finite_clamp(st->ly, -1.f, 1.f);
    x->pad.rx = g6ie_finite_clamp(st->rx, -1.f, 1.f);
    x->pad.ry = g6ie_finite_clamp(st->ry, -1.f, 1.f);
    x->frame = frame;
    return G6_OK;
}

/* Every live injection combined (buttons OR-ed, each axis the largest magnitude); expired ones are dropped.
   Gated: nothing. Returns 1 when something is injected. */
static inline int g6ie_inject_combined(g6ie_engine* e, g6_pad_state* out) {
    uint32_t i, k;
    int any = 0;
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    for (i = 0; i < G6IE_MAX_INJECTORS; ++i) {
        g6ie_injector* x = &e->inj[i];
        const float* src;
        float* dst;
        if (!x->used) continue;
        if (x->frame + 1 < e->frame) { x->used = 0; continue; }
        if (e->gate || !g6ie_modal_live(e, x->name)) continue;   /* gated, or another owner's modal: kept, not sent */
        out->buttons |= x->pad.buttons;
        src = &x->pad.lt;
        dst = &out->lt;
        for (k = 0; k < 6; ++k) {
            const float a = src[k] < 0 ? -src[k] : src[k], b = dst[k] < 0 ? -dst[k] : dst[k];
            if (a > b) dst[k] = src[k];
        }
        any = 1;
    }
    if (any) {
        const float* f = &out->lt;
        any = out->buttons != 0;
        for (k = 0; k < 6; ++k) if (f[k] != 0.f) any = 1;
    }
    return any;
}

/* Writes the inject block (seqlock: odd while writing, even when done) while something is injected; the first
   tick without writes an empty block once. Slot 0 (the spec's advice). */
static inline void g6ie_page_write_inject(g6ie_vpage* p, const g6_pad_state* in, int active, g6ie_page_writer* w) {
    uint32_t seq, k;
    const float* f = &in->lt;
    if (!active && !w->inject_live) return;
    seq = p->inject_seq;
    if (seq & 1u) ++seq;   /* a write cut short: start from even */
    p->inject_seq = seq + 1u;
    G6IE_BARRIER();
    p->inject_buttons = active ? g6ie_gi_from_xinput(in->buttons) : 0u;
    for (k = 0; k < 6; ++k) p->inject_axes[k] = active ? f[k] : 0.f;
    p->inject_slot = 0;
    G6IE_BARRIER();
    p->inject_seq = seq + 2u;
    w->inject_live = active ? 1u : 0u;
}

#endif /* G6_INPUT_ENGINE_H */
