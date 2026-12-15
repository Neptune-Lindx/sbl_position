#pragma once

#include "sbl/base_id.hpp"
#include "sbl/request.hpp"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace sbl {

struct EvaluateFix {
    int seq{0};
    std::string transmitter_id;
    double height{0.0};
    bool has_height{false};
    bool has_sound_speed{false};
    double sound_speed_mps{0.0};
    bool transmitter_state_stale{false};
    bool transmitter_info_stale{false};
    UsedBaseIds bases;
};

// 从 sbl.evaluate.v1 或 v2 取出本轮基站、斜距和高度。不按数组顺序填 A、B、C。
bool read_evaluate(const std::string& payload, SolveRequest& request, EvaluateFix& fix,
                   std::vector<LayoutReceiver>& receivers, std::string& error);

// 一台设备一条 xBoxRtkMeasurement 里用到的量。
struct XboxDevice {
    std::string node_id;
    std::string sn;
    std::int64_t time_ms{0};
    int record_id{0};
    bool robot{false};
    bool has_height{false};
    double height_m{0.0};
    bool has_underwater{false};
    Vec3 underwater{};
    int base_id{0};
    bool has_base_id{false};
    bool has_range{false};
    double range_m{0.0};
    bool has_tof{false};
    int tof_us{0};
    bool has_sound_speed{false};
    double sound_speed_mps{0.0};
    bool has_depth{false};
    double depth_m{0.0};
    bool has_depth_report{false};
    double depth_report_m{0.0};
    bool has_depth_status{false};
    int depth_status{-1};
    bool has_known_height{false};
    bool has_measurement{false};
    bool has_measurement_valid{false};
    bool measurement_valid{false};
    std::string measurement_reason;
    bool has_time_valid{false};
    bool time_valid{false};
    bool has_surface_flag{false};
    bool surface_valid{false};
    bool has_attitude_flag{false};
    bool attitude_valid{false};
    bool has_yaw_aiding{false};
    int yaw_aiding_state{0};
    bool has_fix_quality{false};
    int fix_quality{0};
    bool has_geo_valid{false};
    bool geo_valid{false};
    bool has_baseline{false};
    bool baseline_valid{false};
    std::string sol_status;
    std::string pos_type;
    bool has_heading_obs{false};
    bool heading_obs_valid{false};
    double heading_deg{0.0};
    std::string heading_solution;
    bool has_heading_state{false};
    int heading_state{0};
    bool has_emitter_ref{false};
    int emitter_ref{0};
    std::string session_id;
    bool has_session_state{false};
    int session_state{0};
    bool has_active_role{false};
    int active_role{0};
    bool has_surface{false};
    Vec3 surface{};
    bool has_attitude{false};
    double roll_deg{0.0};
    double pitch_deg{0.0};
    double yaw_deg{0.0};
    double length_m{0.0};
    bool has_lever_arm{false};
    double lever_x{0.0};
    double lever_y{0.0};
    double lever_z{0.0};
    std::int64_t seen_ms{0};
    std::int64_t born_ms{0};
    std::int64_t state_ms{0};
    std::int64_t info_ms{0};
    bool state_stale{false};
    bool info_stale{false};
    bool sync_required{false};
    std::string sync_token;
};

enum class XboxKind {
    Ignore,
    Measurement,
    CommandResult,
    State,
    Info,
    Bad,
};

struct XboxInbound {
    XboxKind kind{XboxKind::Ignore};
    std::string group;
    XboxDevice device;
    std::string node_id;
    std::string sn;
    std::string command;
    std::string cmd_id;
    std::string boot_id;
    int result{0};
    std::string reason;
    bool sync_required{false};
    std::string sync_token;
    bool has_session_state{false};
    int session_state{0};
    bool has_active_role{false};
    int active_role{0};
    bool has_heading_state{false};
    int heading_state{0};
};

// 解析 incoming/data/xbox/{SN} 上的 {time, group, data}。未知 group 记为 Ignore。
bool read_xbox(const std::string& topic, const std::string& payload, XboxInbound& inbound, std::string& error);

class MqttSubscriber {
public:
    MqttSubscriber() = default;
    ~MqttSubscriber();

    MqttSubscriber(const MqttSubscriber&) = delete;
    MqttSubscriber& operator=(const MqttSubscriber&) = delete;

    bool connect(const std::string& host, int port, const std::string& client_id, std::string& error);
    bool subscribe(const std::string& topic, int qos, std::string& error);
    // QoS 0，不保留。
    bool publish(const std::string& topic, const std::string& payload, std::string& error);
    // QoS 1，不保留。等到 PUBACK。等待期间收到的 PUBLISH 先留下，由 read_publish 取出。
    bool publish_qos1(const std::string& topic, const std::string& payload, std::string& error);
    bool pending() const { return !held_.empty(); }
    // 收到断开或协议错误时返回 false。QoS 1 的 PUBLISH 会回 PUBACK。
    bool read_publish(std::string& topic, std::string& payload, std::string& error);
    // timeout_ms 内没有入站数据时 ready 为 false，连接仍保持。
    bool wait_readable(int timeout_ms, bool& ready, std::string& error);

private:
    struct Held {
        std::string topic;
        std::string payload;
    };

    int fd_{-1};
    int packet_id_{1};
    std::deque<Held> held_;

    bool send_all(const unsigned char* data, std::size_t size, std::string& error);
    bool read_packet(unsigned char& header, std::string& body, std::string& error);
    bool send_puback(int packet_id, std::string& error);
    bool take_publish(unsigned char header, const std::string& body, std::string& topic, std::string& payload,
                      std::string& error);
};

}  // namespace sbl
