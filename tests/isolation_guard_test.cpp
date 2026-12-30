// Regression test for cross-executor / cross-emulator / cross-account isolation guards.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "../src/account_login.hpp"
#include "../src/hub.hpp"

int main() {
    using namespace hub;
    namespace fs = std::filesystem;

    // Isolated data root under temp so this test never touches live AutoHubData/MaaHubData.
    const fs::path temp_root = fs::temp_directory_path() / ("autohub-iso-" + util::random_hex(8));
    fs::create_directories(temp_root / "state");
    fs::create_directories(temp_root / "emulators");
    fs::create_directories(temp_root / "cores");
    const std::string temp_utf8 = temp_root.u8string();
    SetEnvironmentVariableW(L"AUTOHUB_DATA_DIR", util::utf8_to_wide(temp_utf8).c_str());

    // 1. default_connect must never cache or inject another emulator's ADB address.
    {
        auto maa = Hub::default_connect("maa");
        assert(maa.get_str("mode", "") == "adb");
        assert(maa.get_str("address", "").empty());
        assert(maa.get_str("adb_path", "").empty());
        assert(maa.get_str("touch_mode", "") == "maatouch");

        auto src = Hub::default_connect("src");
        assert(src.get_str("mode", "") == "adb");
        assert(src.get_str("address", "").empty());
        assert(src.get_str("adb_path", "").empty());

        auto end = Hub::default_connect("maaend");
        assert(end.get_str("mode", "") == "win32");
    }

    // 2. expected_game_for_kind enforces strict kind <-> game mapping.
    {
        assert(Hub::expected_game_for_kind("maa") == "arknights");
        assert(Hub::expected_game_for_kind("maaend") == "endfield");
        assert(Hub::expected_game_for_kind("src") == "starrail");
        assert(Hub::expected_game_for_kind("unknown").empty());
    }

    // 3. device_key_from covers managed serials (including maaend) and avoids colliding empty addresses.
    {
        ExecutorEntry e1;
        e1.id = "exec-1";
        e1.kind = "maaend";
        e1.config = mj::Value::object();
        assert(Hub::device_key_from(e1, "127.0.0.1:16484") == "adb:127.0.0.1:16484");

        ExecutorEntry e2;
        e2.id = "exec-2";
        e2.kind = "maa";
        e2.config = mj::Value::object();
        e2.config.set("connect", mj::Value::object());
        e2.config["connect"].set("mode", "adb");
        assert(Hub::device_key_from(e2) == "exec:exec-2");

        ExecutorEntry e3;
        e3.id = "exec-3";
        e3.kind = "maa";
        e3.config = mj::Value::object();
        e3.config.set("connect", mj::Value::object());
        e3.config["connect"].set("mode", "adb");
        assert(Hub::device_key_from(e3) == "exec:exec-3");
        assert(Hub::device_key_from(e2) != Hub::device_key_from(e3));
    }

    // 4. account_login::binding_matches rejects unbound, stale, or mismatched targets.
    {
        mj::Value cfg = mj::Value::object();
        cfg.set("package_name", "com.hypergryph.arknights");
        cfg.set("connect", mj::Value::object());
        cfg["connect"].set("mode", "adb");
        cfg["connect"].set("managed_emulator_id", "emu-maa3");
        cfg.set("adb", mj::Value::object());
        cfg["adb"].set("adb_path", "adb.exe");
        cfg["adb"].set("address", "127.0.0.1:16491");

        std::string reason;
        assert(account_login::binding_matches(cfg, "emu-maa3", "127.0.0.1:16491", reason));
        assert(!account_login::binding_matches(cfg, "", "127.0.0.1:16491", reason));
        assert(!account_login::binding_matches(cfg, "emu-ark001", "127.0.0.1:16485", reason));
        assert(!account_login::binding_matches(cfg, "emu-maa3", "127.0.0.1:16485", reason));

        mj::Value wrong_mgr = cfg;
        wrong_mgr["connect"].set("managed_emulator_id", "emu-ark001");
        assert(!account_login::binding_matches(wrong_mgr, "emu-maa3", "127.0.0.1:16491", reason));

        mj::Value unbound = cfg;
        unbound["connect"].members().erase("managed_emulator_id");
        assert(!account_login::binding_matches(unbound, "emu-maa3", "127.0.0.1:16491", reason));

        Account acc;
        acc.auto_login = true;
        acc.login_phone = "10000000000";
        acc.login_password = "secret";
        assert(account_login::ensure_account_login(cfg, acc, "emu-ark001", "127.0.0.1:16485", reason) == 0);
        assert(!reason.empty());
    }

    // 5. End-to-end Hub binding guards: reject cross-game bind, reject unbound connect
    //    targeting another executor's managed emulator, and clear stale managed connect on unbind.
    {
        mj::Value emu_doc = mj::Value::object();
        mj::Value arr = mj::Value::array();
        auto mk_emu = [](const std::string& id, int idx, const std::string& name, const std::string& game, int port) {
            mj::Value e = mj::Value::object();
            e.set("id", id);
            e.set("index", (int64_t)idx);
            e.set("name", name);
            e.set("game", game);
            e.set("port", (int64_t)port);
            e.set("vm_uuid", "00000000-0000-4000-8000-00000000000" + std::to_string(idx));
            e.set("width", (int64_t)1080);
            e.set("height", (int64_t)1920);
            return e;
        };
        arr.push(mk_emu("emu-ark-1", 1, "MAA_1", "arknights", 16485));
        arr.push(mk_emu("emu-end-1", 2, "MaaEnd_1", "endfield", 16484));
        emu_doc.set("emulators", std::move(arr));
        util::write_file((temp_root / "state" / "emulators.json").u8string(), mj::Value::dump_pretty(emu_doc));

        mj::Value ex_doc = mj::Value::object();
        mj::Value ex_arr = mj::Value::array();
        auto mk_ex = [](const std::string& id, const std::string& kind, const std::string& label, const std::string& emu_id) {
            mj::Value e = mj::Value::object();
            e.set("id", id);
            e.set("kind", kind);
            e.set("label", label);
            e.set("emulator_id", emu_id);
            e.set("enabled", true);
            mj::Value c = mj::Value::object();
            if (!emu_id.empty()) {
                c.set("managed_emulator_id", emu_id);
                c.set("mode", "adb");
                c.set("address", "127.0.0.1:16485");
                c.set("adb_path", "adb.exe");
            }
            e.set("connect", std::move(c));
            return e;
        };
        ex_arr.push(mk_ex("exec-maa-1", "maa", "MAA-1", "emu-ark-1"));
        ex_arr.push(mk_ex("exec-maa-3", "maa", "MAA-3", ""));
        ex_doc.set("executors", std::move(ex_arr));
        util::write_file((temp_root / "state" / "executors.json").u8string(), mj::Value::dump_pretty(ex_doc));

        Hub h(mj::Value::object(), /*full_runtime=*/false, /*background=*/false);
        std::string err;
        // Cross-game bind must be rejected.
        assert(!h.set_emulator_binding("emu-end-1", "exec-maa-3", err));
        assert(err.find("不匹配") != std::string::npos);

        // Unbinding MAA-1 clears stale managed_emulator_id / address from connect overrides.
        assert(h.set_emulator_binding("emu-ark-1", "", err));
        ExecutorEntry after;
        assert(h.get_executor("exec-maa-1", after));
        assert(after.emulator_id.empty());
        assert(after.connect.get_str("managed_emulator_id", "").empty());
        assert(after.connect.get_str("address", "").empty());
    }

    std::error_code ec;
    fs::remove_all(temp_root, ec);
    std::puts("[OK] isolation_guard_test passed");
    return 0;
}
