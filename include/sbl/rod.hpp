#pragma once

#include "sbl/types.hpp"

#include <string>
#include <vector>

namespace sbl {

// 一座连杆。水面端、姿态和载体杆臂都到齐才能反推水下端。
struct RodReading {
    std::string id;
    double length_m{0.0};
    Vec3 surface{};
    // 载体坐标杆臂，从水面端指向水下端。X 指向杆的右侧，Y 沿航向，Z 向上。
    double lever_x{0.0};
    double lever_y{0.0};
    double lever_z{0.0};
    bool has_lever_arm{false};
    double pitch_deg{0.0};
    double roll_deg{0.0};
    double yaw_deg{0.0};
    bool has_surface{false};
    bool has_solved{false};
    bool has_dt{false};
    int dt_us{0};
};

// snapshot 为 true 时，rods 是这一条报文里的全部连杆。为 false 时只有一台设备。
bool read_rods(const std::string& payload, int& seq, std::vector<RodReading>& rods, bool& snapshot, std::string& error);

// 载体杆臂按姿态转到船体坐标后，从水面端指向水下端。航向 0° 沿船艏，正角度向右舷。
Vec3 underwater_from_surface(const RodReading& rod);

// 接收杆：设备号是 rx- 或 xbox-rx- 加正整数，并且有水面 RTK、姿态和可用的载体杆臂。
bool sound_speed_candidate(const RodReading& rod);

// 在全部接收杆里取水下位置距离最大的两台。再随机分发送端和接收端。
bool choose_sound_speed_pair(const std::vector<RodReading>& rods, std::string& transmitter_id, std::string& receiver_id);

struct SoundSpeedDirection {
    std::string transmitter_id;
    std::string receiver_id;
};

// 全部齐备接收杆的有向配对。同一发射端的各个方向排在一起，杆的先后按 id 字典序。
std::vector<SoundSpeedDirection> sound_speed_directions(const std::vector<RodReading>& rods);

// 声速 = 两端水下距离 / 接收端时间差。时间差单位微秒，距离单位米，声速单位米/秒。
bool sound_speed_from_pair(const RodReading& transmitter, const RodReading& receiver, double& distance_m, double& speed_mps);

// 已经反推出水下端的连杆都写入。没有可发的站时返回 false。
bool rod_position_message(int seq, const std::vector<RodReading>& rods, std::string& payload);

}  // namespace sbl
