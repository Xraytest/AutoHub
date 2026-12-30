#include "../src/arknights_resources.hpp"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>
using namespace hub::arknights_resources;
int main(int argc, char** argv) {
    Version v;
    assert(parse_version(R"({"clientVersion":"2.8.01","resVersion":"26-12-23-16-37-55-81331393"})", v));
    assert(!parse_version(R"({"clientVersion":"2.8.01","resVersion":"../old"})", v));
    const auto index = "0123456789abcdef0123456789abcdef.idx";
    const std::string prefix = std::string("{\"manifestName\":\"") + index + "\"";
    const std::string idx = std::string("{\"name\":\"") + index + "\",\"abSize\":9,\"hash\":\"" + v.resources + "\"}";
    const std::string entry = R"({"name":"arts/[pack]fool's#2.ab","abSize":10})";
    const std::string optional = R"({"name":"optional.ab","abSize":16000})";
    const auto hot = prefix + ",\"versionId\":\"" + v.resources + "\",\"abInfos\":[" + idx + "," + entry + "," + optional + "]}";
    const auto local = prefix + ",\"abInfos\":[" + idx + "," + entry + "]}";
    Files files;
    assert(expected_files(hot, local, v.resources, files) && files.size() == 4);
    assert(!expected_files(hot, local, "26-12-24", files));
    assert(!expected_files(hot, prefix + ",\"abInfos\":[" + idx + "," + idx + "]}", v.resources, files));
    assert(!expected_files(hot, prefix + ",\"abInfos\":[" + entry + "]}", v.resources, files));
    for (auto name : {"../external.ab", "./valid.ab", "//x.ab", "sdk/x.ab", "cookies/a.ab", "x/../y.ab",
                     "cookies.json", "x\\y.ab", "settings/a.bin", "x/Cookies.ab", "x/a.idx", "x/foo:.ab"})
        assert(!resource_path(name));
    assert(resource_path("anon/1234.bin"));
    assert(resource_path("arts/[pack]fool's#2.ab"));
    std::string inventory;
    for (const auto& f : files) inventory += std::to_string(f.second) + " ./" + f.first + "\n";
    assert(matches_inventory(inventory, files));
    assert(!matches_inventory(inventory.substr(inventory.find('\n') + 1), files));
    assert(!matches_inventory(inventory + "3 ./cookies.json\n", files));
    assert(!matches_inventory("8" + inventory, files));
    if (argc == 5) {
        auto read = [](const char* path) {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        assert(expected_files(read(argv[1]), read(argv[2]), argv[3], files));
        assert(matches_inventory(read(argv[4]), files));
        std::cout << "Validated real public inventory: " << files.size() << " files\n";
    }
    std::cout << "arknights_resources_test passed\n";
}
