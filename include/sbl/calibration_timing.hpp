#pragma once

#include <chrono>
#include <cstddef>

namespace sbl {

class CalibrationTiming {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    void start(Time now) {
        deadline_ = now + std::chrono::seconds(120);
    }

    // 换向、确认角色和等待第一拍都占用本方向的时间，最后给保存回执留 3 秒。
    void begin_direction(Time now, std::size_t remaining) {
        const auto sample_end = deadline_ - std::chrono::seconds(3);
        direction_end_ = now + (sample_end - now) / static_cast<Clock::rep>(remaining);
    }

    bool direction_done(Time now, int samples) const {
        return samples > 0 && now >= direction_end_;
    }

    bool expired(Time now) const { return now >= deadline_; }

private:
    Time deadline_{};
    Time direction_end_{};
};

}  // namespace sbl
