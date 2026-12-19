// 独立 C++17 回归：MaaAdapter::offline_confirm_abort_reason 对真实回调 JSON 的分类。
// 编译（VS 开发者命令行，在 tests 下）：
//   cl /nologo /EHsc /std:c++17 /utf-8 /I../src maa_offline_test.cpp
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

#include "../src/adapters/maa_adapter.hpp"

using hub::MaaAdapter;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); return EXIT_FAILURE; \
} } while (false)

static mj::Value parse_json(const char* s) {
    mj::Value v;
    if (!mj::try_parse(s, v)) { std::fprintf(stderr, "bad fixture json\n"); std::exit(2); }
    return v;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    // 12:00 实况：Recruit 被资源载入异常弹窗 Stop 命中 → 必须判中止
    {
        auto d = parse_json(
            R"({"class":"asst::ProcessTask","details":{"action":"Stop","algorithm":"MatchTemplate","exec_times":1,"max_times":2147483647,"result":{"rect":[360,459,548,65],"score":0.984445,"template":"OfflineConfirm.png"},"task":"OfflineConfirm"},"first":["RecruitBegin"],"pre_task":"RecruitBegin","subtask":"ProcessTask","taskchain":"Recruit","taskid":38,"uuid":"8e8398ba28c09d4a"})");
        CHECK(!MaaAdapter::offline_confirm_abort_reason("SubTaskStart", d).empty());
    }
    // 12:00 实况：StartUp OfflineConfirmImpl 重试 6/6 耗尽 → 判中止
    {
        auto d = parse_json(
            R"({"class":"asst::ProcessTask","details":{"exec_times":6,"max_times":6,"task":"OfflineConfirmImpl"},"first":["StartAtHome"],"pre_task":"StartUp@OfflineConfirmImpl","subtask":"ProcessTask","taskchain":"StartUp","taskid":0,"uuid":"8e8398ba28c09d4a","what":"ExceededLimit"})");
        CHECK(!MaaAdapter::offline_confirm_abort_reason("ExceededLimit", d).empty());
    }
    // 08:00 成功运行：StartUp 正常耗尽 3/3（task=StartUp）→ 不得误报
    {
        auto d = parse_json(
            R"({"class":"asst::ProcessTask","details":{"exec_times":3,"max_times":3,"task":"StartUp"},"subtask":"ProcessTask","taskchain":"StartUp","taskid":37,"uuid":"u","what":"ExceededLimit"})");
        CHECK(MaaAdapter::offline_confirm_abort_reason("ExceededLimit", d).empty());
    }
    // 正常停止（理智不足的 Fight：action=Stop 但模板不是 OfflineConfirm.png）→ 不得误报
    {
        auto d = parse_json(
            R"({"class":"asst::ProcessTask","details":{"action":"Stop","algorithm":"JustReturn","exec_times":1,"max_times":2147483647,"result":{},"task":"Stop"},"subtask":"ProcessTask","taskchain":"Fight","taskid":40,"uuid":"u"})");
        CHECK(MaaAdapter::offline_confirm_abort_reason("SubTaskStart", d).empty());
    }
    // 正常 Recruit 的 OCR 停止事件 → 不得误报
    {
        auto d = parse_json(
            R"({"class":"asst::ProcessTask","details":{"action":"Stop","algorithm":"OcrDetect","exec_times":1,"max_times":2147483647,"result":{},"task":"RecruitFlag"},"subtask":"ProcessTask","taskchain":"Recruit","taskid":38,"uuid":"u"})");
        CHECK(MaaAdapter::offline_confirm_abort_reason("SubTaskStart", d).empty());
    }
    std::printf("maa_offline_test: ALL OK\n");
    return 0;
}
