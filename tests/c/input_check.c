/* input_check: the input layer of the C ABI (API 0.5) against gta6mod_mock.dll (sdk/docs/input.md).
 * - g6_input_get size checks: an API 0.4 host table gives NULL, other tables still work;
 * - one action through the mock: edges, held time, focus gate;
 * - LarpCity's page v2 (docs/larp_input_page_v2.md) as the mock simulates it: the combined claim words and
 *   heartbeat, the inject block's seqlock, clearing on focus loss. The page offsets and the GameInput bit values are
 *   written out here from the spec, independently of runtime/src/g6_input_engine.h.
 * Exit code 0 = all passed. */
#include "gta6mod/gta6mod.h"

#include <stdio.h>
#include <string.h>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static const g6_input_api* G6_CALL bad_input(void) {
    static g6_input_api t;
    t.size = sizeof t;
    t.abi_major = G6_INPUT_ABI_MAJOR + 1;
    return &t;
}

static uint32_t u32_at(const void* page, size_t off) { uint32_t v; memcpy(&v, (const char*)page + off, 4); return v; }
static float f32_at(const void* page, size_t off) { float v; memcpy(&v, (const char*)page + off, 4); return v; }

/* spec offsets */
#define P_CLAIM_BUTTONS 0x48
#define P_CLAIM_HB      0x4C
#define P_CLAIM_FLAGS   0x50
#define P_CLAIM_KEYS    0x80
#define P_INJ_SEQ       0xC0
#define P_INJ_BUTTONS   0xC4
#define P_INJ_AXES      0xC8
#define P_INJ_SLOT      0xE0
/* GameInput bits (the page's), not XInput's */
#define GI_A  0x4u
#define GI_LB 0x400u
#define GI_RB 0x800u

static g6_input_action_state state_of(const g6_input_api* in, g6_input_action a) {
    g6_input_action_state s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    CHECK(in->action_state(a, &s) == G6_OK);
    return s;
}

static void pad_buttons(uint32_t buttons, float lt) {
    g6_pad_state p;
    memset(&p, 0, sizeof p);
    p.size = sizeof p;
    p.buttons = buttons;
    p.lt = lt;
    CHECK(g6_mock_input_set_pad(0, &p) == G6_OK);
}

