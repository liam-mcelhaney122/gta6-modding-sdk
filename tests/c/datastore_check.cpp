// datastore_check: gta6mod/datastore.h (G-121) against the mock world, the C twin of test_ui_feedback.py's datastore
// tests and the ui_feedback Luau scenario. The C half (datastore_check_c.c) runs the header compiled as C; this half
// installs the mock world, checks what the mock store holds, the remove, and the closed-store path. Exit code 0 = ok.
#include "gta6mod/datastore.h"
#include "mock_world.hpp"

#include <cstdio>
#include <string>
#include <vector>

extern "C" int g6_ds_c_smoke(const g6_host_api* api, uint32_t* out_hud, uint32_t* out_speed);

namespace {
int g_fail = 0;
std::vector<std::string> g_logs;
const g6_host_api* g_mock = nullptr;
g6_host_api g_api;
void G6_CALL capture_log(g6_log_level lvl, const char* who, const char* msg) {
    if (msg) g_logs.emplace_back(msg);
    g_mock->log(lvl, who, msg);
}
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

bool logged(const std::string& line) {
    for (const auto& l : g_logs) if (l.find(line) != std::string::npos) return true;
    return false;
}
}  // namespace

int main() {
    g_mock = g6_get_host_api();
    if (!g_mock || g_mock->size < sizeof(g6_host_api)) { std::fprintf(stderr, "no mock host\n"); return 1; }
    g_api = *g_mock;
    g_api.log = capture_log;   // the world's own log lines, captured as g6_luau_runner captures them
    if (!g6mock::install(&g_api)) { std::fprintf(stderr, "mock world: native registration failed\n"); return 1; }
    const g6_host_api* host = &g_api;

    uint32_t hud = 0, speed = 0;
    g_fail += g6_ds_c_smoke(host, &hud, &speed);
    CHECK(logged("datastore: add container 0x69D6EAA4 under root = id " + std::to_string(hud)));
    CHECK(logged("datastore: id " + std::to_string(speed) + " = 42.5"));
    CHECK(g6_ds_remove(host, hud) == G6_OK);
    CHECK(logged("datastore: removed id " + std::to_string(hud) + " (6 entries)"));
    CHECK(g6_ds_write_float(host, speed, 1.f) == G6_OK);   // the native runs; the mock ignores a removed id
    CHECK(logged("datastore: write float to id " + std::to_string(speed) + " ignored"));

    g6mock::set_datastore_open(false);
    uint32_t id = 5;
    CHECK(g6_ds_container(host, 0, g6_ds_key("closed"), &id) == G6_E_NOT_FOUND && id == 0);
    g6mock::set_datastore_open(true);
    CHECK(g6_ds_container(host, 0, g6_ds_key("closed"), &id) == G6_OK && id != 0);

    if (g_fail) { std::fprintf(stderr, "datastore_check: %d failed\n", g_fail); return 1; }
    std::printf("datastore_check: OK\n");
    return 0;
}
