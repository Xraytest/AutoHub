// Independent C++17 regression. Never construct Hub, load state or start a worker.
// From tests in a VS developer prompt: cl /EHsc /std:c++17 /utf-8 /I../src maa_panel_dispatch_test.cpp
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include "../src/hub.hpp"
#include <cstdio>
#include <cstdlib>

using hub::Hub;
using hub::PlanStep;
using Steps = std::vector<PlanStep>;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); return EXIT_FAILURE; \
} } while (false)

static PlanStep step(const std::string& name, const std::string& id = "a") {
    PlanStep s;
    s.exec_id = id;
    s.kind = "maa";
    s.task = name;
    return s;
}

static std::vector<std::string> names(const Steps& steps) {
    std::vector<std::string> out;
    for (const auto& s : steps) out.push_back(s.task);
    return out;
}

int main() {
    // Both unchecked by default. Only the two real checkboxes opt in.
    auto update = step("UserDataUpdate");
    for (int mask = 0; mask < 4; ++mask) {
        auto s = update;
        if (mask & 1) s.params.set("update_oper_box", true);
        if (mask & 2) s.params.set("update_depot", true);
        s.params.set("trigger_interval", 0);
        Steps queue{ s };
        auto notes = Hub::expand_maa_steps(queue);
        CHECK(notes.size() == 1 && notes.front().skipped == (mask == 0));
        CHECK(!notes.front().message.empty());
        std::vector<std::string> expected;
        if (mask & 1) expected.push_back("OperBox");
        if (mask & 2) expected.push_back("Depot");
        CHECK(names(queue) == expected);
        for (auto& t : queue) CHECK(t.params.is_object() && t.params.members().empty());
    }
    auto both = update;
    both.params.set("update_depot", true);
    both.params.set("update_oper_box", true);
    auto depot = step("Depot");
    depot.params.set("marker", 17);
    auto oper = step("OperBox");
    oper.params.set("marker", 42);
    {
        // Manual order: explicit tasks on either side win, including their own parameters.
        Steps queue{ depot, both, step("Fight"), both, oper };
        auto notes = Hub::expand_maa_steps(queue);
        CHECK(notes.size() == 2 && !notes[0].skipped && !notes[1].skipped);
        CHECK(names(queue) == std::vector<std::string>({"Depot", "Fight", "OperBox"}));
        CHECK(queue.front().params.get_int("marker") == 17 && queue.back().params.get_int("marker") == 42);
        CHECK(Hub::expand_maa_steps(queue).empty());
    }
    {
        // Scheduled order: parameters read by original copy key, then task_base_name.
        auto keys = Hub::canonical_task_order("maa", {"CloseDown", "UserDataUpdate#2", "Depot#3", "StartUp"});
        Steps queue;
        for (const auto& key : keys) {
            auto s = step(Hub::task_base_name(key));
            if (key == "UserDataUpdate#2") s.params = both.params;
            if (key == "Depot#3") s.params = depot.params;
            queue.push_back(s);
        }
        Hub::expand_maa_steps(queue);
        CHECK(names(queue) == std::vector<std::string>({"StartUp", "OperBox", "Depot", "CloseDown"}));
        CHECK(queue[2].params.get_int("marker") == 17);
    }
    {
        auto once = step("UserDataUpdate#2");
        once.params.set("update_depot", false);
        once.params.set("__once_update_depot", true);
        auto other = both;
        other.exec_id = "b";
        auto end = step("UserDataUpdate", "c");
        end.kind = "maaend";
        Steps queue{ once, both, other, end };
        Hub::expand_maa_steps(queue);
        CHECK(names(queue) == std::vector<std::string>({"Depot", "OperBox", "OperBox", "Depot", "UserDataUpdate"}));
        CHECK(queue[0].exec_id == "a" && queue[3].exec_id == "b" && queue.back().kind == "maaend");
        CHECK(!once.params.get_bool("update_depot") && once.params.has("__once_update_depot"));
    }
    {
        auto limited = both;
        limited.params.set("trigger_interval", 60);
        Steps queue{ limited, update, step("DepotMaintain#2") };
        auto notes = Hub::expand_maa_steps(queue);
        CHECK(queue.empty() && notes.size() == 3);
        for (const auto& n : notes) CHECK(n.skipped && !n.message.empty());
        CHECK(notes[0].message.find("间隔") != std::string::npos);
        queue = { limited, depot, step("CloseDown") };
        notes = Hub::expand_maa_steps(queue);
        CHECK(notes.size() == 1 && notes.front().skipped);
        CHECK(names(queue) == std::vector<std::string>({"Depot", "CloseDown"}));
    }
    {
        // Empty update alongside both explicit scans is redundant, not a failure.
        auto zero = update;
        zero.params.set("trigger_interval", 0);
        zero.params.set("update_oper_box", false);
        zero.params.set("update_depot", false);
        for (const auto& empty : {update, zero}) {
            Steps queue{ empty, step("OperProgress"), depot, oper, step("SwitchTheme") };
            auto notes = Hub::expand_maa_steps(queue);
            CHECK(notes.size() == 1 && !notes.front().skipped);
            CHECK(names(queue) == std::vector<std::string>({"OperProgress", "Depot", "OperBox", "SwitchTheme"}));
        }
        for (const char* name : {"UserDataUpdate", "UserDataUpdate#2", "DepotMaintain", "DepotMaintain#3"})
            CHECK(Hub::maa_panel_task(name));
        for (const char* name : {"Depot", "OperBox", "Fight", "VideoRecognition", "SSSCopilot", "ParadoxCopilot",
                                 "OperProgress", "SwitchTheme", "Custom"}) CHECK(!Hub::maa_panel_task(name));
    }
    std::puts("PASS maa_panel_dispatch: flags, manual/scheduled order, dedup, once, scope, skips, native types");
}
