// A tiny script runner for timed game sequences: a queue of "call this" and "wait N seconds" steps.
// A step that queues more steps while it runs gets them inserted right after itself, in order, so a
// routine can call sub-routines like the original's awaits:
//
//   seq.call([&]{ cam.go("enemy"); });  seq.wait(0.8f);  seq.call([&]{ loadShells(); });
#pragma once
#include <deque>
#include <functional>
#include <vector>

namespace br::game {

class Seq {
public:
    using Fn = std::function<void()>;

    void call(Fn fn) { push({0.f, std::move(fn), nullptr}); }
    void wait(float seconds) { push({seconds, nullptr, nullptr}); }
    // wait until pred() is true (checked every frame)
    void until(std::function<bool()> pred) { push({0.f, nullptr, std::move(pred)}); }

    bool busy() const { return !q_.empty() || running_; }
    void clear() { q_.clear(); pend_.clear(); }

    void update(float dt) {
        float budget = dt;
        while (!q_.empty()) {
            Step& s = q_.front();
            if (s.until) {
                if (!s.until()) return;
                q_.pop_front();
                continue;
            }
            if (s.wait > 0.f) {
                if (budget <= 0.f) return;
                float used = s.wait < budget ? s.wait : budget;
                s.wait -= used;
                budget -= used;
                if (s.wait > 1e-6f) return;
                q_.pop_front();
                continue;
            }
            Fn fn = std::move(s.fn);
            q_.pop_front();
            running_ = true;
            if (fn) fn();
            running_ = false;
            // splice what the step queued in front of the rest
            for (auto it = pend_.rbegin(); it != pend_.rend(); ++it) q_.push_front(std::move(*it));
            pend_.clear();
        }
    }

private:
    struct Step {
        float wait;
        Fn fn;
        std::function<bool()> until;
    };
    void push(Step s) {
        if (running_) pend_.push_back(std::move(s));
        else q_.push_back(std::move(s));
    }
    std::deque<Step> q_;
    std::vector<Step> pend_;
    bool running_ = false;
};

} // namespace br::game
