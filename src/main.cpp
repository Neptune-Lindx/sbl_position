#include "sbl/base_id.hpp"
#include "sbl/calibration_timing.hpp"
#include "sbl/log_monitor.hpp"
#include "sbl/mqtt_source.hpp"
#include "sbl/node_id.hpp"
#include "sbl/recorder.hpp"
#include "sbl/request.hpp"
#include "sbl/rod.hpp"
#include "sbl/uncertainty.hpp"
#include "sbl/web_view.hpp"

#include <json/json.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <thread>
#include <vector>

namespace {

Json::Value point_json(const sbl::Vec3& point) {
    Json::Value value(Json::arrayValue);
    value.append(point.x);
    value.append(point.y);
    value.append(point.z);
    return value;
}

std::string compact_json(const Json::Value& root) {
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    builder["precision"] = 6;
    builder["precisionType"] = "decimal";
    return Json::writeString(builder, root);
}

std::string xbox_command(const std::string& command, const std::string& cmd_id, const std::string& target,
                         const std::string& session_id, std::int64_t command_seq, const Json::Value& params) {
    Json::Value root;
    root["time"] = 0;
    root["group"] = "xBoxRtkCommand";
    Json::Value data;
    data["ver"] = 1;
    data["cmdId"] = cmd_id;
    data["target"] = target;
    data["sessionId"] = session_id;
    if (command_seq > 0) {
        data["commandSeq"] = static_cast<Json::Int64>(command_seq);
    }
    data["expiresAt"] = 0;
    data["command"] = command;
    data["params"] = params.isObject() ? params : Json::Value(Json::objectValue);
    root["data"] = data;
    return compact_json(root);
}

void sync_rod(std::vector<sbl::RodReading>& rods, const sbl::XboxDevice& device) {
    rods.erase(std::remove_if(rods.begin(), rods.end(),
                              [&](const sbl::RodReading& rod) { return rod.id == device.node_id; }),
               rods.end());
    const double lever_norm2 =
        device.lever_x * device.lever_x + device.lever_y * device.lever_y + device.lever_z * device.lever_z;
    const bool lever = device.has_lever_arm && std::isfinite(lever_norm2) && lever_norm2 > 0.0;
    if (!device.has_surface || !device.has_attitude ||
        (!(device.length_m > 0.0 && std::isfinite(device.length_m)) && !lever)) {
        return;
    }
    sbl::RodReading rod;
    rod.id = device.node_id;
    rod.length_m = device.length_m;
    rod.has_lever_arm = device.has_lever_arm;
    rod.lever_x = device.lever_x;
    rod.lever_y = device.lever_y;
    rod.lever_z = device.lever_z;
    rod.surface = device.surface;
    rod.pitch_deg = device.pitch_deg;
    rod.roll_deg = device.roll_deg;
    rod.yaw_deg = device.yaw_deg;
    rod.has_surface = true;
    rod.has_solved = true;
    if (device.has_tof && device.tof_us > 0) {
        rod.has_dt = true;
        rod.dt_us = device.tof_us;
    }
    rods.push_back(std::move(rod));
}

std::string solve_and_report(const sbl::SolveRequest& request, const sbl::EvaluateFix& fix) {
    const sbl::PositionResult result = sbl::solve_request(request);
    std::cout << "algorithm: " << sbl::algorithm_name(request.stations) << '\n'
              << "status: " << sbl::status_name(result.status) << '\n'
              << "message: " << result.message << '\n'
              << "solutions: " << result.solution_count << '\n';
    std::cout.setf(std::ios::fixed);
    std::cout.precision(6);

    Json::Value base_ids(Json::arrayValue);
    std::cout << "base_ids:";
    for (int id : fix.bases.id) {
        base_ids.append(id);
        std::cout << ' ' << id;
    }
    std::cout << '\n';

    Json::Value message;
    message["schema"] = "sbl.position.v1";
    message["seq"] = fix.seq;
    message["transmitter_id"] = fix.transmitter_id;
    message["base_ids"] = base_ids;
    message["algorithm"] = sbl::algorithm_name(request.stations);
    message["status"] = sbl::status_name(result.status);
    message["message"] = result.message;
    message["solutions"] = result.solution_count;

    double height = fix.height;
    bool has_height = request.stations == sbl::StationCount::Two && fix.has_height;
    if (result.solution_count >= 1) {
        const sbl::Vec3& point = result.solutions[0];
        std::cout << "position: " << point.x << ' ' << point.y << ' ' << point.z << '\n';
        message["position"] = point_json(point);
        if (request.stations == sbl::StationCount::Three) {
            height = point.z;
            has_height = true;
            std::cout << "height: " << point.z << '\n';
        }
    }
    if (has_height) {
        message["height"] = height;
    }
    if (!(result.status == sbl::Status::Ok && result.solution_count >= 1)) {
        return compact_json(message);
    }

    const sbl::Uncertainty uncertainty = sbl::estimate_uncertainty(request);
    std::cout << "combinations: " << uncertainty.combination_count
              << " succeeded: " << uncertainty.success_count << '\n';
    message["combinations"] = uncertainty.combination_count;
    message["succeeded"] = uncertainty.success_count;
    if (uncertainty.success_count < 1) {
        std::cout << "uncertainty: unavailable\n";
        return compact_json(message);
    }
    const double max_error_x = std::abs(uncertainty.x_max - uncertainty.x_min);
    const double max_error_y = std::abs(uncertainty.y_max - uncertainty.y_min);
    std::cout << "max_error_x: " << max_error_x << '\n'
              << "max_error_y: " << max_error_y << '\n';
    message["max_error_x"] = max_error_x;
    message["max_error_y"] = max_error_y;
    if (uncertainty.has_z) {
        const double max_error_z = std::abs(uncertainty.z_max - uncertainty.z_min);
        std::cout << "max_error_z: " << max_error_z << '\n';
        message["max_error_z"] = max_error_z;
    }
    if (!uncertainty.sigma_ok) {
        std::cout << "sigma: unavailable\n";
        return compact_json(message);
    }
    std::cout << "sigma_x: " << uncertainty.sigma_x << '\n'
              << "sigma_y: " << uncertainty.sigma_y << '\n';
    message["sigma_x"] = uncertainty.sigma_x;
    message["sigma_y"] = uncertainty.sigma_y;
    if (uncertainty.has_z) {
        std::cout << "sigma_z: " << uncertainty.sigma_z << '\n';
        message["sigma_z"] = uncertainty.sigma_z;
    }
    return compact_json(message);
}

void presence_flags(const sbl::XboxDevice& device, std::int64_t now, bool& state_stale, bool& info_stale) {
    state_stale = device.state_ms > 0 ? now - device.state_ms > 2000
                                      : device.born_ms > 0 && now - device.born_ms > 2000;
    info_stale = device.info_ms > 0 ? now - device.info_ms > 30000
                                    : device.born_ms > 0 && now - device.born_ms > 30000;
}

const sbl::RodReading* find_rod(const std::vector<sbl::RodReading>& rods, const std::string& id) {
    for (const sbl::RodReading& rod : rods) {
        if (rod.id == id) {
            return &rod;
        }
    }
    return nullptr;
}

void fill_wire(sbl::WebView::Wire& wire, const sbl::XboxDevice& device) {
    wire.sn = device.sn;
    wire.has_state = device.state_ms > 0;
    wire.has_session = device.has_session_state;
    wire.session_state = device.session_state;
    wire.has_role = device.has_active_role;
    wire.active_role = device.active_role;
    wire.sync_required = device.sync_required;
    wire.sync_token = device.sync_token;
    wire.has_measurement = device.has_measurement;
    wire.has_measurement_valid = device.has_measurement_valid;
    wire.measurement_valid = device.measurement_valid;
    wire.measurement_reason = device.measurement_reason;
    wire.has_time_valid = device.has_time_valid;
    wire.time_valid = device.time_valid;
    wire.has_surface_valid = device.has_surface_flag;
    wire.surface_valid = device.surface_valid;
    wire.has_attitude_valid = device.has_attitude_flag;
    wire.attitude_valid = device.attitude_valid;
    wire.has_depth = device.has_depth_report;
    wire.depth_m = device.depth_report_m;
    wire.has_depth_status = device.has_depth_status;
    wire.depth_status = device.depth_status;
    wire.has_emitter_ref = device.has_emitter_ref;
    wire.emitter_ref = device.emitter_ref;
    wire.session_id = device.session_id;
    wire.has_known_height = device.has_known_height;
    wire.height_m = device.height_m;
    wire.has_yaw = device.has_attitude;
    wire.yaw_deg = device.yaw_deg;
    wire.has_yaw_aiding = device.has_yaw_aiding;
    wire.yaw_aiding_state = device.yaw_aiding_state;
    wire.has_fix_quality = device.has_fix_quality;
    wire.fix_quality = device.fix_quality;
    wire.has_geo_valid = device.has_geo_valid;
    wire.geo_valid = device.geo_valid;
    wire.has_baseline = device.has_baseline;
    wire.baseline_valid = device.baseline_valid;
    wire.sol_status = device.sol_status;
    wire.pos_type = device.pos_type;
    wire.has_heading_obs = device.has_heading_obs;
    wire.heading_obs_valid = device.heading_obs_valid;
    wire.heading_deg = device.heading_deg;
    wire.heading_solution = device.heading_solution;
    wire.has_heading_state = device.has_heading_state;
    wire.heading_state = device.heading_state;
}

void fill_bases(sbl::WebView::State& state, const std::vector<sbl::LayoutReceiver>& receivers,
                const sbl::UsedBaseIds* used, const sbl::BaseRegistry& registry) {
    state.bases.clear();
    for (const sbl::LayoutReceiver& receiver : receivers) {
        sbl::WebView::Base base;
        base.receiver_id = receiver.receiver_id;
        base.name = receiver.name;
        base.base_id = receiver.base_id;
        base.has_base_id = receiver.has_base_id;
        base.position = receiver.position;
        base.has_position = receiver.has_position;
        base.range = receiver.range;
        base.has_range = receiver.has_range;
        base.state_stale = receiver.state_stale;
        base.info_stale = receiver.info_stale;
        base.dts.clear();
        for (const sbl::LayoutReceiver::LinkDt& link : receiver.dts) {
            base.dts.push_back({link.transmitter_id, link.dt_us});
        }
        if (receiver.has_base_id) {
            std::string who;
            base.confirmed = registry.confirmed(receiver.base_id, who) && who == receiver.receiver_id;
            if (used != nullptr) {
                for (int id : used->id) {
                    if (id != 0 && id == receiver.base_id) {
                        base.used = true;
                    }
                }
            }
        }
        state.bases.push_back(base);
    }
}

void fill_stations(sbl::WebView::State& state, const sbl::BaseRegistry& registry) {
    state.stations.clear();
    for (const sbl::ListedStation& station : registry.listed_stations()) {
        state.stations.push_back({station.base_id, station.receiver_id, station.confirmed});
    }
}

void apply_rod_positions(std::vector<sbl::LayoutReceiver>& receivers, const std::vector<sbl::RodReading>& rods) {
    for (sbl::LayoutReceiver& receiver : receivers) {
        const sbl::RodReading* rod = find_rod(rods, receiver.receiver_id);
        if (rod == nullptr || !rod->has_surface || !rod->has_solved) {
            continue;
        }
        receiver.position = sbl::underwater_from_surface(*rod);
        receiver.has_position = true;
    }
}

}  // namespace

