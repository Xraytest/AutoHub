#include "../src/follow_connect_guard.hpp"
#include <cassert>
#include <future>
#include <iostream>

using hub::FollowGate;
using namespace std::chrono_literals;
using Gate = std::shared_ptr<FollowGate>;

static bool may_stop(const Gate& gate) {
    std::lock_guard<std::mutex> lock(gate->operation);
    return !gate->protected_locked();
}

static bool fail_connect(const Gate& gate, bool throws) {
    FollowGate::Connection lease(gate);
    assert(!may_stop(gate));
    if (throws) throw 42;
    return false;
}

int main() {
    auto a = std::make_shared<FollowGate>();
    auto b = std::make_shared<FollowGate>();
    FollowGate::Connection unmanaged(nullptr);
    assert(may_stop(a));
    assert(!fail_connect(a, false) && may_stop(a));
    try { fail_connect(a, true); assert(false); } catch (int) {}
    assert(may_stop(a));

    // A queued idle decision must be rechecked after connect enters.
    std::promise<void> dispatch;
    auto queued = std::async(std::launch::async, [&] {
        dispatch.get_future().wait();
        return may_stop(a);
    });
    {
        FollowGate::Connection first(a);
        dispatch.set_value();
        assert(!queued.get());
        assert(may_stop(b));
        assert(!fail_connect(a, false));
        assert(!may_stop(a));
    }
    assert(may_stop(a));

    // A committed stop must finish before connect enters.
    std::unique_lock<std::mutex> stopping(a->operation);
    assert(!a->protected_locked());
    std::promise<void> attempting;
    auto connect = std::async(std::launch::async, [&] {
        attempting.set_value();
        FollowGate::Connection lease(a);
        lease.connected();
    });
    attempting.get_future().wait();
    assert(connect.wait_for(30ms) == std::future_status::timeout);
    stopping.unlock();
    connect.get();
    assert(!may_stop(a));
    assert(!fail_connect(a, false) && !may_stop(a));
    {
        std::lock_guard<std::mutex> lock(a->operation);
        assert(!a->protected_locked(FollowGate::Clock::now() + 3s));
    }
    std::cout << "follow_connect_guard PASS" << std::endl;
}
