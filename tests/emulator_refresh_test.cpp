// Standalone MSVC test: cl /nologo /std:c++17 /EHsc /utf-8 /O2 emulator_refresh_test.cpp
// No manager construction, VM, process launch, registry, ADB server, or real timers.
#include <winsock2.h>
#include <cstdio>
#include "../src/emulator_manager.hpp"

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

namespace {
struct FakeCore {
    struct VmLock {
        bool acquired;
        explicit VmLock(const std::string& id) : acquired(id == "free") {}
    };
    std::string uuid = "free", addr = "127.0.0.1:16484", adb = "fake-adb";
    DWORD pid = 42;
    bool owned = true, replace_listener = false, connect_ok = true, state_ok = true;
    std::string state = "device";
    mutable std::vector<std::string> calls;
    DWORD listener() const { return replace_listener && !calls.empty() ? 43 : pid; }
    bool owns(DWORD p) const { return owned && p == pid; }
    bool run(const std::string& exe, const std::string& args, std::string& out, DWORD timeout) const {
        calls.push_back(args);
        if (exe != adb || !timeout || timeout > 1000) return false;
        if (args == "connect " + addr) { out = "connected to " + addr; return connect_ok; }
        out = state;
        return args == "-s " + addr + " get-state" && state_ok;
    }
};
}

int main() {
    using namespace hub::emulator_detail;
    const std::string header = "List of devices attached\r\n";
    AdbDevices missing, online, offline, unauthorized, invalid;
    missing.parse("* daemon started successfully *\r\n" + header + "127.0.0.1:16485\tdevice\r\n\r\n");
    online.parse(header + "127.0.0.1:16484\tdevice\r\n");
    offline.parse(header + "127.0.0.1:16484\toffline");
    unauthorized.parse(header + "127.0.0.1:16484\tunauthorized\n");
    invalid.parse("cannot connect to daemon");
    FakeCore core;
    hub::EmulatorInstance item;
    CHECK(core.addr == item.adb_serial());
    auto probe = [&](const AdbDevices& devices, const std::string& status = "running", bool allow = true) {
        core.calls.clear();
        refresh_adb(item, core, status, devices, [&](DWORD) { return allow; });
        return item.state == "running" && item.adb_online && item.last_error.empty();
    };
    CHECK(probe(missing));
    CHECK(core.calls.size() == 3 && core.calls[0] == "disconnect 127.0.0.1:16484" &&
          core.calls[1] == "connect 127.0.0.1:16484" &&
          core.calls[2] == "-s 127.0.0.1:16484 get-state");
    CHECK(probe(online) && core.calls.empty());
    CHECK(probe(offline) && core.calls.size() == 3);
    CHECK(!probe(missing, "starting") && core.calls.empty() && !item.adb_online);
    CHECK(!probe(missing, "running", false) && core.calls.empty());
    CHECK(!probe(unauthorized) && core.calls.empty());
    CHECK(!probe(invalid) && core.calls.empty());
    core.uuid = "busy";
    CHECK(!probe(missing) && core.calls.empty());
    core.uuid = "free";
    core.pid = 0;
    CHECK(!probe(missing) && core.calls.empty());
    core.pid = MAXDWORD;
    CHECK(!probe(missing) && core.calls.empty());
    core.pid = 42;
    core.owned = false;
    CHECK(!probe(missing) && core.calls.empty());
    CHECK(!probe(online) && core.calls.empty());
    core.owned = true;
    core.replace_listener = true;
    CHECK(!probe(missing) && !item.adb_online);
    core.replace_listener = false;
    core.connect_ok = false;
    CHECK(!probe(missing) && core.calls.size() == 2);
    core.connect_ok = true;
    core.state_ok = false;
    CHECK(!probe(missing) && core.calls.size() == 3);
    core.state_ok = true;
    core.state = "offline";
    CHECK(!probe(missing) && item.state == "starting" && !item.last_error.empty());
    core.state = "device extra";
    CHECK(!probe(missing) && !item.adb_online);
    CHECK(probe(online) && core.calls.empty());
    AdbRetry retry;
    CHECK(retry.claim(42, 1000));
    CHECK(!retry.claim(42, 4000) && !retry.claim(42, 30999));
    CHECK(retry.claim(42, 31000));
    CHECK(retry.claim(43, 31001));
    std::puts("emulator_refresh_test: OK");
    return 0;
}