int main(int argc, char** argv) {
    sbl::monitor_stdio();
    const char* path = argc >= 2 ? argv[1] : "config/triangulation.conf";
    sbl::SolveRequest request;
    std::string error;
    if (!sbl::load_request(path, request, error)) {
        std::cerr << error << '\n';
        return 2;
    }

    const char* host = std::getenv("MQTT_HOST");
    const char* port_text = std::getenv("MQTT_PORT");
    if (host == nullptr || host[0] == '\0') {
        host = "127.0.0.1";
    }
    int port = 1883;
    if (port_text != nullptr && port_text[0] != '\0') {
        port = std::atoi(port_text);
    }
    sbl::BaseRegistry registry("config/base_ids.conf");
    if (!registry.load(error)) {
        std::cerr << error << '\n';
        return 2;
    }
    sbl::WebView web;
    if (!web.start(error)) {
        std::cerr << error << '\n';
        return 2;
    }
    web.edit([&](sbl::WebView::State& state) {
        state.mqtt_host = host;
        state.mqtt_port = port;
        state.mode = sbl::algorithm_name(request.stations);
        state.positioning = true;
        state.mqtt_detail = "正在连接";
        fill_stations(state, registry);
    });
    std::cout << "positioning: 定位模式\n";
    sbl::Recorder recorder;
    const auto apply_record = [&]() {
        const int clicks = web.take_record_clicks();
        for (int i = 0; i < clicks; ++i) {
            if (recorder.active()) {
                const std::string dir = recorder.session();
                recorder.stop();
                web.note_record(false, dir, "已停止");
                std::cout << "record: 停止 " << dir << '\n';
                continue;
            }
            std::string record_error;
            if (!recorder.start(record_error)) {
                web.note_record(false, "", record_error);
                std::cerr << "record: " << record_error << '\n';
                continue;
            }
            web.note_record(true, recorder.session(), "采集中");
            std::cout << "record: 开始 " << recorder.session() << '\n';
        }
    };
    sbl::MqttSubscriber subscriber;
    const auto connect_mqtt = [&]() {
        web.edit([&](sbl::WebView::State& state) {
            state.mqtt_connected = false;
            state.mqtt_detail = error.empty() ? "正在连接" : error;
        });
        while (!subscriber.connect(host, port, "sbl-position", error) ||
               !subscriber.subscribe("incoming/data/xbox/+", 1, error)) {
            std::cerr << error << "，2 秒后重试\n";
            web.edit([&](sbl::WebView::State& state) {
                state.mqtt_connected = false;
                state.mqtt_detail = error;
            });
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
        web.edit([&](sbl::WebView::State& state) {
            state.mqtt_connected = true;
            state.mqtt_detail.clear();
        });
        std::cout << "mqtt: " << host << ':' << port
                  << " subscribe incoming/data/xbox/+"
                  << " publish sbl/position sbl/rod/position incoming/command/xbox\n";
    };
    connect_mqtt();
    std::vector<sbl::RodReading> latest_rods;
    enum class CalWait { None, Step1, Step2, Sample, Step3 };
    struct CalDirection {
        std::string transmitter_id;
        std::string receiver_id;
    };
    struct PendingStep2 {
        bool has{false};
        bool fresh{false};
        int seq{0};
        std::string transmitter_id;
        std::string receiver_id;
    };
    PendingStep2 pending_step2;
    int step1_seq = 0;
    struct SpeedSample {
        double speed{0.0};
    };
    std::vector<SpeedSample> speed_samples;
    using CalClock = sbl::CalibrationTiming::Clock;
    sbl::CalibrationTiming timing;
    int direction_samples = 0;
    bool await_speed = false;
    bool sample_open = false;
    std::int64_t sample_not_before_ms = 0;
    std::string cal_transmitter_id;
    std::string cal_receiver_id;
    std::string session_id;
    std::int64_t command_seq = 0;
    std::vector<CalDirection> cal_plan;
    std::size_t cal_plan_index = 0;
    std::vector<std::string> cal_rods;
    std::vector<std::string> cal_participants;
    std::map<std::string, int> cal_refs;
    std::map<std::string, int> cal_acks;
    std::string active_cmd_id;
    std::int64_t active_command_seq = 0;
    int cal_retries = 0;
    std::int64_t cal_sent_ms = 0;
    bool cal_failed = false;
    bool cal_gave_up = false;
    CalWait cal_wait = CalWait::None;
    std::string sync_cmd_id;
    std::string sync_node;
    bool await_sync = false;
    struct PendingStep3 {
        bool has{false};
        bool fresh{false};
        bool await_result{false};
        int seq{0};
        double speed{0.0};
        int samples{0};
        std::string cmd_id;
        Json::Value roles{Json::arrayValue};
    };
    PendingStep3 pending_step3;
    bool positioning = true;
    {
        std::ifstream input("config/cal_session.conf");
        std::string key;
        std::string value;
        while (input >> key >> value) {
            if (key == "command_seq") {
                command_seq = std::strtoll(value.c_str(), nullptr, 10);
            } else if (key == "session_id") {
                session_id = value;
            }
        }
    }
    // 避免重启后的第一轮复用设备已经缓存的 cal-1 命令。
    if (session_id.rfind("cal-", 0) == 0) {
        web.edit([&](sbl::WebView::State& state) {
            state.sound_speed_next = std::max(state.sound_speed_next, std::atoi(session_id.c_str() + 4));
        });
    }
    const auto persist_session = [&]() {
        std::ifstream existing("config/cal_session.conf");
        std::string previous;
        std::getline(existing, previous, '\0');
        if (!previous.empty()) {
            std::ofstream backup("config/cal_session.conf.bak");
            backup << previous;
        }
        std::ofstream output("config/cal_session.conf");
        output << "command_seq " << command_seq << '\n';
        if (!session_id.empty()) {
            output << "session_id " << session_id << '\n';
        }
    };
    const auto allocate_command_seq = [&]() {
        ++command_seq;
        persist_session();
        return command_seq;
    };
    const auto ref_for = [&](const std::string& id) {
        const auto found = cal_refs.find(id);
        if (found != cal_refs.end()) {
            return found->second;
        }
        int next = 1;
        for (const auto& item : cal_refs) {
            next = std::max(next, item.second + 1);
        }
        cal_refs.emplace(id, next);
        return next;
    };
    const auto acks_complete = [&]() {
        if (cal_participants.empty() || cal_failed) {
            return false;
        }
        for (const std::string& id : cal_participants) {
            const auto found = cal_acks.find(id);
            if (found == cal_acks.end() || found->second != 0) {
                return false;
            }
        }
        return true;
    };
    const auto acks_missing = [&]() {
        for (const std::string& id : cal_participants) {
            if (cal_acks.find(id) == cal_acks.end()) {
                return true;
            }
        }
        return false;
    };
    std::map<std::string, sbl::XboxDevice> devices;
    struct BaseAssignment {
        int base_id;
        std::string cmd_id;
        int sends{0};
        std::int64_t last_send_ms{0};
        bool answered{false};
    };
    std::map<std::string, BaseAssignment> assignments;
    std::map<std::string, std::string> boot_ids;
    const auto run_id = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    unsigned long assignment_seq = 0;
    bool await_position_tx = false;
    bool step1_repost = false;
    const auto queue_step3 = [&]() {
        std::string tx_id;
        for (const auto& item : devices) {
            if (!item.second.robot) {
                continue;
            }
            if (tx_id.empty() || item.second.has_height) {
                tx_id = item.first;
            }
        }
        if (tx_id.empty()) {
            await_position_tx = true;
            web.edit([&](sbl::WebView::State& state) {
                state.sound_speed_calibrate_detail = "等待定位发射端";
                state.sound_speed_calibrate_ms = sbl::WebView::now_ms();
            });
            return;
        }
        await_position_tx = false;
        double sum = 0.0;
        for (const SpeedSample& sample : speed_samples) {
            sum += sample.speed;
        }
        const double mean = sum / static_cast<double>(speed_samples.size());
        Json::Value roles(Json::arrayValue);
        const auto add_role = [&](const std::string& id, const char* role) {
            Json::Value row;
            const int self = ref_for(id);
            row["nodeId"] = id;
            row["role"] = role;
            row["selfRef"] = self;
            row["emitterRef"] = std::string(role) == "TX" ? self : ref_for(tx_id);
            roles.append(row);
        };
        cal_participants.clear();
        add_role(tx_id, "TX");
        cal_participants.push_back(tx_id);
        for (const std::string& id : cal_rods) {
            add_role(id, "RX");
            cal_participants.push_back(id);
        }
        pending_step3 = {};
        pending_step3.has = true;
        pending_step3.fresh = true;
        pending_step3.seq = step1_seq;
        pending_step3.speed = mean;
        pending_step3.samples = static_cast<int>(speed_samples.size());
        pending_step3.roles = roles;
        std::cout.setf(std::ios::fixed);
        std::cout.precision(6);
        std::cout << "sound-speed: step3 mean " << mean << " samples " << speed_samples.size()
                  << " directions " << cal_plan.size() << '\n';
    };
    const auto publish_step3 = [&]() {
        if (!pending_step3.has || await_sync) {
            return;
        }
        if (pending_step3.fresh) {
            active_command_seq = allocate_command_seq();
            active_cmd_id = "cal-" + std::to_string(pending_step3.seq) + "-step3";
            cal_acks.clear();
            cal_failed = false;
            cal_gave_up = false;
            cal_retries = 0;
            pending_step3.fresh = false;
        }
        Json::Value params;
        params["soundSpeedMmS"] = static_cast<Json::Int64>(std::llround(pending_step3.speed * 1000.0));
        params["roles"] = pending_step3.roles;
        const std::string body = xbox_command("CAL_STEP3", active_cmd_id, "*", session_id, active_command_seq, params);
        if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
            web.note_sound_speed_done(pending_step3.seq, pending_step3.speed, pending_step3.samples, "待重发");
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        pending_step3.has = false;
        pending_step3.await_result = true;
        pending_step3.cmd_id = active_cmd_id;
        cal_wait = CalWait::Step3;
        cal_sent_ms = sbl::WebView::now_ms();
        web.edit([&](sbl::WebView::State& state) {
            state.positioning = false;
            state.sound_speed_step = "step3";
            state.sound_speed_calibrate_seq = pending_step3.seq;
            state.sound_speed_samples = pending_step3.samples;
            state.sound_speed_calibrate_detail = "已发送，等待全部应答";
            state.sound_speed_calibrate_ms = sbl::WebView::now_ms();
        });
        std::cout.setf(std::ios::fixed);
        std::cout.precision(6);
        std::cout << "published: incoming/command/xbox/all CAL_STEP3 seq " << pending_step3.seq
                  << " command_seq " << active_command_seq << " sound_speed_mps " << pending_step3.speed << '\n';
    };
    const auto direction_label = [&]() {
        return "方向 " + std::to_string(cal_plan_index + 1) + "/" + std::to_string(cal_plan.size());
    };
    const auto publish_step2 = [&]() {
        if (!pending_step2.has || await_sync || cal_plan_index >= cal_plan.size()) {
            return;
        }
        const CalDirection& dir = cal_plan[cal_plan_index];
        pending_step2.transmitter_id = dir.transmitter_id;
        pending_step2.receiver_id = dir.receiver_id;
        if (pending_step2.fresh) {
            timing.begin_direction(CalClock::now(), cal_plan.size() - cal_plan_index);
            active_command_seq = allocate_command_seq();
            active_cmd_id = "cal-" + std::to_string(pending_step2.seq) + "-step2-" + std::to_string(cal_plan_index + 1);
            cal_acks.clear();
            cal_failed = false;
            cal_gave_up = false;
            cal_retries = 0;
            pending_step2.fresh = false;
        }
        Json::Value params;
        params["transmitterId"] = dir.transmitter_id;
        params["transmitterRef"] = ref_for(dir.transmitter_id);
        params["receiverId"] = dir.receiver_id;
        params["receiverRef"] = ref_for(dir.receiver_id);
        const std::string body = xbox_command("CAL_STEP2", active_cmd_id, "*", session_id, active_command_seq, params);
        if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
            web.note_sound_speed_pair(pending_step2.seq, dir.transmitter_id, dir.receiver_id, "待重发");
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        pending_step2.has = false;
        cal_wait = CalWait::Step2;
        cal_sent_ms = sbl::WebView::now_ms();
        sample_open = false;
        await_speed = false;
        cal_transmitter_id = dir.transmitter_id;
        cal_receiver_id = dir.receiver_id;
        web.note_sound_speed_pair(pending_step2.seq, dir.transmitter_id, dir.receiver_id, direction_label() + " 等待应答");
        std::cout << "published: incoming/command/xbox/all CAL_STEP2 seq " << pending_step2.seq << " command_seq "
                  << active_command_seq << " transmitter " << dir.transmitter_id << " ref " << ref_for(dir.transmitter_id)
                  << " receiver " << dir.receiver_id << " ref " << ref_for(dir.receiver_id) << '\n';
    };
    const auto close_speed_window = [&]() {
        if (!await_speed || !sample_open || !timing.direction_done(CalClock::now(), direction_samples)) {
            return;
        }
        await_speed = false;
        sample_open = false;
        if (cal_plan_index + 1 < cal_plan.size()) {
            ++cal_plan_index;
            direction_samples = 0;
            pending_step2.has = true;
            pending_step2.fresh = true;
            pending_step2.seq = step1_seq;
            std::cout << "sound-speed: next direction " << (cal_plan_index + 1) << "/" << cal_plan.size() << '\n';
            return;
        }
        queue_step3();
    };
    const auto publish_calibrations = [&]() {
        const std::vector<int> seqs = web.take_sound_speed_calibrations();
        if (seqs.empty() || await_sync) {
            if (!seqs.empty()) {
                web.restore_sound_speed_calibrations(seqs);
            }
            return;
        }
        bool need_sync = false;
        for (const auto& item : devices) {
            if (item.second.sync_required && !item.second.sync_token.empty()) {
                need_sync = true;
            }
        }
        std::vector<int> left;
        for (std::size_t i = 0; i < seqs.size(); ++i) {
            session_id = "cal-" + std::to_string(seqs[i]);
            if (need_sync) {
                persist_session();
                left.insert(left.end(), seqs.begin() + static_cast<std::ptrdiff_t>(i), seqs.end());
                break;
            }
            persist_session();
            active_command_seq = allocate_command_seq();
            active_cmd_id = "cal-" + std::to_string(seqs[i]) + "-step1";
            const std::string body =
                xbox_command("CAL_STEP1", active_cmd_id, "*", session_id, active_command_seq, Json::Value(Json::objectValue));
            if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
                left.insert(left.end(), seqs.begin() + static_cast<std::ptrdiff_t>(i), seqs.end());
                break;
            }
            web.note_sound_speed_calibration(seqs[i], "step1", "已发送，等待连杆");
            std::cout << "published: incoming/command/xbox/all CAL_STEP1 seq " << seqs[i] << " command_seq "
                      << active_command_seq << " session " << session_id << '\n';
            positioning = false;
            web.edit([&](sbl::WebView::State& state) { state.positioning = false; });
            std::cout << "positioning: 标定\n";
            step1_seq = seqs[i];
            pending_step2 = {};
            await_speed = false;
            sample_open = false;
            speed_samples.clear();
            timing.start(CalClock::now());
            direction_samples = 0;
            cal_transmitter_id.clear();
            cal_receiver_id.clear();
            pending_step3 = {};
            cal_plan.clear();
            cal_plan_index = 0;
            cal_rods.clear();
            cal_participants.clear();
            cal_refs.clear();
            cal_acks.clear();
            cal_failed = false;
            cal_gave_up = false;
            cal_retries = 0;
            cal_sent_ms = sbl::WebView::now_ms();
            cal_wait = CalWait::Step1;
            await_position_tx = false;
            step1_repost = false;
        }
        if (!left.empty()) {
            web.restore_sound_speed_calibrations(left);
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
        }
    };
    const auto show_scene = [&](const sbl::EvaluateFix& fix, const std::vector<sbl::LayoutReceiver>& receivers,
                                const sbl::UsedBaseIds* used, bool clear_fix, const std::string& detail) {
        web.edit([&](sbl::WebView::State& state) {
            state.evaluate.has = true;
            state.evaluate.seq = fix.seq;
            state.evaluate.transmitter_id = fix.transmitter_id;
            state.evaluate.has_height = fix.has_height;
            state.evaluate.height = fix.height;
            state.evaluate.has_sound_speed = fix.has_sound_speed;
            state.evaluate.sound_speed_mps = fix.sound_speed_mps;
            state.evaluate.transmitter_state_stale = fix.transmitter_state_stale;
            state.evaluate.transmitter_info_stale = fix.transmitter_info_stale;
            state.evaluate.detail = detail;
            state.evaluate.ms = sbl::WebView::now_ms();
            state.sound_speed_session_id = session_id;
            state.sound_speed_command_seq = active_command_seq;
            fill_bases(state, receivers, used, registry);
            for (sbl::WebView::Base& base : state.bases) {
                const auto found = devices.find(base.receiver_id);
                if (found != devices.end()) {
                    fill_wire(base.wire, found->second);
                }
            }
            state.evaluate.wire = {};
            if (!fix.transmitter_id.empty()) {
                const auto found = devices.find(fix.transmitter_id);
                if (found != devices.end()) {
                    fill_wire(state.evaluate.wire, found->second);
                }
            }
            fill_stations(state, registry);
            if (clear_fix) {
                state.fix = {};
                state.fix.has = true;
                state.fix.seq = fix.seq;
                state.fix.detail = detail;
                state.fix.ms = state.evaluate.ms;
            }
        });
    };

    int epoch_seq = 0;
    bool epoch_dirty = false;
    bool receiver_tof_updated = false;
    const auto remember_device = [&](sbl::XboxDevice device) {
        const std::int64_t now = sbl::WebView::now_ms();
        device.seen_ms = now;
        sbl::XboxDevice& slot = devices[device.node_id];
        const std::int64_t born = slot.born_ms != 0 ? slot.born_ms : now;
        const std::int64_t state_ms = slot.state_ms;
        const std::int64_t info_ms = slot.info_ms;
        const bool state_stale = slot.state_stale;
        const bool info_stale = slot.info_stale;
        const bool sync_required = slot.sync_required;
        const std::string sync_token = slot.sync_token;
        const bool has_session_state = slot.has_session_state;
        const int session_state = slot.session_state;
        const bool has_active_role = slot.has_active_role;
        const int active_role = slot.active_role;
        const bool has_heading_state = slot.has_heading_state;
        const int heading_state = slot.heading_state;
        const std::string previous_sn = slot.sn;
        if (!slot.node_id.empty() && slot.time_ms == device.time_ms && device.time_ms != 0) {
            const bool keep_range = slot.has_range && !device.has_range;
            const double range_m = slot.range_m;
            const int record_id = std::max(slot.record_id, device.record_id);
            slot = device;
            slot.record_id = record_id;
            if (keep_range) {
                slot.has_range = true;
                slot.range_m = range_m;
            }
        } else {
            slot = std::move(device);
        }
        slot.born_ms = born;
        slot.state_ms = state_ms;
        slot.info_ms = info_ms;
        slot.state_stale = state_stale;
        slot.info_stale = info_stale;
        slot.sync_required = sync_required;
        slot.sync_token = sync_token;
        slot.has_session_state = has_session_state;
        slot.session_state = session_state;
        slot.has_active_role = has_active_role;
        slot.active_role = active_role;
        slot.has_heading_state = has_heading_state;
        slot.heading_state = heading_state;
        if (slot.sn.empty()) {
            slot.sn = previous_sn;
        }
        slot.seen_ms = now;
        sync_rod(latest_rods, slot);
        if (sample_open && slot.node_id == cal_receiver_id && slot.has_tof && slot.tof_us > 0) {
            const std::int64_t stamp = slot.time_ms > 0 ? slot.time_ms : now;
            if (sample_not_before_ms == 0) {
                sample_not_before_ms = (stamp / 1000 + 1) * 1000;
            } else if (stamp >= sample_not_before_ms) {
                receiver_tof_updated = true;
            }
        }
        epoch_dirty = true;
    };
    const auto note_presence = [&](const std::string& id, bool state) {
        if (id.empty()) {
            return;
        }
        const std::int64_t now = sbl::WebView::now_ms();
        sbl::XboxDevice& slot = devices[id];
        if (slot.node_id.empty()) {
            slot.node_id = id;
            slot.sn = id;
            slot.robot = sbl::node_is_robot(id);
        }
        if (slot.born_ms == 0) {
            slot.born_ms = now;
        }
        if (state) {
            slot.state_ms = now;
        } else {
            slot.info_ms = now;
        }
        epoch_dirty = true;
    };
    const auto presence_due = [&]() {
        const std::int64_t now = sbl::WebView::now_ms();
        for (const auto& item : devices) {
            bool state_stale = false;
            bool info_stale = false;
            presence_flags(item.second, now, state_stale, info_stale);
            if (state_stale != item.second.state_stale || info_stale != item.second.info_stale) {
                return true;
            }
        }
        return false;
    };
    const auto mark_cal = [&](const std::string& detail) {
        web.edit([&](sbl::WebView::State& state) {
            state.positioning = false;
            state.sound_speed_calibrate_detail = detail;
            state.sound_speed_calibrate_ms = sbl::WebView::now_ms();
        });
    };
    const auto topic_sn = [&](const sbl::XboxDevice& device) {
        if (!device.sn.empty() && device.sn != device.node_id) {
            return device.sn;
        }
        return std::string("xbox-") + device.node_id;
    };
    const auto advance_on_acks = [&]() {
        if (cal_failed || cal_gave_up || !acks_complete()) {
            return;
        }
        if (cal_wait == CalWait::Step1) {
            if (cal_plan.empty()) {
                return;
            }
            cal_plan_index = 0;
            direction_samples = 0;
            pending_step2.has = true;
            pending_step2.fresh = true;
            pending_step2.seq = step1_seq;
            cal_wait = CalWait::None;
            std::cout << "sound-speed: directions " << cal_plan.size() << '\n';
        } else if (cal_wait == CalWait::Step2) {
            sample_not_before_ms = 0;
            sample_open = true;
            await_speed = true;
            direction_samples = 0;
            cal_wait = CalWait::Sample;
            mark_cal(direction_label() + " 等待样本");
            std::cout << "sound-speed: 下一整秒开始采样\n";
        } else if (cal_wait == CalWait::Step3) {
            pending_step3.await_result = false;
            cal_wait = CalWait::None;
            positioning = true;
            web.note_sound_speed_done(pending_step3.seq, pending_step3.speed, pending_step3.samples, "标定完成");
            web.edit([&](sbl::WebView::State& state) { state.positioning = true; });
            std::cout << "positioning: 定位模式\n";
        }
    };
    const auto publish_sync = [&](const sbl::XboxDevice& device, bool fresh) {
        if (session_id.empty() || device.sync_token.empty()) {
            return;
        }
        if (fresh) {
            sync_node = device.node_id;
            sync_cmd_id = "sync-" + device.node_id + "-" + device.sync_token;
            cal_retries = 0;
            cal_gave_up = false;
        }
        Json::Value params;
        params["syncToken"] = device.sync_token;
        params["baseCommandSeq"] = static_cast<Json::Int64>(command_seq);
        const std::string body = xbox_command("SYNC_SESSION", sync_cmd_id, device.node_id, session_id, 0, params);
        if (!subscriber.publish_qos1("incoming/command/xbox/" + topic_sn(device), body, error)) {
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        await_sync = true;
        cal_sent_ms = sbl::WebView::now_ms();
        std::cout << "published: incoming/command/xbox/" << topic_sn(device) << " SYNC_SESSION node " << device.node_id
                  << '\n';
    };
    const auto republish_step1 = [&]() {
        if (!step1_repost || await_sync) {
            return;
        }
        const std::string body =
            xbox_command("CAL_STEP1", active_cmd_id, "*", session_id, active_command_seq, Json::Value(Json::objectValue));
        if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        step1_repost = false;
        cal_sent_ms = sbl::WebView::now_ms();
        std::cout << "published: incoming/command/xbox/all CAL_STEP1 retry " << cal_retries << " command_seq "
                  << active_command_seq << '\n';
    };
    const auto service_cal = [&]() {
        const std::int64_t now = sbl::WebView::now_ms();
        if (await_sync) {
            if (now - cal_sent_ms < 3000 || cal_gave_up) {
                return;
            }
            if (cal_retries >= 2) {
                cal_gave_up = true;
                await_sync = false;
                mark_cal("同步未确认");
                return;
            }
            ++cal_retries;
            const auto found = devices.find(sync_node);
            if (found != devices.end()) {
                publish_sync(found->second, false);
            }
            return;
        }
        if (!positioning && !cal_failed && !cal_gave_up && cal_wait != CalWait::Step3 &&
            !pending_step3.has && timing.expired(CalClock::now())) {
            cal_failed = true;
            step1_repost = false;
            pending_step2.has = false;
            await_speed = sample_open = await_position_tx = false;
            cal_wait = CalWait::None;
            active_cmd_id.clear();
            const std::string reason = cal_plan.empty() ? "等待参加杆超时" :
                (direction_samples == 0 ? direction_label() + " 缺少有效样本" : "未完成全部方向或缺少定位发射端");
            mark_cal("标定超时，" + reason + "，请重新标定");
            std::cerr << "sound-speed: 标定超时，" << reason << '\n';
            return;
        }
        if (cal_gave_up || cal_failed || cal_participants.empty() || !acks_missing()) {
            return;
        }
        if (cal_wait != CalWait::Step1 && cal_wait != CalWait::Step2 && cal_wait != CalWait::Step3) {
            return;
        }
        const std::int64_t limit = cal_wait == CalWait::Step1 ? 3000 : 10000;
        if (now - cal_sent_ms < limit) {
            return;
        }
        if (cal_retries >= 2) {
            cal_gave_up = true;
            mark_cal("未确认，保持标定");
            return;
        }
        ++cal_retries;
        if (cal_wait == CalWait::Step1) {
            step1_repost = true;
        } else if (cal_wait == CalWait::Step2) {
            pending_step2.has = true;
            pending_step2.fresh = false;
        } else {
            pending_step3.has = true;
            pending_step3.fresh = false;
        }
    };
    const auto flush_epoch = [&]() {
        if (!epoch_dirty) {
            return;
        }
        epoch_dirty = false;
        const std::int64_t now = sbl::WebView::now_ms();
        for (auto& item : devices) {
            bool state_stale = false;
            bool info_stale = false;
            presence_flags(item.second, now, state_stale, info_stale);
            item.second.state_stale = state_stale;
            item.second.info_stale = info_stale;
        }
        ++epoch_seq;
        sbl::EvaluateFix fix;
        fix.seq = epoch_seq;
        std::vector<sbl::LayoutReceiver> receivers;
        for (const auto& item : devices) {
            const sbl::XboxDevice& device = item.second;
            if (device.has_sound_speed) {
                fix.has_sound_speed = true;
                fix.sound_speed_mps = device.sound_speed_mps;
            }
            if (device.robot) {
                if (fix.transmitter_id.empty() || device.has_height) {
                    fix.transmitter_id = device.node_id;
                    fix.transmitter_state_stale = device.state_stale;
                    fix.transmitter_info_stale = device.info_stale;
                }
                if (device.has_height) {
                    fix.has_height = true;
                    fix.height = device.height_m;
                }
                continue;
            }
            // 新布设的浅水站可能只有测量报文，分配站号不需要先测到斜距。
            const bool measured_rx = device.has_measurement && sbl::node_is_receiver_rod(device.node_id);
            const bool listed = measured_rx || device.has_range || device.has_base_id ||
                                (device.has_tof && device.tof_us != 0) ||
                                find_rod(latest_rods, device.node_id) != nullptr;
            if (!listed) {
                continue;
            }
            sbl::LayoutReceiver receiver;
            receiver.receiver_id = device.node_id;
            receiver.base_id = device.base_id;
            receiver.has_base_id = device.has_base_id;
            receiver.position = device.underwater;
            receiver.has_position = device.has_underwater;
            receiver.range = device.range_m;
            receiver.has_range = device.has_range;
            if (request.stations == sbl::StationCount::Three &&
                (now - device.seen_ms > 2000 || (device.has_measurement_valid && !device.measurement_valid))) {
                receiver.has_range = false;
            }
            if (device.has_tof && device.tof_us != 0) {
                receiver.dts.push_back({"", device.tof_us});
            }
            receiver.state_stale = device.state_stale;
            receiver.info_stale = device.info_stale;
            receivers.push_back(receiver);
        }
        for (sbl::LayoutReceiver& receiver : receivers) {
            for (sbl::LayoutReceiver::LinkDt& link : receiver.dts) {
                link.transmitter_id = fix.transmitter_id;
            }
        }
        apply_rod_positions(receivers, latest_rods);

        std::string rod_payload;
        if (!sbl::rod_position_message(epoch_seq, latest_rods, rod_payload)) {
            web.edit([&](sbl::WebView::State& state) {
                state.rod.has = true;
                state.rod.seq = epoch_seq;
                state.rod.published = false;
                state.rod.items = latest_rods;
                state.rod.detail = "出水端或姿态未到齐";
                state.rod.ms = sbl::WebView::now_ms();
            });
        } else if (!subscriber.publish("sbl/rod/position", rod_payload, error)) {
            std::cerr << error << "，2 秒后重试\n";
            epoch_dirty = true;
            web.edit([&](sbl::WebView::State& state) {
                state.rod.has = true;
                state.rod.seq = epoch_seq;
                state.rod.published = false;
                state.rod.items = latest_rods;
                state.rod.detail = error;
                state.rod.ms = sbl::WebView::now_ms();
            });
            connect_mqtt();
            return;
        } else {
            web.edit([&](sbl::WebView::State& state) {
                state.rod.has = true;
                state.rod.seq = epoch_seq;
                state.rod.published = true;
                state.rod.items = latest_rods;
                state.rod.detail = "已发布 sbl/rod/position";
                state.rod.ms = sbl::WebView::now_ms();
            });
            std::cout.setf(std::ios::fixed);
            std::cout.precision(6);
            std::cout << "published: sbl/rod/position seq " << epoch_seq;
            for (const sbl::RodReading& rod : latest_rods) {
                if (!rod.has_surface || !rod.has_solved) {
                    continue;
                }
                const sbl::Vec3 point = sbl::underwater_from_surface(rod);
                std::cout << ' ' << rod.id << ' ' << point.x << ' ' << point.y << ' ' << point.z;
            }
            std::cout << '\n';
        }

        if (cal_wait == CalWait::Step1 && cal_participants.empty()) {
            const std::vector<sbl::SoundSpeedDirection> directions = sbl::sound_speed_directions(latest_rods);
            if (!directions.empty()) {
                cal_rods.clear();
                for (const sbl::RodReading& rod : latest_rods) {
                    if (!sbl::sound_speed_candidate(rod)) {
                        continue;
                    }
                    if (std::find(cal_rods.begin(), cal_rods.end(), rod.id) == cal_rods.end()) {
                        cal_rods.push_back(rod.id);
                    }
                }
                std::sort(cal_rods.begin(), cal_rods.end());
                if (cal_rods.size() >= 2) {
                    cal_plan.clear();
                    for (const sbl::SoundSpeedDirection& direction : directions) {
                        cal_plan.push_back(CalDirection{direction.transmitter_id, direction.receiver_id});
                    }
                    cal_participants = cal_rods;
                    std::cout << "sound-speed: 接收杆";
                    for (const std::string& id : cal_rods) {
                        std::cout << ' ' << id;
                    }
                    std::cout << " directions " << cal_plan.size() << '\n';
                }
            }
        }
        if (await_position_tx && !speed_samples.empty()) {
            queue_step3();
        }
        advance_on_acks();
        if (sample_open && receiver_tof_updated) {
            const sbl::RodReading* transmitter = find_rod(latest_rods, cal_transmitter_id);
            const sbl::RodReading* receiver = find_rod(latest_rods, cal_receiver_id);
            double distance = 0.0;
            double speed = 0.0;
            if (transmitter != nullptr && receiver != nullptr &&
                sbl::sound_speed_from_pair(*transmitter, *receiver, distance, speed)) {
                ++direction_samples;
                speed_samples.push_back(SpeedSample{speed});
                std::cout.setf(std::ios::fixed);
                std::cout.precision(6);
                std::cout << "sound-speed: underwater";
                for (const sbl::RodReading& rod : latest_rods) {
                    if (!rod.has_surface || !rod.has_solved) {
                        continue;
                    }
                    const sbl::Vec3 point = sbl::underwater_from_surface(rod);
                    std::cout << ' ' << rod.id << ' ' << point.x << ' ' << point.y << ' ' << point.z;
                }
                std::cout << " distance " << distance << " dt " << receiver->dt_us << " speed " << speed << '\n';
                web.note_sound_speed_progress(static_cast<int>(speed_samples.size()), direction_label() + " 采样中");
                close_speed_window();
            }
        }
        receiver_tof_updated = false;
        if (!positioning) {
            show_scene(fix, receivers, nullptr, false, "标定中");
            return;
        }

        std::cout.setf(std::ios::fixed);
        std::cout.precision(6);
        for (const sbl::LayoutReceiver& receiver : receivers) {
            if (!receiver.has_range) {
                continue;
            }
            std::cout << "range: " << receiver.receiver_id;
            if (receiver.has_base_id) {
                std::cout << " base_id " << receiver.base_id;
            }
            std::cout << ' ' << receiver.range << '\n';
        }
        std::vector<sbl::AssignRequest> pending;
        if (!registry.observe(receivers, pending, error)) {
            std::cerr << error << '\n';
            show_scene(fix, receivers, nullptr, true, error);
            return;
        }
        for (const sbl::AssignRequest& assign : pending) {
            const auto found = devices.find(assign.receiver_id);
            std::string who;
            if (registry.confirmed(assign.base_id, who) && who == assign.receiver_id && found != devices.end() &&
                found->second.has_base_id && found->second.base_id == assign.base_id) {
                assignments.erase(assign.receiver_id);
                continue;
            }
            auto& request = assignments[assign.receiver_id];
            if (request.base_id != assign.base_id) {
                request = {assign.base_id, "set-base-" + assign.receiver_id + "-" + std::to_string(assign.base_id) +
                                           "-" + run_id + "-" + std::to_string(++assignment_seq)};
            }
            const auto now = sbl::WebView::now_ms();
            if (request.answered || request.sends >= 3 || (request.sends && now - request.last_send_ms < 3000)) {
                continue;
            }
            std::string sn = found != devices.end() && !found->second.sn.empty() ? found->second.sn
                                                                                  : std::string("xbox-") + assign.receiver_id;
            if (sn == assign.receiver_id) {
                sn = "xbox-" + assign.receiver_id;
            }
            Json::Value params;
            params["baseId"] = assign.base_id;
            const std::string body = xbox_command("SET_BASE_ID", request.cmd_id, assign.receiver_id, "", 0, params);
            if (!subscriber.publish_qos1("incoming/command/xbox/" + sn, body, error)) {
                std::cerr << error << "，2 秒后重试\n";
                epoch_dirty = true;
                connect_mqtt();
                return;
            }
            ++request.sends;
            request.last_send_ms = now;
            std::cout << "published: incoming/command/xbox/" << sn << " SET_BASE_ID baseId " << assign.base_id
                      << " node " << assign.receiver_id << '\n';
            web.edit([&](sbl::WebView::State& state) {
                state.assigns.push_back("SET_BASE_ID " + assign.receiver_id + " baseId " + std::to_string(assign.base_id));
                if (state.assigns.size() > 8) {
                    state.assigns.erase(state.assigns.begin());
                }
                state.assign_ms = sbl::WebView::now_ms();
                fill_stations(state, registry);
            });
        }
        if (request.stations == sbl::StationCount::Two) {
            if (!fix.has_height || !std::isfinite(fix.height)) {
                error = "报文缺少发射信标高度";
                std::cerr << "seq " << fix.seq << ": " << error << '\n';
                show_scene(fix, receivers, nullptr, true, error);
                return;
            }
            request.slant_range.set_mobile_height(fix.height);
        }
        if (!sbl::apply_confirmed_bases(registry, receivers, request, fix.bases, error)) {
            std::cerr << "seq " << fix.seq << ": " << error << '\n';
            show_scene(fix, receivers, nullptr, true, error);
            return;
        }
        std::cout << "seq: " << fix.seq << " transmitter: " << fix.transmitter_id << '\n';
        if (request.stations == sbl::StationCount::Two && fix.has_height) {
            std::cout.setf(std::ios::fixed);
            std::cout.precision(6);
            std::cout << "height: " << fix.height << '\n';
        }
        const std::string outbound = solve_and_report(request, fix);
        recorder.capture_position(outbound);
        show_scene(fix, receivers, &fix.bases, false, "");
        web.edit([&](sbl::WebView::State& state) {
            sbl::WebView::read_position(state, outbound);
            state.fix.detail = "待发布";
        });
        if (!subscriber.publish("sbl/position", outbound, error)) {
            std::cerr << error << "，2 秒后重试\n";
            epoch_dirty = true;
            web.edit([&](sbl::WebView::State& state) { state.fix.detail = error; });
            connect_mqtt();
            return;
        }
        web.edit([&](sbl::WebView::State& state) { state.fix.detail = "已发布 sbl/position"; });
        std::cout << "published: sbl/position seq " << fix.seq << '\n';
    };

    const auto block_for_sync = [&]() {
        if (session_id.empty() || await_sync) {
            return;
        }
        for (const auto& item : devices) {
            if (item.second.sync_required && !item.second.sync_token.empty()) {
                publish_sync(item.second, true);
                return;
            }
        }
    };
    for (;;) {
        apply_record();
        block_for_sync();
        service_cal();
        republish_step1();
        publish_calibrations();
        close_speed_window();
        publish_step2();
        publish_step3();
        std::string topic;
        std::string payload;
        bool ready = false;
        if (subscriber.pending()) {
            ready = true;
        } else if (!subscriber.wait_readable(200, ready, error)) {
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            continue;
        }
        if (!ready) {
            if (presence_due()) {
                epoch_dirty = true;
            }
            flush_epoch();
            continue;
        }
        if (!subscriber.read_publish(topic, payload, error)) {
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            continue;
        }
        recorder.capture(topic, payload);
        sbl::XboxInbound inbound;
        if (!sbl::read_xbox(topic, payload, inbound, error)) {
            continue;
        }
        if (inbound.kind == sbl::XboxKind::Bad) {
            std::cerr << error << '\n';
            continue;
        }
        if (inbound.kind == sbl::XboxKind::Ignore) {
            if (!error.empty()) {
                std::cerr << error << '\n';
                error.clear();
            }
            continue;
        }
        if (inbound.kind == sbl::XboxKind::CommandResult) {
            std::cout << "command-result: " << inbound.command << ' ' << inbound.node_id << " result " << inbound.result;
            if (!inbound.reason.empty()) {
                std::cout << ' ' << inbound.reason;
            }
            std::cout << '\n';
            if (inbound.command == "SYNC_SESSION") {
                if (inbound.cmd_id == sync_cmd_id) {
                    await_sync = false;
                    if (inbound.result == 0) {
                        const auto found = devices.find(inbound.node_id);
                        if (found != devices.end()) {
                            found->second.sync_required = false;
                        }
                        std::cout << "sync: " << inbound.node_id << " 已同步\n";
                    } else {
                        mark_cal("同步未接受");
                    }
                }
                continue;
            }
            if (inbound.command == "CAL_STEP1" || inbound.command == "CAL_STEP2" || inbound.command == "CAL_STEP3") {
                const bool named = !inbound.node_id.empty() && inbound.cmd_id == active_cmd_id;
                const bool counted = cal_participants.empty() ||
                                     std::find(cal_participants.begin(), cal_participants.end(), inbound.node_id) !=
                                         cal_participants.end();
                if (named && counted) {
                    const bool invalid_speed = inbound.reason == "INVALID_SOUND_SPEED";
                    cal_acks[inbound.node_id] =
                        inbound.result == 0 && !invalid_speed ? 0 : (inbound.result == 0 ? 1 : inbound.result);
                    if (invalid_speed || inbound.result != 0) {
                        cal_failed = true;
                        const char* detail = "未接受，保持标定";
                        if (invalid_speed) {
                            detail = "声速无效，保持标定";
                        } else if (inbound.reason == "SBL_ROLE_TIMEOUT") {
                            detail = "角色未确认，保持标定";
                        } else if (inbound.reason == "INVALID_ROLE_PLAN") {
                            detail = "角色清单无效，保持标定";
                        } else if (inbound.reason == "STALE_COMMAND") {
                            detail = "命令过时，保持标定";
                        }
                        mark_cal(detail);
                        std::cout << "sound-speed: " << inbound.command << ' ' << inbound.node_id << " 保持标定\n";
                    } else {
                        advance_on_acks();
                    }
                }
                continue;
            }
            if (inbound.command != "SET_BASE_ID") {
                continue;
            }
            const auto current = assignments.find(inbound.node_id);
            if (current == assignments.end() || current->second.cmd_id != inbound.cmd_id || current->second.answered) {
                continue;
            }
            const int base_id = current->second.base_id;
            std::string text = "rejected";
            if (inbound.result == 0 && inbound.reason == "ALREADY_SET") {
                text = "already_set";
            } else if (inbound.result == 0) {
                text = "accepted";
            } else if (inbound.result == 7 && (inbound.reason.empty() || inbound.reason == "ALREADY_SET")) {
                text = "already_set";
            }
            std::string summary;
            if (!registry.apply_base_result(inbound.node_id, base_id, text, summary, error)) {
                std::cerr << error << '\n';
                web.edit([&](sbl::WebView::State& state) {
                    state.ack = error;
                    state.ack_ms = sbl::WebView::now_ms();
                });
                continue;
            }
            current->second.answered = true;
            if (!summary.empty()) {
                std::cout << summary << '\n';
            }
            web.edit([&](sbl::WebView::State& state) {
                state.ack = summary.empty() ? "应答已处理" : summary;
                state.ack_ms = sbl::WebView::now_ms();
                fill_stations(state, registry);
            });
            continue;
        }
        if (inbound.kind == sbl::XboxKind::State) {
            note_presence(inbound.node_id, true);
            if (!inbound.boot_id.empty()) {
                auto& previous = boot_ids[inbound.node_id];
                if (!previous.empty() && previous != inbound.boot_id) {
                    assignments.erase(inbound.node_id);
                }
                previous = inbound.boot_id;
            }
            sbl::XboxDevice& slot = devices[inbound.node_id];
            if (!inbound.sn.empty()) {
                slot.sn = inbound.sn;
            }
            slot.sync_required = inbound.sync_required;
            if (!inbound.sync_token.empty()) {
                slot.sync_token = inbound.sync_token;
            } else if (!inbound.sync_required) {
                slot.sync_token.clear();
            }
            if (inbound.has_session_state) {
                slot.has_session_state = true;
                slot.session_state = inbound.session_state;
            }
            if (inbound.has_active_role) {
                slot.has_active_role = true;
                slot.active_role = inbound.active_role;
            }
            if (inbound.has_heading_state) {
                slot.has_heading_state = true;
                slot.heading_state = inbound.heading_state;
            }
            if (slot.sync_required && !slot.sync_token.empty()) {
                const std::string cmd = "sync-" + slot.node_id + "-" + slot.sync_token;
                if (!(await_sync && sync_cmd_id == cmd)) {
                    publish_sync(slot, true);
                }
            }
            continue;
        }
        if (inbound.kind == sbl::XboxKind::Info) {
            note_presence(inbound.node_id, false);
            if (!inbound.sn.empty()) {
                devices[inbound.node_id].sn = inbound.sn;
            }
            continue;
        }
        if (inbound.kind == sbl::XboxKind::Measurement) {
            remember_device(std::move(inbound.device));
        }
    }
}
