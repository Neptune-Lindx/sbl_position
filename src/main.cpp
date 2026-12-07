#include "sbl/base_id.hpp"
#include "sbl/log_monitor.hpp"
#include "sbl/mqtt_source.hpp"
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
                         const Json::Value& params) {
    Json::Value root;
    root["time"] = static_cast<Json::Int64>(sbl::WebView::now_ms());
    root["group"] = "xBoxRtkCommand";
    Json::Value data;
    data["ver"] = 1;
    data["cmdId"] = cmd_id;
    data["target"] = target;
    data["sessionId"] = "";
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

const sbl::RodReading* find_rod(const std::vector<sbl::RodReading>& rods, const std::string& id) {
    for (const sbl::RodReading& rod : rods) {
        if (rod.id == id) {
            return &rod;
        }
    }
    return nullptr;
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
    struct PendingStep2 {
        bool has{false};
        int seq{0};
        std::string transmitter_id;
        std::string receiver_id;
    };
    PendingStep2 pending_step2;
    bool await_step2 = false;
    int step1_seq = 0;
    struct SpeedSample {
        double speed{0.0};
    };
    std::vector<SpeedSample> speed_samples;
    std::int64_t speed_window_start{0};
    bool await_speed = false;
    std::string cal_transmitter_id;
    std::string cal_receiver_id;
    struct PendingStep3 {
        bool has{false};
        int seq{0};
        double speed{0.0};
        int samples{0};
    };
    PendingStep3 pending_step3;
    bool positioning = true;
    const auto publish_step3 = [&]() {
        if (!pending_step3.has) {
            return;
        }
        Json::Value params;
        params["soundSpeedMmS"] = static_cast<Json::Int64>(std::llround(pending_step3.speed * 1000.0));
        const std::string body = xbox_command("CAL_STEP3", "cal-" + std::to_string(pending_step3.seq) + "-step3", "*", params);
        if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
            web.note_sound_speed_done(pending_step3.seq, pending_step3.speed, pending_step3.samples, "待重发");
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        web.note_sound_speed_done(pending_step3.seq, pending_step3.speed, pending_step3.samples, "标定完成");
        positioning = true;
        web.edit([&](sbl::WebView::State& state) { state.positioning = true; });
        std::cout.setf(std::ios::fixed);
        std::cout.precision(6);
        std::cout << "published: incoming/command/xbox/all CAL_STEP3 seq " << pending_step3.seq
                  << " sound_speed_mps " << pending_step3.speed << '\n';
        std::cout << "positioning: 定位模式\n";
        pending_step3.has = false;
    };
    const auto close_speed_window = [&]() {
        if (!await_speed || speed_samples.empty()) {
            return;
        }
        if (sbl::WebView::now_ms() - speed_window_start < 120000) {
            return;
        }
        double sum = 0.0;
        for (const SpeedSample& sample : speed_samples) {
            sum += sample.speed;
        }
        const double mean = sum / static_cast<double>(speed_samples.size());
        await_speed = false;
        pending_step3.has = true;
        pending_step3.seq = step1_seq;
        pending_step3.speed = mean;
        pending_step3.samples = static_cast<int>(speed_samples.size());
        std::cout.setf(std::ios::fixed);
        std::cout.precision(6);
        std::cout << "sound-speed: step3 mean " << mean << " samples " << speed_samples.size() << '\n';
        publish_step3();
    };
    const auto publish_step2 = [&]() {
        if (!pending_step2.has) {
            return;
        }
        Json::Value params;
        params["transmitterId"] = pending_step2.transmitter_id;
        params["receiverId"] = pending_step2.receiver_id;
        const std::string body =
            xbox_command("CAL_STEP2", "cal-" + std::to_string(pending_step2.seq) + "-step2", "*", params);
        if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
            web.note_sound_speed_pair(pending_step2.seq, pending_step2.transmitter_id, pending_step2.receiver_id, "待重发");
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        web.note_sound_speed_pair(pending_step2.seq, pending_step2.transmitter_id, pending_step2.receiver_id, "已发送");
        std::cout << "published: incoming/command/xbox/all CAL_STEP2 seq " << pending_step2.seq << " transmitter "
                  << pending_step2.transmitter_id << " receiver " << pending_step2.receiver_id << '\n';
        await_speed = true;
        speed_samples.clear();
        speed_window_start = 0;
        cal_transmitter_id = pending_step2.transmitter_id;
        cal_receiver_id = pending_step2.receiver_id;
        pending_step3 = {};
        pending_step2.has = false;
    };
    const auto publish_calibrations = [&]() {
        const std::vector<int> seqs = web.take_sound_speed_calibrations();
        if (seqs.empty()) {
            return;
        }
        std::vector<int> left;
        for (std::size_t i = 0; i < seqs.size(); ++i) {
            const std::string body =
                xbox_command("CAL_STEP1", "cal-" + std::to_string(seqs[i]) + "-step1", "*", Json::Value(Json::objectValue));
            if (!subscriber.publish_qos1("incoming/command/xbox/all", body, error)) {
                left.insert(left.end(), seqs.begin() + static_cast<std::ptrdiff_t>(i), seqs.end());
                break;
            }
            web.note_sound_speed_calibration(seqs[i], "step1", "已发送，等待连杆");
            std::cout << "published: incoming/command/xbox/all CAL_STEP1 seq " << seqs[i] << '\n';
            positioning = false;
            web.edit([&](sbl::WebView::State& state) { state.positioning = false; });
            std::cout << "positioning: 标定\n";
            await_step2 = true;
            step1_seq = seqs[i];
            pending_step2 = {};
            await_speed = false;
            speed_samples.clear();
            speed_window_start = 0;
            cal_transmitter_id.clear();
            cal_receiver_id.clear();
            pending_step3 = {};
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
            state.evaluate.detail = detail;
            state.evaluate.ms = sbl::WebView::now_ms();
            fill_bases(state, receivers, used, registry);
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

    std::map<std::string, sbl::XboxDevice> devices;
    int epoch_seq = 0;
    bool epoch_dirty = false;
    bool receiver_tof_updated = false;
    const auto remember_device = [&](sbl::XboxDevice device) {
        device.seen_ms = sbl::WebView::now_ms();
        sbl::XboxDevice& slot = devices[device.node_id];
        if (!slot.node_id.empty() && slot.time_ms == device.time_ms) {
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
        sync_rod(latest_rods, slot);
        if (await_speed && slot.node_id == cal_receiver_id && slot.has_tof && slot.tof_us > 0) {
            receiver_tof_updated = true;
        }
        epoch_dirty = true;
    };
    const auto flush_epoch = [&]() {
        if (!epoch_dirty) {
            return;
        }
        epoch_dirty = false;
        const std::int64_t now = sbl::WebView::now_ms();
        for (auto it = devices.begin(); it != devices.end();) {
            if (now - it->second.seen_ms <= 2500) {
                ++it;
                continue;
            }
            const std::string id = it->first;
            latest_rods.erase(std::remove_if(latest_rods.begin(), latest_rods.end(),
                                             [&](const sbl::RodReading& rod) { return rod.id == id; }),
                              latest_rods.end());
            it = devices.erase(it);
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
                }
                if (device.has_height) {
                    fix.has_height = true;
                    fix.height = device.height_m;
                }
                continue;
            }
            const bool listed = device.has_range || device.has_base_id || (device.has_tof && device.tof_us != 0) ||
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
            if (device.has_tof && device.tof_us != 0) {
                receiver.dts.push_back({"", device.tof_us});
            }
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

        if (await_step2) {
            std::string transmitter_id;
            std::string receiver_id;
            if (sbl::choose_sound_speed_pair(latest_rods, transmitter_id, receiver_id)) {
                await_step2 = false;
                pending_step2.has = true;
                pending_step2.seq = step1_seq;
                pending_step2.transmitter_id = transmitter_id;
                pending_step2.receiver_id = receiver_id;
                std::cout.setf(std::ios::fixed);
                std::cout.precision(6);
                std::cout << "sound-speed: 接收杆";
                for (const sbl::RodReading& rod : latest_rods) {
                    if (!sbl::sound_speed_candidate(rod)) {
                        continue;
                    }
                    const sbl::Vec3 point = sbl::underwater_from_surface(rod);
                    std::cout << ' ' << rod.id << ' ' << point.x << ' ' << point.y << ' ' << point.z;
                }
                std::cout << " transmitter " << transmitter_id << " receiver " << receiver_id << '\n';
                publish_step2();
            }
        }
        if (await_speed && receiver_tof_updated) {
            const sbl::RodReading* transmitter = find_rod(latest_rods, cal_transmitter_id);
            const sbl::RodReading* receiver = find_rod(latest_rods, cal_receiver_id);
            double distance = 0.0;
            double speed = 0.0;
            if (transmitter != nullptr && receiver != nullptr &&
                sbl::sound_speed_from_pair(*transmitter, *receiver, distance, speed)) {
                if (speed_samples.empty()) {
                    speed_window_start = sbl::WebView::now_ms();
                }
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
                web.note_sound_speed_progress(static_cast<int>(speed_samples.size()), "标定中");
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
                continue;
            }
            const std::string sn =
                found != devices.end() && !found->second.sn.empty() ? found->second.sn : "xbox-" + assign.receiver_id;
            Json::Value params;
            params["baseId"] = assign.base_id;
            const std::string body = xbox_command("SET_BASE_ID",
                                                   "set-base-" + assign.receiver_id + "-" + std::to_string(assign.base_id),
                                                   assign.receiver_id, params);
            if (!subscriber.publish_qos1("incoming/command/xbox/" + sn, body, error)) {
                std::cerr << error << "，2 秒后重试\n";
                epoch_dirty = true;
                connect_mqtt();
                return;
            }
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

    for (;;) {
        apply_record();
        publish_calibrations();
        publish_step2();
        publish_step3();
        close_speed_window();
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
            if (inbound.command != "SET_BASE_ID") {
                continue;
            }
            int base_id = 0;
            for (const sbl::ListedStation& station : registry.listed_stations()) {
                if (station.receiver_id == inbound.node_id) {
                    base_id = station.base_id;
                }
            }
            if (base_id <= 0) {
                std::cerr << "应答的基站不在编号表中: " << inbound.node_id << '\n';
                continue;
            }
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
        if (inbound.kind == sbl::XboxKind::Measurement) {
            remember_device(std::move(inbound.device));
        }
    }
}
