// 探针：验证 normalize_task_params / canonical_task_order 的最终下发形态。
// 不参与产品构建；单独 cl 编译（见 probe_norm.bat）。
#include <winsock2.h>
#include <ws2tcpip.h>
#include "../src/hub.hpp"
#include <cstdio>
#include <string>

using namespace hub;

static void show(const char* tag, const std::string& kind, const std::string& task,
                 const mj::Value& in) {
    mj::Value out = Hub::normalize_task_params(kind, task, in);
    printf("%s %s => %s\n", tag, task.c_str(), mj::Value::dump(out).c_str());
}

int main() {
    // --- Infrast: 面板键 -> 核心参数（maa1 drones_idx=5 必须出 PureGold）
    {
        mj::Value in = mj::Value::object();
        in.set("mode", mj::Value(0));
        in.set("drones_idx", mj::Value(5));
        in.set("dorm_threshold", mj::Value(20));
        for (int i = 0; i < 8; ++i)
            in.set("facility_" + std::to_string(i), mj::Value(true));
        show("M1", "maa", "Infrast", in);
    }
    // --- Infrast: drones_idx 缺失 + 已有 drones 字符串 -> 保留（编辑④ gate）
    {
        mj::Value in = mj::Value::object();
        in.set("drones", mj::Value("Money"));
        in.set("mode", mj::Value(10000));
        show("GATE", "maa", "Infrast", in);
    }
    // --- Infrast: drones_idx=1 (maa3/5 Money)
    {
        mj::Value in = mj::Value::object();
        in.set("drones_idx", mj::Value(1));
        in.set("mode", mj::Value(0));
        show("M35", "maa", "Infrast", in);
    }
    // --- Mall: 分号字符串 -> 数组（中文 UTF-8）
    {
        mj::Value in = mj::Value::object();
        in.set("blacklist_str", mj::Value("\xe5\x8a\xa0\xe6\x80\xa5\xe8\xae\xb8\xe5\x8f\xaf"));  // 加急许可
        in.set("buy_first_str", mj::Value("\xe6\x8b\x9b\xe8\x81\x98\xe8\xae\xb8\xe5\x8f\xaf"));  // 招聘许可
        in.set("shopping", mj::Value(true));
        in.set("visit_friends", mj::Value(true));
        show("MALL", "maa", "Mall", in);
    }
    // --- Mall: 空串不写（保留已有值）
    {
        mj::Value in = mj::Value::object();
        in.set("blacklist_str", mj::Value(""));
        show("MALL-EMPTY", "maa", "Mall", in);
    }
    // --- StartUp: int 下标 -> 字符串
    {
        mj::Value in = mj::Value::object();
        in.set("client_type", mj::Value(0));
        in.set("account_name_set", mj::Value(true));
        show("SU0", "maa", "StartUp", in);
        in.set("client_type", mj::Value(2));
        show("SU2", "maa", "StartUp", in);
        in.set("client_type", mj::Value(9));
        show("SU9", "maa", "StartUp", in);
    }
    // --- StartUp: 字符串直通 / 非法字符串回退 Official / 缺失补 Official
    {
        mj::Value in = mj::Value::object();
        in.set("client_type", mj::Value("Bilibili"));
        show("SUS", "maa", "StartUp", in);
        in.set("client_type", mj::Value("Nonsense"));
        show("SUBAD", "maa", "StartUp", in);
        mj::Value empty = mj::Value::object();
        show("SUEMPTY", "maa", "StartUp", empty);
    }
    // --- Recruit: confirm 数组
    {
        mj::Value in = mj::Value::object();
        in.set("confirm_3", mj::Value(true));
        in.set("confirm_4", mj::Value(true));
        in.set("confirm_5", mj::Value(true));
        in.set("confirm_6", mj::Value(false));
        in.set("refresh", mj::Value(true));
        in.set("times", mj::Value(300));
        show("REC", "maa", "Recruit", in);
    }
    // --- canonical order：task-lists 字典序 -> 官方日常序
    {
        std::vector<std::string> t = { "Award", "Fight", "Infrast", "Mall", "Recruit", "StartUp" };
        auto r = Hub::canonical_task_order("maa", t);
        printf("ORDER-MAA =>");
        for (auto& s : r) printf(" %s", s.c_str());
        printf("\n");
        std::vector<std::string> t2 = { "Award", "StartUp", "Copilot", "CloseDown", "Fight" };
        auto r2 = Hub::canonical_task_order("maa", t2);
        printf("ORDER-MIX =>");
        for (auto& s : r2) printf(" %s", s.c_str());
        printf("\n");
        std::vector<std::string> t3 = { "DailyRewards", "CloseGamePC", "AutoSell" };
        auto r3 = Hub::canonical_task_order("maaend", t3);
        printf("ORDER-END =>");
        for (auto& s : r3) printf(" %s", s.c_str());
        printf("\n");
    }
    // --- Custom: 小游戏参数必须收进 params 子对象（MaaCore CustomTask::set_params 只读 params.*）
    {
        mj::Value in = mj::Value::object();
        mj::Value names = mj::Value::array();
        names.push(std::string("SS@Store@Begin"));
        in.set("task_names", std::move(names));
        in.set("event_shop_blacklist", std::string("\u6570\u636e\u589e\u8865\u4eea;\u9f99\u95e8\u5e01"));
        show("CUS-ESHOP", "maa", "Custom", in);

        mj::Value in2 = mj::Value::object();
        mj::Value names2 = mj::Value::array();
        names2.push(std::string("MiniGame@AutoRaisePotential@Begin"));
        in2.set("task_names", std::move(names2));
        mj::Value arp = mj::Value::object();
        arp.set("use_normal_token", true);
        in2.set("auto_raise_potential", std::move(arp));
        show("CUS-ARP", "maa", "Custom", in2);

        mj::Value in3 = mj::Value::object();
        mj::Value names3 = mj::Value::array();
        names3.push(std::string("MiniGame@SecretFront@Begin@EndingC@\u6e38\u4fa0"));
        in3.set("task_names", std::move(names3));
        show("CUS-SF", "maa", "Custom", in3);
    }
    // --- Copilot: 多作业模式 copilot_list 透传，空 stage_name/support_unit_name 清理
    {
        mj::Value in = mj::Value::object();
        mj::Value list = mj::Value::array();
        mj::Value it = mj::Value::object();
        it.set("id", (int64_t)0);
        it.set("filename", std::string("a.json"));
        it.set("nav_name_override", std::string("\u6d4b\u8bd5"));
        list.push(std::move(it));
        in.set("copilot_list", std::move(list));
        in.set("formation", true);
        in.set("support_unit_usage", (int64_t)1);
        in.set("stage_name", std::string(""));
        show("CP-LIST", "maa", "Copilot", in);
    }
    // --- Copilot: 多作业模式 + catalog 默认补出的空 filename 必须被清掉（否则核心走单文件分支）
    {
        mj::Value in = mj::Value::object();
        mj::Value list = mj::Value::array();
        mj::Value it = mj::Value::object();
        it.set("id", (int64_t)0);
        it.set("filename", std::string("a.json"));
        list.push(std::move(it));
        in.set("copilot_list", std::move(list));
        in.set("filename", std::string(""));
        in.set("loop_times", (int64_t)1);
        show("CP-LIST2", "maa", "Copilot", in);

        mj::Value in2 = mj::Value::object();
        mj::Value l2 = mj::Value::array();
        mj::Value it2 = mj::Value::object();
        it2.set("id", (int64_t)0);
        it2.set("filename", std::string("p.json"));
        l2.push(std::move(it2));
        in2.set("list", std::move(l2));
        in2.set("filename", std::string(""));
        show("CP-PARALIST", "maa", "Copilot", in2);
    }
    // --- 小游戏/自动战斗完整对齐新增参数形态（REQ-180 完全对齐）
    {
        mj::Value in = mj::Value::object();
        mj::Value names = mj::Value::array(); names.push(std::string("SS@Store@Begin"));
        in.set("task_names", std::move(names));
        mj::Value params = mj::Value::object();
        mj::Value es = mj::Value::object();
        mj::Value bl = mj::Value::array(); bl.push(std::string("\u6570\u636e\u589e\u8865\u4eea")); bl.push(std::string("\u81ea\u5b9a\u4e49"));
        es.set("blacklist", std::move(bl));
        params.set("event_shop", std::move(es));
        in.set("params", std::move(params));
        show("CUS-ESHOP2", "maa", "Custom", in);

        mj::Value pp = mj::Value::object();
        mj::Value names2 = mj::Value::array(); names2.push(std::string("MiniGame@PixelPaint@Begin"));
        pp.set("task_names", std::move(names2));
        mj::Value params2 = mj::Value::object();
        mj::Value ppo = mj::Value::object();
        ppo.set("swipe", true);
        ppo.set("grid_delay", (int64_t)0);
        mj::Value groups = mj::Value::array();
        mj::Value g = mj::Value::object();
        g.set("color", (int64_t)0);
        mj::Value pts = mj::Value::array();
        mj::Value pt = mj::Value::array(); pt.push((int64_t)0); pt.push((int64_t)0);
        pts.push(std::move(pt));
        g.set("points", std::move(pts));
        groups.push(std::move(g));
        ppo.set("groups", std::move(groups));
        params2.set("pixel_paint", std::move(ppo));
        pp.set("params", std::move(params2));
        show("CUS-PP", "maa", "Custom", pp);

        mj::Value ra = mj::Value::object();
        ra.set("theme", std::string("RelaunchAnchor"));
        ra.set("mode", (int64_t)48);
        ra.set("increment_mode", (int64_t)0);
        ra.set("num_craft_batches", (int64_t)16);
        mj::Value tools = mj::Value::array(); tools.push(std::string("\u8367\u5149\u68d2"));
        ra.set("tools_to_craft", std::move(tools));
        ra.set("clear_store", false);
        show("RA-OFFICIAL", "maa", "Reclamation", ra);

        mj::Value sp = mj::Value::object();
        sp.set("mode", std::string("badge"));
        sp.set("theme", std::string("Regulation"));
        sp.set("target", (int64_t)3);
        sp.set("runs", (int64_t)60);
        sp.set("attempts", (int64_t)0);
        show("STRONGHOLD", "maa", "StrongholdProtocol", sp);

        mj::Value cp = mj::Value::object();
        mj::Value cl = mj::Value::array();
        mj::Value it = mj::Value::object();
        it.set("id", (int64_t)0);
        it.set("filename", std::string("a.json"));
        it.set("is_raid", false);
        cl.push(std::move(it));
        cp.set("copilot_list", std::move(cl));
        cp.set("filename", std::string(""));
        cp.set("formation", true);
        cp.set("formation_index", (int64_t)2);
        cp.set("support_unit_usage", (int64_t)3);
        cp.set("add_trust", true);
        cp.set("ignore_requirements", true);
        cp.set("loop_times", (int64_t)1);
        cp.set("use_sanity_potion", true);
        cp.set("operbox_data_path", std::string("D:\\data\\OperBoxData.json"));
        mj::Value ua = mj::Value::array();
        mj::Value u = mj::Value::object();
        u.set("name", std::string("\u68d8\u523a"));
        u.set("skill", (int64_t)3);
        u.set("module", (int64_t)2);
        ua.push(std::move(u));
        cp.set("user_additional", std::move(ua));
        show("CP-FULL", "maa", "Copilot", cp);
    }
    printf("PROBE-DONE\n");
    return 0;
}