int main(void) {
    const g6_host_api* api = g6_get_host_api();
    const g6_input_api* in;
    g6_host_api old;
    g6_input_action up = 0, down = 0, clutch = 0;
    g6_input_action_state s;
    void* page;
    uint32_t hb;
    char buf[256];

    /* ---- size checks */
    CHECK(api && api->version_major == G6_API_VERSION_MAJOR && api->version_minor >= 5);
    in = g6_input_get(api);
    CHECK(in != NULL);
    old = *api;
    old.size = (uint32_t)offsetof(g6_host_api, input);   /* what an API 0.4 runtime hands out */
    CHECK(g6_input_get(&old) == NULL);
    CHECK(g6_ui_get(&old) != NULL);                       /* the older tables still work */
    old = *api;
    old.input = bad_input;
    CHECK(g6_input_get(&old) == NULL);                    /* another input ABI major */
    CHECK(g6_input_get(NULL) == NULL);
    if (!in) { fprintf(stderr, "no input table\n"); return 1; }

    /* ---- registration and text */
    {
        g6_input_action_desc d = { sizeof d, G6_INPUT_DIGITAL, "t.up", "pad_rb , key_2", "Up" };
        g6_input_action_desc e = { sizeof e, G6_INPUT_DIGITAL, "t.down", "PAD_LB+PAD_RB", NULL };
        g6_input_action_desc c = { sizeof c, G6_INPUT_ANALOG, "t.clutch", "PAD_LT>0.30, KEY_3", NULL };
        g6_input_action_desc bad = { sizeof bad, G6_INPUT_DIGITAL, "t.bad", "PAD_NOPE", NULL };
        g6_input_action again = 0;
        CHECK(in->action_register(&d, &up) == G6_OK && up != 0);
        CHECK(in->action_register(&e, &down) == G6_OK);
        CHECK(in->action_register(&c, &clutch) == G6_OK);
        CHECK(in->action_register(&bad, &again) == G6_E_INVALID_ARG && again == 0);
        CHECK(in->action_register(&d, &again) == G6_OK && again == up);     /* same name: same id */
        d.kind = G6_INPUT_ANALOG;
        CHECK(in->action_register(&d, &again) == G6_E_INVALID_ARG);          /* other kind: refused */
        CHECK(in->action_bindings(up, buf, sizeof buf) == G6_OK && strcmp(buf, "PAD_RB, KEY_2") == 0);
        CHECK(in->action_bindings(clutch, buf, sizeof buf) == G6_OK && strcmp(buf, "PAD_LT>0.30, KEY_3") == 0);
        CHECK(in->action_bindings(up, buf, 4) == G6_E_INVALID_ARG);
        CHECK(in->action_find("t.down", &again) == G6_OK && again == down);
    }

    /* ---- edges: RB pressed for three ticks (one idle tick first: a binding counts from a press it saw) */
    g6_mock_step(16);
    pad_buttons(G6_PAD_RB, 0.f);
    s = state_of(in, up);
    CHECK(s.pressed && s.just_pressed && !s.just_released && s.value == 1.f && s.held_ms == 0);
    g6_mock_step(16);
    s = state_of(in, up);
    CHECK(s.pressed && !s.just_pressed && s.held_ms == 16);
    g6_mock_step(16);
    pad_buttons(0, 0.f);
    s = state_of(in, up);
    CHECK(!s.pressed && s.just_released && s.held_ms == 32);
    g6_mock_step(16);
    s = state_of(in, up);
    CHECK(!s.pressed && !s.just_released && s.held_ms == 0);

    /* ---- chord: LB held, then RB: t.down fires, t.up (RB alone) does not, also after LB lets go */
    pad_buttons(G6_PAD_LB, 0.f);
    g6_mock_step(16);
    pad_buttons(G6_PAD_LB | G6_PAD_RB, 0.f);
    CHECK(state_of(in, down).just_pressed);
    CHECK(!state_of(in, up).pressed);
    g6_mock_step(16);
    pad_buttons(G6_PAD_RB, 0.f);
    CHECK(state_of(in, down).just_released);
    CHECK(!state_of(in, up).pressed);   /* latched until RB is released */
    g6_mock_step(16);
    pad_buttons(0, 0.f);
    g6_mock_step(16);

    /* ---- analog: LT 0.2 gives the value but no press (threshold 0.30); 0.5 presses */
    pad_buttons(0, 0.2f);
    s = state_of(in, clutch);
    CHECK(!s.pressed && s.value > 0.19f && s.value < 0.21f);
    g6_mock_step(16);
    pad_buttons(0, 0.5f);
    s = state_of(in, clutch);
    CHECK(s.just_pressed && s.value > 0.49f);
    g6_mock_step(16);

    /* ---- focus gate: everything released once, raw reads idle */
    g6_mock_input_set_gate(G6_INPUT_GATE_UNFOCUSED);
    s = state_of(in, clutch);
    CHECK(!s.pressed && s.just_released && s.value == 0.f);
    {
        g6_pad_state p;
        g6_input_frame f;
        memset(&p, 0, sizeof p); p.size = sizeof p;
        memset(&f, 0, sizeof f); f.size = sizeof f;
        CHECK(in->pad_state(0, &p) == G6_OK && p.connected && p.lt == 0.f);
        CHECK(in->frame_info(&f) == G6_OK && f.gate == G6_INPUT_GATE_UNFOCUSED);
    }
    g6_mock_step(16);
    g6_mock_input_set_gate(0);
    s = state_of(in, clutch);
    CHECK(!s.just_pressed && !s.pressed);   /* held through the gate: counts only from its next press */
    pad_buttons(0, 0.f);
    g6_mock_step(16);

    /* ---- no page: no claims through the host, no injection */
    CHECK((in->caps() & (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT)) == 0);
    {
        g6_pad_state p;
        memset(&p, 0, sizeof p); p.size = sizeof p;
        state_of(in, up);
        CHECK(in->inject_set("t", &p) == G6_E_NOT_IMPLEMENTED);
    }

    /* ---- page: claims */
    g6_mock_input_page(1);
    page = g6_mock_input_page_ptr();
    CHECK(page != NULL);
    if (!page) return 1;
    CHECK(u32_at(page, 0x00) == 0x5A524F58u && u32_at(page, 0x04) == 1 && u32_at(page, 0x40) == 0x4C433647u &&
          u32_at(page, 0x44) == 1);
    CHECK((in->caps() & (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT)) == (G6_INPUT_CAP_CLAIM_PAGE | G6_INPUT_CAP_INJECT));
    CHECK(in->claim_set(up, 1) == G6_OK && in->claim_set(clutch, 1) == G6_OK);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_BUTTONS) == GI_RB);                         /* XInput RB 0x200 -> GameInput 0x800 */
    CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x1u);                             /* left trigger held at 0 */
    CHECK(u32_at(page, P_CLAIM_KEYS + 4 * ('2' / 32)) & (1u << ('2' % 32)));
    CHECK(u32_at(page, P_CLAIM_KEYS + 4 * ('3' / 32)) & (1u << ('3' % 32)));
    hb = u32_at(page, P_CLAIM_HB);
    CHECK(hb != 0);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_HB) == hb + 1);                              /* bumped every tick */
    s = state_of(in, up);
    CHECK(s.claimed);
    /* a claim ending while its button is down stays until the button is released */
    pad_buttons(G6_PAD_RB, 0.f);
    g6_mock_step(16);
    CHECK(in->claim_set(up, 0) == G6_OK && in->claim_set(clutch, 0) == G6_OK);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_BUTTONS) == GI_RB && u32_at(page, P_CLAIM_FLAGS) == 0);
    pad_buttons(0, 0.f);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_BUTTONS) == 0 && u32_at(page, P_CLAIM_KEYS + 4) == 0);
    hb = u32_at(page, P_CLAIM_HB);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_HB) == hb);                                  /* no claim: the heartbeat stops */

    /* claims clear on focus loss */
    CHECK(in->claim_set(down, 1) == G6_OK);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_BUTTONS) == (GI_LB | GI_RB));
    g6_mock_input_set_gate(G6_INPUT_GATE_UNFOCUSED);
    g6_mock_step(16);
    CHECK(u32_at(page, P_CLAIM_BUTTONS) == 0);
    g6_mock_input_set_gate(0);
    CHECK(in->claim_set(down, 0) == G6_OK);
    g6_mock_step(16);

    /* ---- page: injection (seqlock even when done, slot 0, combined over sources) */
    {
        g6_pad_state a, b;
        uint32_t seq;
        memset(&a, 0, sizeof a); a.size = sizeof a; a.buttons = G6_PAD_A; a.rt = 0.5f; a.lx = -0.25f;
        memset(&b, 0, sizeof b); b.size = sizeof b; b.buttons = G6_PAD_LB; b.rt = 0.75f; b.lx = 0.2f;
        state_of(in, up);
        CHECK(in->inject_set("one", &a) == G6_OK && in->inject_set("two", &b) == G6_OK);
        g6_mock_step(16);
        seq = u32_at(page, P_INJ_SEQ);
        CHECK(seq != 0 && (seq & 1u) == 0);
        CHECK(u32_at(page, P_INJ_BUTTONS) == (GI_A | GI_LB));
        CHECK(f32_at(page, P_INJ_AXES + 4) == 0.75f && f32_at(page, P_INJ_AXES + 8) == -0.25f);
        CHECK(u32_at(page, P_INJ_SLOT) == 0);
        g6_mock_step(16);                                                    /* still live (set last tick) */
        CHECK(u32_at(page, P_INJ_SEQ) == seq + 2 && u32_at(page, P_INJ_BUTTONS) == (GI_A | GI_LB));
        g6_mock_step(16);                                                    /* not renewed: cleared once */
        CHECK(u32_at(page, P_INJ_BUTTONS) == 0 && f32_at(page, P_INJ_AXES + 4) == 0.f);
        seq = u32_at(page, P_INJ_SEQ);
        g6_mock_step(16);
        CHECK(u32_at(page, P_INJ_SEQ) == seq);                               /* nothing injected: no writes */
        /* bad input */
        b.size = 4;
        state_of(in, up);
        CHECK(in->inject_set("two", &b) == G6_E_INVALID_ARG);
        CHECK(in->inject_set("Bad Name", &a) == G6_E_INVALID_ARG);
    }

    /* ---- input ABI 1.1: the modal. "menu" holds it: its own action reads, t.* reads released, t.up's claim is
       suspended (the page's claim word drops RB), the gate bit shows; a press held over the end needs a new press. */
    {
        g6_input_action_desc nd = { sizeof nd, G6_INPUT_DIGITAL, "menu.nav", "PAD_RB", NULL };
        g6_input_action nav = 0;
        g6_input_frame f;
        g6_input_api v10;
        CHECK(g6_input_has_modal(in));
        v10 = *in;
        v10.size = (uint32_t)G6_INPUT_API_SIZE_1_0;                             /* an input ABI 1.0 table */
        CHECK(!g6_input_has_modal(&v10));
        CHECK(in->action_register(&nd, &nav) == G6_OK);
        CHECK(in->modal_held(NULL) == 0);
        CHECK(in->modal_set("menu", 1) == G6_OK && in->modal_set("menu", 1) == G6_OK);   /* again: no change */
        CHECK(in->modal_held(NULL) == 1 && in->modal_held("menu") == 1 && in->modal_held("t") == 0);
        CHECK(in->modal_set("Bad Name", 1) == G6_E_INVALID_ARG && in->modal_set(NULL, 1) == G6_E_INVALID_ARG);
        CHECK(in->modal_set("nobody", 0) == G6_OK && in->modal_held(NULL) == 1);
        CHECK(in->claim_set(up, 1) == G6_OK);
        g6_mock_step(16);
        state_of(in, nav);                                                       /* an idle frame first (a new action) */
        g6_mock_step(16);
        pad_buttons(G6_PAD_RB, 0.f);
        CHECK(state_of(in, nav).just_pressed);
        CHECK(!state_of(in, up).pressed);
        memset(&f, 0, sizeof f);
        f.size = sizeof f;
        CHECK(in->frame_info(&f) == G6_OK && (f.gate & G6_INPUT_GATE_MODAL) != 0 && (f.gate & ~G6_INPUT_GATE_MODAL) == 0);
        g6_mock_step(16);
        CHECK((u32_at(page, P_CLAIM_BUTTONS) & GI_RB) == 0);                    /* t.up's claim suspended */
        CHECK(in->modal_set("menu", 0) == G6_OK && in->modal_held(NULL) == 0);
        s = state_of(in, up);
        CHECK(!s.pressed);                                                       /* this frame was taken under the modal */
        g6_mock_step(16);
        CHECK(!state_of(in, up).pressed);                                        /* held over the end: no press */
        g6_mock_step(16);
        CHECK((u32_at(page, P_CLAIM_BUTTONS) & GI_RB) != 0);                    /* the claim is back */
        pad_buttons(0, 0.f);
        state_of(in, up);
        g6_mock_step(16);
        pad_buttons(G6_PAD_RB, 0.f);
        CHECK(state_of(in, up).just_pressed);                                    /* a new press reads again */
        CHECK(in->claim_set(up, 0) == G6_OK);
        pad_buttons(0, 0.f);
        g6_mock_step(16);
        state_of(in, up);
        g6_mock_step(16);
        CHECK(in->action_unregister(nav) == G6_OK);
    }

    /* ---- input ABI 1.2: the host keymap and key taps (page extension 2, docs/larp_input_page_v2.md) */
    {
        g6_input_api v11;
        g6_input_frame f;
        g6_input_action_desc kd = { sizeof kd, G6_INPUT_DIGITAL, "t.tap", "KEY_0x47", NULL };   /* G */
        g6_input_action tap = 0;
        uint32_t hb2;
        CHECK(g6_input_has_host_keymap(in) && in->abi_minor >= 2);
        v11 = *in;
        v11.size = (uint32_t)G6_INPUT_API_SIZE_1_1;                             /* an input ABI 1.1 table */
        CHECK(!g6_input_has_host_keymap(&v11) && g6_input_has_modal(&v11));
        /* extension 1: no capability; a hold is kept but bit 2 is never written */
        CHECK((in->caps() & (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS)) == 0);
        CHECK(in->host_keymap_set("kb", 1) == G6_OK && in->host_keymap_held("kb") == 1 && in->host_keymap_held(NULL) == 1);
        g6_mock_step(16);
        CHECK((u32_at(page, P_CLAIM_FLAGS) & 0x4u) == 0);
        /* extension 2 */
        g6_mock_input_page_version(2);
        CHECK((in->caps() & (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS)) == (G6_INPUT_CAP_HOST_KEYMAP | G6_INPUT_CAP_KEY_TAPS));
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x4u && u32_at(page, P_CLAIM_BUTTONS) == 0);
        hb = u32_at(page, P_CLAIM_HB);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_HB) == hb + 1);                              /* the hold keeps the heartbeat */
        CHECK(in->host_keymap_set("kb", 1) == G6_OK && in->host_keymap_held(NULL) == 1);   /* again: no change */
        CHECK(in->host_keymap_set("Bad Name", 1) == G6_E_INVALID_ARG && in->host_keymap_set(NULL, 1) == G6_E_INVALID_ARG);
        CHECK(in->host_keymap_set("nobody", 0) == G6_OK && in->host_keymap_held(NULL) == 1);
        /* a claim beside it: both in the words */
        CHECK(in->claim_set(up, 1) == G6_OK);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x4u && u32_at(page, P_CLAIM_BUTTONS) == GI_RB);
        CHECK(in->claim_set(up, 0) == G6_OK);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x4u && u32_at(page, P_CLAIM_BUTTONS) == 0);
        /* the modal does not suspend it; the overlay menu keeps it; focus loss drops it */
        CHECK(in->modal_set("menu", 1) == G6_OK);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x4u);
        CHECK(in->modal_set("menu", 0) == G6_OK);
        g6_mock_input_set_gate(G6_INPUT_GATE_MENU);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x4u);
        g6_mock_input_set_gate(G6_INPUT_GATE_UNFOCUSED);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0);
        hb2 = u32_at(page, P_CLAIM_HB);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_HB) == hb2);                                 /* nothing to hold: no heartbeat */
        g6_mock_input_set_gate(0);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0x4u && u32_at(page, P_CLAIM_HB) == hb2 + 1);
        /* given back: zeros once, then the heartbeat stops */
        CHECK(in->host_keymap_set("kb", 0) == G6_OK && in->host_keymap_held(NULL) == 0);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_FLAGS) == 0);
        hb2 = u32_at(page, P_CLAIM_HB);
        g6_mock_step(16);
        CHECK(u32_at(page, P_CLAIM_HB) == hb2);

        /* taps: a key LarpCity saw go down between two snapshots reads down for exactly one frame */
        CHECK(in->action_register(&kd, &tap) == G6_OK);
        state_of(in, tap);
        g6_mock_step(16);
        g6_mock_input_page_tap('G');
        s = state_of(in, tap);
        CHECK(s.just_pressed && s.pressed);
        CHECK(in->key_down('G') == 1);
        CHECK(u32_at(page, 0x100 + 4 * ('G' / 32)) == 0);                       /* taken: the word is 0 again */
        g6_mock_step(16);
        s = state_of(in, tap);
        CHECK(!s.pressed && s.just_released);
        CHECK(in->key_down('G') == 0);
        /* a tap while held changes nothing; a tap while gated is dropped */
        CHECK(g6_mock_input_set_key('G', 1) == G6_OK);
        g6_mock_step(16);
        CHECK(state_of(in, tap).just_pressed);
        g6_mock_input_page_tap('G');
        g6_mock_step(16);
        s = state_of(in, tap);
        CHECK(s.pressed && !s.just_pressed);
        CHECK(g6_mock_input_set_key('G', 0) == G6_OK);
        g6_mock_step(16);
        state_of(in, tap);
        g6_mock_step(16);
        g6_mock_input_set_gate(G6_INPUT_GATE_UNFOCUSED);
        g6_mock_input_page_tap('G');
        CHECK(!state_of(in, tap).pressed);
        g6_mock_step(16);
        g6_mock_input_set_gate(0);
        CHECK(!state_of(in, tap).pressed);                                       /* not replayed after the gate */
        /* mouse buttons in the tap words are ignored (and still taken) */
        g6_mock_step(16);
        g6_mock_input_page_tap(0x01);
        CHECK(in->key_down(0x01) == 0);
        CHECK(u32_at(page, 0x100) == 0);
        g6_mock_step(16);
        memset(&f, 0, sizeof f);
        f.size = sizeof f;
        CHECK(in->frame_info(&f) == G6_OK && f.gate == 0);
        CHECK(in->action_unregister(tap) == G6_OK);
        g6_mock_input_page_version(1);
    }

    /* ---- unregister: stale ids are refused */
    CHECK(in->action_unregister(up) == G6_OK);
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    CHECK(in->action_state(up, &s) == G6_E_INVALID_ARG);
    g6_mock_input_reset();

    if (g_fail) { fprintf(stderr, "input_check: %d failure(s)\n", g_fail); return 1; }
    printf("input_check: all passed\n");
    return 0;
}
