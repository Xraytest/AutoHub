// 执行器账号自动检查与登录（仅 MAA 官服；终末地等需手机验证码的核心不走此流程）
// 严格安全约束：只走「密码登录」入口，绝不点击「获取验证码」或任何会发送短信验证码的控件。
#pragma once
#include "accounts.hpp"
#include "maa_login.hpp"
#include "util.hpp"
#include "json.hpp"
#include <string>
#include <vector>
#include <algorithm>

namespace hub {
namespace account_login {

struct AdbCtx { std::string adb; std::string serial; bool ok = false; };

inline AdbCtx resolve_adb(const mj::Value& cfg) {
    AdbCtx c;
    c.adb = cfg.get_path_str("adb.adb_path", "");
    c.serial = cfg.get_path_str("adb.address", "");
    c.ok = !c.adb.empty() && !c.serial.empty() &&
           cfg.get_path_str("connect.mode", "") == "adb";
    return c;
}

inline bool adb_shell(const AdbCtx& c, const std::wstring& args, std::string& out, DWORD ms = 8000) {
    if (!c.ok) return false;
    std::wstring cmd = L"\"" + util::utf8_to_wide(c.adb) + L"\" -s \"" +
                       util::utf8_to_wide(c.serial) + L"\" shell " + args;
    return util::run_capture(cmd, out, ms);
}

inline void adb_tap(const AdbCtx& c, int x, int y) {
    std::string o;
    adb_shell(c, L"input tap " + std::to_wstring(x) + L" " + std::to_wstring(y), o, 4000);
}

inline bool adb_screen_size(const AdbCtx& c, int& w, int& h) {
    std::string out;
    if (!adb_shell(c, L"wm size", out, 4000)) return false;
    // Physical size: 1080x1920
    size_t p = out.find("Physical size:");
    if (p == std::string::npos) return false;
    size_t x = out.find('x', p);
    if (x == std::string::npos) return false;
    w = std::atoi(out.substr(p + 14, x - (p + 14)).c_str());
    h = std::atoi(out.substr(x + 1).c_str());
    return w > 0 && h > 0;
}

// 在密码登录界面填入账号密码并点击登录。
// 坐标基准为 1920x1080（横屏）与 1080x1920（竖屏由游戏强横屏，实际 1920x1080），按比例缩放。
inline bool fill_password_login(const AdbCtx& c, const std::string& phone, const std::string& password,
                                std::string& err) {
    int w = 0, h = 0;
    if (!adb_screen_size(c, w, h)) { err = "无法获取屏幕尺寸"; return false; }
    // 游戏为横屏 1920x1080；若 wm size 报竖屏，仍按横屏宽高交换判断
    int sw = w > h ? w : h, sh = w > h ? h : w;
    auto sx = [&](int base) { return (int)((double)base / 1920.0 * sw); };
    auto sy = [&](int base) { return (int)((double)base / 1080.0 * sh); };
    std::string out;
    // 从「开始唤醒」登录页进入：账号管理 → 登录其他账号 → 密码登录（全程不经过验证码入口）
    adb_tap(c, sx(1147), sy(1029));
    adb_shell(c, L"sleep 2", out, 4000);
    adb_tap(c, sx(960), sy(752));
    adb_shell(c, L"sleep 2", out, 4000);
    adb_tap(c, sx(1212), sy(850));
    adb_shell(c, L"sleep 2", out, 4000);
    // 账号输入框
    adb_tap(c, sx(960), sy(424));
    adb_shell(c, L"input keyevent KEYCODE_MOVE_END", out, 3000);
    adb_shell(c, L"input text " + util::utf8_to_wide(phone), out, 5000);
    // 密码输入框
    adb_tap(c, sx(960), sy(545));
    adb_shell(c, L"input keyevent KEYCODE_MOVE_END", out, 3000);
    adb_shell(c, L"input text " + util::utf8_to_wide(password), out, 5000);
    // 勾选用户协议
    adb_tap(c, sx(676), sy(667));
    // 点击「登录」（密码登录页；此页面没有「获取验证码」按钮）
    adb_tap(c, sx(960), sy(767));
    return true;
}

// 登录屏幕检测：复用 maa_login::at_login 的 StartToWakeUp 模板识别。
inline bool at_login_screen(const mj::Value& cfg) {
    return maa_login::at_login(cfg);
}

// 校验目标配置是否明确绑定到预期托管模拟器（防止未绑定/错配执行器对其他模拟器盲填账密）。
inline bool binding_matches(const mj::Value& cfg, const std::string& expected_emu_id,
                            const std::string& expected_serial, std::string& reason) {
    reason.clear();
    if (expected_emu_id.empty() || expected_serial.empty()) {
        reason = "未绑定托管模拟器，已拒绝自动登录";
        return false;
    }
    if (cfg.get_str("package_name", "") != "com.hypergryph.arknights") {
        reason = "目标包名不是明日方舟，已拒绝自动登录";
        return false;
    }
    if (cfg.get_path_str("connect.mode", "") != "adb") {
        reason = "非 ADB 模式，已拒绝自动登录";
        return false;
    }
    const std::string managed = cfg.get_path_str("connect.managed_emulator_id", "");
    if (managed != expected_emu_id) {
        reason = "托管模拟器归属不一致（配置=" + managed + "，预期=" + expected_emu_id + "），已拒绝自动登录";
        return false;
    }
    const std::string addr = cfg.get_path_str("adb.address", "");
    if (addr != expected_serial) {
        reason = "ADB 地址与绑定模拟器不一致（配置=" + addr + "，预期=" + expected_serial + "），已拒绝自动登录";
        return false;
    }
    return true;
}

// 执行器启动游戏后的自动账号检查/登录。
// 返回值：0=未配置/不适用/归属校验未通过，1=已处于登录态或不需要处理，2=已执行账号密码登录。
inline int ensure_account_login(const mj::Value& cfg, const Account& acc,
                                const std::string& expected_emu_id,
                                const std::string& expected_serial,
                                std::string& detail) {
    detail.clear();
    if (!acc.auto_login || acc.login_phone.empty() || acc.login_password.empty()) return 0;
    if (cfg.get_str("package_name", "") != "com.hypergryph.arknights") return 0;
    if (!binding_matches(cfg, expected_emu_id, expected_serial, detail)) {
        util::trace("[account-login] refused: " + detail);
        return 0;
    }
    AdbCtx c = resolve_adb(cfg);
    if (!c.ok) { detail = "未配置 ADB，跳过自动登录"; return 0; }
    // 只有在登录界面才执行账密登录；已在游戏内则由 MAA StartUp account_name 负责切换已保存账号。
    if (!at_login_screen(cfg)) return 1;
    std::string err;
    if (!fill_password_login(c, acc.login_phone, acc.login_password, err)) {
        detail = "自动登录失败: " + err;
        util::trace("[account-login] " + detail);
        return 1;
    }
    detail = "已在登录界面使用预设账号密码登录";
    util::trace("[account-login] password login submitted for " + acc.label +
                " emu=" + expected_emu_id + " addr=" + expected_serial +
                " id=" + acc.identifier);
    return 2;
}

} // namespace account_login
} // namespace hub
