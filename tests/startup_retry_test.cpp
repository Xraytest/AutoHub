#include <cassert>
#include <iostream>
#include "../src/startup_retry.hpp"
int main() {
    using namespace hub;
    StartupRetryPolicy p;
    assert(p.max_attempts == 3);
    assert(startup_error_permanent("VM identity changed before start"));
    assert(startup_error_permanent("模拟器管理操作正在进行"));
    assert(startup_error_permanent("未找到指定 GPU: Intel"));
    assert(startup_error_permanent("MuMuVMMManage.exe: error: Failed to create the VirtualBox object!"));
    assert(startup_error_permanent(
        "Cannot register the hard disk 'D:\\vms\\AutoHub-MuMu-6\\data.vdi' {c9b27ac3-7bf1-4372-9965-ac1e6a414b2f} "
        "because a hard disk 'D:\\vms\\AutoHub-MuMu-6\\data.vdi' with UUID {e6b1d1ed-b42d-4e24-8808-d9be0c2105fa} already exists"));
    assert(!startup_error_permanent("VM aborted during startup (aborted)"));
    assert(!startup_error_permanent("Android not ready (ADB/boot_completed/SurfaceFlinger/activity)"));
    assert(!startup_error_permanent("timeout: startvm"));
    std::cout << "startup_retry_test: OK\n";
    return 0;
}
