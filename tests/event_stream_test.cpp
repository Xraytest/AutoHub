// 独立 C++17 回归：Hub 事件序号流（events_since）在突发/超量时按序无损拉取。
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
#include "../src/hub.hpp"

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); return EXIT_FAILURE; \
} } while (false)

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    hub::Hub h(mj::Value::object(), false);
    const int N = (int)hub::kHubEventsKeep + 6000;
    for (int i = 0; i < N; ++i) {
        hub::AdapterEvent ev;
        ev.app = "maaend";
        ev.source = "fw:Node.Action.Starting";
        ev.category = "node";
        ev.what = "Node.Action.Starting";
        ev.task = "VisitFriends";
        ev.raw = "{\"node_name\":\"VisitFriendsMain\"}";
        ev.details = mj::Value::object();
        h.on_worker_event("exec-stream-test", ev);
    }
    auto all = h.events_since(0, 100000);
    CHECK(!all.empty());
    CHECK(all.size() <= hub::kHubEventsKeep);
    CHECK(all.back()->seq_ == (uint64_t)N);
    CHECK(all.front()->seq_ > 0);
    for (size_t i = 1; i < all.size(); ++i) {
        CHECK(all[i]->seq_ == all[i - 1]->seq_ + 1);
        CHECK(all[i]->id_ == std::to_string(all[i]->seq_));
    }
    const uint64_t cut = (uint64_t)N - 99;
    auto tail = h.events_since(cut, 100000);
    CHECK(tail.size() == 99);
    CHECK(tail.front()->seq_ == cut + 1);
    CHECK(tail.back()->seq_ == (uint64_t)N);
    // 所有事件都保留原始字段，供 UI 完整折行显示
    CHECK(tail.back()->what == "Node.Action.Starting");
    CHECK(tail.back()->raw == "{\"node_name\":\"VisitFriendsMain\"}");
    std::printf("EVENT_STREAM ALL OK (retained=%zu/%d)\n", all.size(), N);
    return 0;
}
