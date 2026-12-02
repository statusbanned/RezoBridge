#pragma once
#include <array>
#include <algorithm>
#include <chrono>

enum class MotionUpdate { None, Moving, Neutral };

class MotionCadence {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Interval = std::chrono::microseconds;

    static constexpr Interval initialInterval = std::chrono::milliseconds(5);
    static constexpr Interval resetDelay(Interval average) { return average * 3 / 2; }

    Interval average() const {
        return count ? total / count : initialInterval;
    }
    Time deadline() const { return due; }
    bool expired(Time now) const { return due != Time{} && now >= due; }

    void observe(MotionUpdate update, Time now) {
        if (update == MotionUpdate::Neutral) {
            due = {};
            last = {};
        } else if (update == MotionUpdate::Moving) {
            if (last != Time{} && now > last) {
                const auto gap = std::chrono::duration_cast<Interval>(now - last);
                // A pause between bursts is not representative of the stream cadence.
                if (gap <= std::chrono::milliseconds(250)) {
                    const auto sample = (std::max)(gap, Interval{1000});
                    total += sample - intervals[next];
                    intervals[next] = sample;
                    next = (next + 1) % intervals.size();
                    if (count < static_cast<int>(intervals.size())) ++count;
                }
            }
            last = now;
            due = now + resetDelay(average());
        }
    }

private:
    std::array<Interval, 16> intervals{};
    size_t next = 0;
    int count = 0;
    Interval total{};
    Time last{}, due{};
};
