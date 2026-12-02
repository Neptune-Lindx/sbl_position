#pragma once

#include "sbl/rod.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace sbl {

// 本机页面用的最新状态。定位线程写入，网页线程读出 JSON。
class WebView {
public:
    struct Station {
        int base_id{0};
        std::string receiver_id;
        bool confirmed{false};
    };

    struct Base {
        std::string receiver_id;
        std::string name;
        int base_id{0};
        bool has_base_id{false};
        bool confirmed{false};
        Vec3 position{};
        bool has_position{false};
        double range{0.0};
        bool has_range{false};
        struct LinkDt {
            std::string transmitter_id;
            int dt_us{0};
        };
        std::vector<LinkDt> dts;
        bool used{false};
    };

    struct Evaluate {
        bool has{false};
        int seq{0};
        std::string transmitter_id;
        bool has_height{false};
        double height{0.0};
        bool has_sound_speed{false};
        double sound_speed_mps{0.0};
        std::string detail;
        std::int64_t ms{0};
    };

    struct RodState {
        bool has{false};
        int seq{0};
        bool published{false};
        std::string detail;
        std::int64_t ms{0};
        std::vector<RodReading> items;
    };

    struct Fix {
        bool has{false};
        int seq{0};
        std::string transmitter_id;
        std::string algorithm;
        std::string status;
        std::string message;
        int solutions{0};
        int base_ids[4]{0, 0, 0, 0};
        bool has_height{false};
        double height{0.0};
        bool has_point{false};
        Vec3 point{};
        bool has_combinations{false};
        int combinations{0};
        int succeeded{0};
        bool has_max_error{false};
        double max_error_x{0.0};
        double max_error_y{0.0};
        bool has_max_error_z{false};
        double max_error_z{0.0};
        bool has_sigma{false};
        double sigma_x{0.0};
        double sigma_y{0.0};
        bool has_sigma_z{false};
        double sigma_z{0.0};
        std::string detail;
        std::int64_t ms{0};
    };

    struct State {
        bool mqtt_connected{false};
        std::string mqtt_host{"127.0.0.1"};
        int mqtt_port{1883};
        std::string mqtt_detail{"正在连接"};
        std::string mode;
        bool positioning{true};
        Evaluate evaluate;
        std::vector<Base> bases;
        std::vector<Station> stations;
        RodState rod;
        Fix fix;
        std::string ack;
        std::int64_t ack_ms{0};
        std::vector<std::string> assigns;
        std::int64_t assign_ms{0};
        std::vector<int> sound_speed_queue;
        int sound_speed_next{0};
        int sound_speed_calibrate_seq{0};
        std::string sound_speed_step;
        std::string sound_speed_transmitter_id;
        std::string sound_speed_receiver_id;
        std::string sound_speed_calibrate_detail;
        std::int64_t sound_speed_calibrate_ms{0};
        int sound_speed_samples{0};
        bool has_calibrated_speed{false};
        double calibrated_speed_mps{0.0};
        int record_clicks{0};
        bool recording{false};
        std::string record_dir;
        std::string record_detail;
    };

    bool start(std::string& error);
    void edit(const std::function<void(State&)>& change);
    void request_sound_speed_calibration();
    void request_record_toggle();
    int take_record_clicks();
    void note_record(bool active, const std::string& dir, const std::string& detail);
    std::vector<int> take_sound_speed_calibrations();
    void restore_sound_speed_calibrations(const std::vector<int>& seqs);
    void note_sound_speed_calibration(int seq, const std::string& step, const std::string& detail);
    void note_sound_speed_pair(int seq, const std::string& transmitter_id, const std::string& receiver_id,
                               const std::string& detail);
    void note_sound_speed_progress(int samples, const std::string& detail);
    void note_sound_speed_done(int seq, double speed_mps, int samples, const std::string& detail);
    std::string page_state_json() const;
    static std::int64_t now_ms();
    static void read_position(State& state, const std::string& payload);

private:
    void serve();
    std::string state_json() const;

    State state_;
    mutable std::mutex mutex_;
};

}  // namespace sbl
