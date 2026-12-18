// 独立 C++17 回归测试：事件负载收缩（不构造 Hub、不加载状态、不启动 worker）。
// 编译（VS 开发者命令行，在 tests 下）：
//   cl /nologo /EHsc /std:c++17 /utf-8 /I../src event_slim_test.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../src/hub.hpp"

using hub::slim_event_payload;
using hub::kHubEventRawMax;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); return EXIT_FAILURE; \
} } while (false)

static bool valid_utf8(const std::string& s) {
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        size_t n = 0;
        if (c < 0x80) n = 0;
        else if ((c & 0xE0) == 0xC0) n = 1;
        else if ((c & 0xF0) == 0xE0) n = 2;
        else if ((c & 0xF8) == 0xF0) n = 3;
        else return false;
        if (i + n >= s.size() && n) return false;
        for (size_t k = 1; k <= n; ++k) {
            if ((((unsigned char)s[i + k]) & 0xC0) != 0x80) return false;
        }
        i += n + 1;
    }
    return true;
}

static mj::Value make_operbox(size_t count) {
    mj::Value ops = mj::Value::array();
    for (size_t i = 0; i < count; ++i) {
        mj::Value op = mj::Value::object();
        op.set("id", mj::Value("char_" + std::to_string(i) + "_test"));
        op.set("name", mj::Value("测试干员" + std::to_string(i)));
        op.set("name_en", mj::Value("Test Operator " + std::to_string(i)));
        op.set("name_jp", mj::Value("テスト" + std::to_string(i)));
        op.set("name_kr", mj::Value("테스트" + std::to_string(i)));
        op.set("own", mj::Value(i % 2 == 0));
        op.set("rarity", mj::Value((int64_t)(i % 6 + 1)));
        ops.push(std::move(op));
    }
    mj::Value details = mj::Value::object();
    details.set("all_opers", std::move(ops));
    details.set("done", mj::Value(true));
    details.set("own_opers", mj::Value::array());
    mj::Value root = mj::Value::object();
    root.set("class", mj::Value("asst::OperBoxRecognitionTask"));
    root.set("details", std::move(details));
    root.set("subtask", mj::Value("OperBoxRecognitionTask"));
    root.set("taskchain", mj::Value("OperBox"));
    root.set("taskid", mj::Value((int64_t)45));
    root.set("uuid", mj::Value("8e8398ba28c09d4a"));
    root.set("what", mj::Value("OperBoxInfo"));
    return root;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    // 1) 典型 OperBoxInfo（~600 干员，80KB+ raw）：收缩后仍是可解析的同结构 JSON。
    {
        mj::Value root = make_operbox(600);
        std::string raw = mj::Value::dump(root);
        CHECK(raw.size() > 80000);
        mj::Value od;
        std::string oraw;
        slim_event_payload("maa", root, raw, od, oraw);
        CHECK(oraw.size() <= kHubEventRawMax);
        mj::Value parsed;
        CHECK(mj::try_parse(oraw, parsed));
        CHECK(parsed.get_str("what", "") == "OperBoxInfo");
        CHECK(parsed.get_str("taskchain", "") == "OperBox");
        auto* d = parsed.find("details");
        CHECK(d && d->is_object());
        CHECK(d->get_bool("done", false));
        CHECK(d->find("all_opers") == nullptr);   // 大数组整段丢弃，不截成半截列表
        CHECK(od.get_str("what", "") == "OperBoxInfo");
        auto* odet = od.find("details");
        CHECK(odet && odet->is_object() && odet->get_bool("done", false));
        CHECK(odet->find("all_opers") == nullptr);
    }
    // 2) 普通小事件原样保留（阶段掉落、TaskChainError 的 why 等界面字段不变）。
    {
        mj::Value root = mj::Value::object();
        root.set("class", mj::Value("asst::StageDropsTaskPlugin"));
        mj::Value det = mj::Value::object();
        det.set("stage", mj::Value("1-7"));
        det.set("times", mj::Value((int64_t)3));
        root.set("details", std::move(det));
        root.set("why", mj::Value(""));
        root.set("subtask", mj::Value("StageDrops"));
        root.set("taskchain", mj::Value("Fight"));
        root.set("taskid", mj::Value((int64_t)41));
        root.set("what", mj::Value("StageDrops"));
        std::string raw = mj::Value::dump(root);
        CHECK(raw.size() <= kHubEventRawMax);
        mj::Value od;
        std::string oraw;
        slim_event_payload("maa", root, raw, od, oraw);
        CHECK(oraw == raw);
        CHECK(mj::Value::dump(od) == mj::Value::dump(root));
        // 哪怕被强制收缩（构造超长但结构简单的事件），关键字段仍在。
        std::string padded = raw;
        padded.insert(padded.size() - 1, ",\"pad\":\"" + std::string(3000, 'x') + "\"");
        mj::Value od2;
        std::string oraw2;
        slim_event_payload("maa", root, padded, od2, oraw2);
        mj::Value p2;
        CHECK(mj::try_parse(oraw2, p2));
        CHECK(p2.get_str("what", "") == "StageDrops");
        auto* pd = p2.find("details");
        CHECK(pd && pd->get_str("stage", "") == "1-7" && pd->get_int("times", 0) == 3);
        CHECK(p2.get_str("why", "missing") == "");
    }
    // 3) 小数组保留、超大数组丢弃；大对象不整段复制。
    {
        mj::Value root = mj::Value::object();
        root.set("what", mj::Value("TestEvent"));
        mj::Value few_tags = mj::Value::array();
        for (int i = 0; i < 5; ++i) few_tags.push(mj::Value("tag" + std::to_string(i)));
        mj::Value many_tags = mj::Value::array();
        for (int i = 0; i < 40; ++i) many_tags.push(mj::Value("x" + std::to_string(i)));
        mj::Value det = mj::Value::object();
        det.set("tags", few_tags);
        det.set("many", many_tags);
        det.set("pad", mj::Value(std::string(4000, 'y')));
        root.set("details", std::move(det));
        std::string raw = mj::Value::dump(root);
        CHECK(raw.size() > kHubEventRawMax);
        mj::Value od;
        std::string oraw;
        slim_event_payload("maa", root, raw, od, oraw);
        mj::Value parsed;
        CHECK(mj::try_parse(oraw, parsed));
        auto* d = parsed.find("details");
        CHECK(d && d->is_object());
        auto* tags = d->find("tags");
        CHECK(tags && tags->is_array() && tags->items().size() == 5);
        CHECK(d->find("many") == nullptr);
        auto* pad = d->find("pad");
        CHECK(pad && pad->is_string() && pad->as_string().size() <= 163);
    }
    // 4) MaaEnd 等非 MAA 来源：raw 直接展示，超限按 UTF-8 安全截断为纯文本。
    {
        std::string long_raw;
        for (int i = 0; i < 800; ++i) long_raw += "节点识别结果";   // 中文多字节
        CHECK(long_raw.size() > 2048);
        mj::Value det = mj::Value::object();
        det.set("entry", mj::Value("Test"));
        for (int i = 0; i < 100; ++i) det.set("k" + std::to_string(i), mj::Value("v"));
        mj::Value od;
        std::string oraw;
        slim_event_payload("maaend", det, long_raw, od, oraw);
        CHECK(oraw.size() <= 1024 + 3);
        CHECK(oraw.size() > 900);
        CHECK(oraw.compare(oraw.size() - 3, 3, "...") == 0);
        CHECK(valid_utf8(oraw));
    }
    // 5) 非 UTF-8 边界：在完整多字节字符处截断。
    {
        std::string raw;
        for (int i = 0; i < 1000; ++i) raw += "\xE6\xB5\x8B\xE8\xAF\x95";  // 测试
        mj::Value od;
        std::string oraw;
        slim_event_payload("maa", mj::Value::array(), raw, od, oraw);
        CHECK(valid_utf8(oraw));
        CHECK(oraw.size() <= kHubEventRawMax + 3);
        CHECK(od.get_bool("_truncated", false));
        // MaaAdapter 解析失败时 details 为 {"_raw": <原文>}：收缩仍应给出可解析小 JSON。
        mj::Value bad = mj::Value::object();
        bad.set("_raw", mj::Value(raw));
        mj::Value od2;
        std::string oraw2;
        slim_event_payload("maa", bad, raw, od2, oraw2);
        CHECK(oraw2.size() <= kHubEventRawMax);
        mj::Value parsed;
        CHECK(mj::try_parse(oraw2, parsed));
        auto* rr = parsed.find("_raw");
        CHECK(rr && rr->is_string() && rr->as_string().size() <= 163);
    }
    // 6) 业务数据事件取舍：进度事件与空结果不得覆盖有效数据。
    {
        auto mk_depot = [](bool done, const char* data) {
            mj::Value root = mj::Value::object();
            root.set("what", mj::Value("DepotInfo"));
            mj::Value det = mj::Value::object();
            det.set("data", mj::Value(data));
            det.set("done", mj::Value(done));
            root.set("details", std::move(det));
            return root;
        };
        auto mk_oper = [](bool done, int own_n) {
            mj::Value root = mj::Value::object();
            root.set("what", mj::Value("OperBoxInfo"));
            mj::Value det = mj::Value::object();
            det.set("all_opers", mj::Value::array());
            mj::Value own = mj::Value::array();
            for (int i = 0; i < own_n; ++i) {
                mj::Value op = mj::Value::object();
                op.set("id", mj::Value("char_" + std::to_string(i)));
                own.push(std::move(op));
            }
            det.set("own_opers", std::move(own));
            det.set("done", mj::Value(done));
            root.set("details", std::move(det));
            return root;
        };
        mj::Value good_depot = mk_depot(true, "{\"2001\":9571}");
        mj::Value empty_depot = mk_depot(true, "{}");
        mj::Value prog_depot = mk_depot(false, "{\"2001\":9571}");
        CHECK(hub::should_accept_data_event("DepotInfo", good_depot, nullptr));
        CHECK(!hub::should_accept_data_event("DepotInfo", prog_depot, nullptr));
        CHECK(!hub::should_accept_data_event("DepotInfo", empty_depot, &good_depot));
        CHECK(hub::should_accept_data_event("DepotInfo", good_depot, &empty_depot));
        CHECK(hub::should_accept_data_event("DepotInfo", empty_depot, nullptr));
        mj::Value good_oper = mk_oper(true, 353);
        mj::Value empty_oper = mk_oper(true, 0);
        mj::Value prog_oper = mk_oper(false, 14);
        CHECK(hub::should_accept_data_event("OperBoxInfo", good_oper, nullptr));
        CHECK(!hub::should_accept_data_event("OperBoxInfo", prog_oper, nullptr));
        CHECK(!hub::should_accept_data_event("OperBoxInfo", empty_oper, &good_oper));
        CHECK(hub::should_accept_data_event("OperBoxInfo", empty_oper, nullptr));
        // 其他数据键不受限（掉落每次都是完整数据）。
        mj::Value sd = mj::Value::object();
        sd.set("what", mj::Value("StageDrops"));
        CHECK(hub::should_accept_data_event("StageDrops", sd, nullptr));
    }
    std::printf("event_slim_test: ALL OK\n");
    return 0;
}
