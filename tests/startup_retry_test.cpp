#include <cassert>
#include <iostream>
#include "../src/startup_retry.hpp"
int main() {
    using namespace hub;
    StartupRetryPolicy p;
    assert(p.max_attempts == 3);
    assert(startup_retry_delay_ms(1, p) == 1000);
    assert(startup_retry_delay_ms(2, p) == 2000);
    assert(startup_retry_delay_ms(5, p) == 4000);
    assert(startup_error_permanent("VM identity changed before start"));
    assert(startup_error_permanent("模拟器管理操作正在进行"));
    assert(startup_error_permanent("未找到指定 GPU: Intel"));
    assert(!startup_error_permanent("VM aborted during startup (aborted)"));
    assert(!startup_error_permanent("Android not ready (ADB/boot_completed/SurfaceFlinger/activity)"));
    assert(!startup_error_permanent("timeout: startvm"));
    std::cout << "startup_retry_test: OK\n";
    return 0;
}
