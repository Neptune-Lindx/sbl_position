#include "sbl/calibration_timing.hpp"

#include <iostream>

using namespace std::chrono_literals;
using sbl::CalibrationTiming;

int main() {
    CalibrationTiming timing;
    const CalibrationTiming::Time start{};
    for (int rods : {2, 3, 4, 5}) {
        timing.start(start);
        // 第一步用掉 3 秒，换向和等待首个样本用掉 2 秒。
        auto now = start + 3s;
        for (int remaining = rods * (rods - 1); remaining > 0; --remaining) {
            timing.begin_direction(now, remaining);
            now += 2s;
            if (timing.direction_done(now, 1)) {
                return 1;
            }
            while (!timing.direction_done(now, 1) && !timing.expired(now)) {
                now += 100ms;
            }
            if (timing.direction_done(now, 0) || timing.expired(now)) {
                return 2;
            }
        }
        if (now != start + 117s) {
            std::cerr << rods << " rods finished sampling outside the budget\n";
            return 3;
        }
    }
    // 延迟换向后按剩余时间分配，不延长整轮期限。
    timing.start(start);
    timing.begin_direction(start + 107s, 2);
    if (timing.direction_done(start + 111s, 1) || !timing.direction_done(start + 112s, 1)) {
        return 4;
    }
    timing.begin_direction(start + 113s, 1);
    if (timing.direction_done(start + 120s, 0) || !timing.expired(start + 120s) ||
        timing.expired(start + 119999ms)) {
        return 5;
    }
    timing.start(start + 120s);
    return timing.expired(start + 121s) ? 6 : 0;
}
