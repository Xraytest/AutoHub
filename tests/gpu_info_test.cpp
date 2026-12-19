// Standalone MSVC test: cl /nologo /std:c++17 /EHsc /utf-8 /O2 gpu_info_test.cpp
#include <winsock2.h>
#include <cstdio>
#include "../src/gpu_info.hpp"

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main() {
    using namespace hub;
    const auto list = gpu_info::devices(true);
    std::printf("devices=%zu\n", list.size());
    for (const auto& dev : list) {
        std::printf("  name=%s type=%u(%s) vendor=0x%04x device=0x%04x\n",
                    dev.name.c_str(), dev.device_type, dev.type_label().c_str(), dev.vendor_id, dev.device_id);
    }
    std::string name, err;
    bool force = false;
    CHECK(gpu_info::resolve("", name, force, err) && name.empty() && force);
    CHECK(gpu_info::resolve("auto", name, force, err) && name.empty() && force);
    CHECK(gpu_info::resolve("自动", name, force, err) && name.empty() && force);

    bool has_integrated = false, has_dedicated = false;
    for (const auto& dev : list) {
        if (dev.device_type == 1) has_integrated = true;
        if (dev.device_type == 2) has_dedicated = true;
        CHECK(gpu_info::resolve(dev.name, name, force, err));
        CHECK(name == dev.name && force == (dev.device_type != 1));
    }
    if (has_integrated) {
        CHECK(gpu_info::resolve("integrated", name, force, err));
        CHECK(!name.empty() && !force);
        CHECK(gpu_info::resolve("核显", name, force, err));
    } else {
        CHECK(!gpu_info::resolve("integrated", name, force, err) && !err.empty());
    }
    if (has_dedicated) {
        CHECK(gpu_info::resolve("dedicated", name, force, err));
        CHECK(!name.empty() && force);
        CHECK(gpu_info::resolve("独显", name, force, err));
    } else {
        CHECK(!gpu_info::resolve("dedicated", name, force, err) && !err.empty());
    }
    CHECK(!gpu_info::resolve("definitely-not-a-gpu-xyz", name, force, err) && !err.empty());
    mj::Value snap = gpu_info::snapshot_json(true);
    CHECK(snap.is_array() && snap.items().size() == list.size());
    std::puts("gpu_info_test: OK");
    return 0;
}
