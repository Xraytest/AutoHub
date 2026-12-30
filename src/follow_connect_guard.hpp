#pragma once
#include <chrono>
#include <memory>
#include <mutex>
#include <utility>

namespace hub {

// One gate per emulator. Follow holds operation through stop; connect holds it
// only to publish/remove a lease, never across worker calls or game updates.
class FollowGate {
public:
    using Clock = std::chrono::steady_clock;
    std::mutex operation;

    // Caller holds operation through the decision and any resulting stop.
    bool protected_locked(Clock::time_point now = Clock::now()) const {
        return connections_ != 0 || now < handoff_until_;
    }

    class Connection {
    public:
        explicit Connection(std::shared_ptr<FollowGate> gate) : gate_(std::move(gate)) {
            if (!gate_) return;
            std::lock_guard<std::mutex> lock(gate_->operation);
            ++gate_->connections_;
        }
        Connection(const Connection&) = delete;
        Connection& operator=(const Connection&) = delete;
        void connected() { success_ = true; }
        ~Connection() {
            if (!gate_) return;
            std::lock_guard<std::mutex> lock(gate_->operation);
            // Allow the caller to dispatch its task before the next idle check.
            if (success_) gate_->handoff_until_ = Clock::now() + std::chrono::seconds(2);
            --gate_->connections_;
        }
    private:
        std::shared_ptr<FollowGate> gate_;
        bool success_ = false;
    };

private:
    unsigned connections_ = 0;
    Clock::time_point handoff_until_{};
};

} // namespace hub
