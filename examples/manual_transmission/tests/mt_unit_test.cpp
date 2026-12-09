// mt_unit_test.exe: the pure parts of the manual transmission mod (state machine, tuning, gauge geometry).
#include "mt_check.hpp"

#include <cstdio>

void run_gearbox_tests();
void run_tuning_tests();
void run_gauges_tests();

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    run_tuning_tests();
    run_gearbox_tests();
    run_gauges_tests();
    std::printf("mt_unit_test: %d passed, %d failed\n", mt_test::g_pass, mt_test::g_fail);
    return mt_test::g_fail ? 1 : 0;
}
