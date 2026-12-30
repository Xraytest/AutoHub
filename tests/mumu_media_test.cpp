// MSVC, C++17. Optional argument: read-only local mumu-core directory for XML replay.
#include <winsock2.h>
#include "../src/emulator_manager.hpp"
#include <iostream>
namespace fs = std::filesystem;
using namespace hub;
#define CHECK(expr) do { if (!(expr)) { std::cerr << "failed line " << __LINE__ << ": " << err << std::endl; return 1; } } while (0)
int wmain(int argc, wchar_t** argv) {
    std::string err;
    const auto dir = fs::temp_directory_path() / ("media-" + util::random_hex(8) + "&test");
    CHECK(fs::create_directory(dir));
    const auto disk = dir / "system.vdi";
    const auto config = dir / "fixture.nemu";
    const auto id = mumu_provision::detail::guid();
    const auto uuid = mumu_provision::detail::uuid(id);
    const auto vm = mumu_provision::detail::uuid(mumu_provision::detail::guid());
    std::array<char,512> h{};
    uint32_t words[] = {0xbeda107f, 0x10001, 400, 1};
    std::memcpy(h.data()+64, words, sizeof(words)); std::memcpy(h.data()+392, &id, 16);
    std::ofstream(disk, std::ios::binary).write(h.data(), h.size());
    std::string original = R"(<VirtualBox><Machine uuid="{)" + vm + R"(}"><MediaRegistry><HardDisks>)"
        R"(<HardDisk location="p.vdi"><HardDisk location="data.vdi"/></HardDisk></HardDisks></MediaRegistry>)"
        R"(<Hardware><StorageControllers><StorageController><AttachedDevice port="0" type="HardDisk" device="0">)"
        R"(<Image uuid="{)" + uuid + R"(}"/></AttachedDevice></StorageController></StorageControllers></Hardware></Machine></VirtualBox>)";
    auto xml = original;
    CHECK(mumu_media::ensure_system(xml, disk, vm, err));
    CHECK(xml != original && xml.find("&amp;test") != std::string::npos);
    const auto fixed = xml;
    CHECK(mumu_media::ensure_system(xml, disk, vm, err) && xml == fixed);
    for (auto key : {uuid, std::string("Readonly"), std::string("system.vdi"), vm}) {
        auto bad = fixed; bad[bad.find(key)] = char(88); auto copy = bad;
        CHECK(!mumu_media::ensure_system(bad, disk, vm, err) && bad == copy);
    }
    auto bad = original; bad[bad.find(uuid)] = char(88);
    CHECK(!mumu_media::ensure_system(bad, disk, vm, err));
    bad = original.substr(0, original.size()-2);
    CHECK(!mumu_media::ensure_system(bad, disk, vm, err));
    bad = fixed; bad.insert(bad.find("<HardDisk "), fixed.substr(fixed.find("<HardDisk "), fixed.find("/>") + 2 - fixed.find("<HardDisk ")));
    CHECK(!mumu_media::ensure_system(bad, disk, vm, err));
    CHECK(util::write_file(config.u8string(), original));
    CHECK(!mumu_media::commit(config.u8string(), "stale", fixed));
    HANDLE lock = CreateFileW(config.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE && !mumu_media::commit(config.u8string(), original, fixed));
    CloseHandle(lock);
    CHECK(util::read_file(config.u8string(), xml) && xml == original);
    CHECK(mumu_media::commit(config.u8string(), original, fixed));
    CHECK(util::read_file(config.u8string(), xml) && xml == fixed);
    std::ofstream(disk, std::ios::binary).put(0);
    CHECK(!mumu_media::ensure_system(xml, disk, vm, err));
    fs::remove(config); fs::remove(disk); CHECK(fs::remove(dir));
    if (argc == 2) {
        const fs::path root = argv[1]; int n = 0, repaired = 0;
        for (const auto& entry : fs::directory_iterator(root / "vms")) {
            const auto file = entry.path() / (entry.path().filename().wstring() + L".nemu");
            if (!fs::is_regular_file(file)) continue;
            CHECK(util::read_file(file.u8string(), xml));
            const auto start = xml.find("<Machine uuid="); CHECK(start != std::string::npos);
            const auto machine = xml.substr(xml.find(char(123), start) + 1, 36);
            auto before = xml;
            CHECK(mumu_media::ensure_system(xml, root / "system.vdi", machine, err));
            if (before != xml) {
                ++repaired; const auto at = before.find("<HardDisks>") + 11;
                auto restored = xml; restored.erase(at, xml.size() - before.size()); CHECK(restored == before);
                std::cout << "missing: " << file.filename().u8string() << std::endl;
            }
            const auto once = xml; CHECK(mumu_media::ensure_system(xml, root / "system.vdi", machine, err) && xml == once); ++n;
        }
        CHECK(n > 0); std::cout << "replayed=" << n << " repaired-in-memory=" << repaired << std::endl;
    }
    std::cout << "mumu_media_test passed" << std::endl;
}
