#include "sbl/base_id.hpp"
#include "sbl/mqtt_source.hpp"
#include "sbl/request.hpp"
#include "sbl/rod.hpp"
#include "sbl/uncertainty.hpp"
#include "sbl/web_view.hpp"

#include <json/json.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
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

constexpr const char* kRodStations[] = {"rx-1", "rx-3"};

bool is_rod_station(const std::string& id) {
    return id == "rx-1" || id == "rx-3";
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
        if (!is_rod_station(receiver.receiver_id)) {
            continue;
        }
        receiver.position = {};
        receiver.has_position = false;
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
    sbl::MqttSubscriber subscriber;
    const auto connect_mqtt = [&]() {
        web.edit([&](sbl::WebView::State& state) {
            state.mqtt_connected = false;
            state.mqtt_detail = error.empty() ? "正在连接" : error;
        });
        while (!subscriber.connect(host, port, "sbl-position", error) ||
               !subscriber.subscribe("sbl/evaluate", error) || !subscriber.subscribe("sbl/base/ack", error) ||
               !subscriber.subscribe("sbl/rod", error)) {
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
                  << " subscribe sbl/evaluate sbl/base/ack sbl/rod"
                  << " publish sbl/position sbl/base/assign sbl/rod/position sbl/sound-speed/calibrate\n";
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
    std::vector<sbl::RodReading> calibration_rods;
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
        Json::Value message;
        message["schema"] = "sbl.sound_speed_calibrate.v1";
        message["seq"] = pending_step3.seq;
        message["step"] = "step3";
        message["sound_speed_mps"] = pending_step3.speed;
        if (!subscriber.publish("sbl/sound-speed/calibrate", compact_json(message), error)) {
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
        std::cout << "published: sbl/sound-speed/calibrate seq " << pending_step3.seq << " step step3 sound_speed_mps "
                  << pending_step3.speed << '\n';
        std::cout << "positioning: 定位模式\n";
        pending_step3.has = false;
    };
    const auto close_speed_window = [&]() {
        if (!await_speed || speed_samples.empty()) {
            return;
        }
        if (sbl::WebView::now_ms() - speed_window_start < 10000) {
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
        Json::Value message;
        message["schema"] = "sbl.sound_speed_calibrate.v1";
        message["seq"] = pending_step2.seq;
        message["step"] = "step2";
        message["transmitter_id"] = pending_step2.transmitter_id;
        message["receiver_id"] = pending_step2.receiver_id;
        if (!subscriber.publish("sbl/sound-speed/calibrate", compact_json(message), error)) {
            web.note_sound_speed_pair(pending_step2.seq, pending_step2.transmitter_id, pending_step2.receiver_id, "待重发");
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            return;
        }
        web.note_sound_speed_pair(pending_step2.seq, pending_step2.transmitter_id, pending_step2.receiver_id, "已发送");
        std::cout << "published: sbl/sound-speed/calibrate seq " << pending_step2.seq << " step step2 transmitter "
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
            Json::Value message;
            message["schema"] = "sbl.sound_speed_calibrate.v1";
            message["seq"] = seqs[i];
            message["step"] = "step1";
            if (!subscriber.publish("sbl/sound-speed/calibrate", compact_json(message), error)) {
                left.insert(left.end(), seqs.begin() + static_cast<std::ptrdiff_t>(i), seqs.end());
                break;
            }
            web.note_sound_speed_calibration(seqs[i], "step1", "已发送，等待连杆");
            std::cout << "published: sbl/sound-speed/calibrate seq " << seqs[i] << " step step1\n";
            positioning = false;
            web.edit([&](sbl::WebView::State& state) { state.positioning = false; });
            std::cout << "positioning: 标定\n";
            await_step2 = true;
            step1_seq = seqs[i];
            calibration_rods.clear();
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

    for (;;) {
        publish_calibrations();
        publish_step2();
        publish_step3();
        close_speed_window();
        std::string topic;
        std::string payload;
        bool ready = false;
        if (!subscriber.wait_readable(200, ready, error)) {
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            continue;
        }
        if (!ready) {
            continue;
        }
        if (!subscriber.read_publish(topic, payload, error)) {
            std::cerr << error << "，2 秒后重试\n";
            connect_mqtt();
            continue;
        }
        if (topic == "sbl/base/ack") {
            std::string summary;
            if (!registry.apply_ack(payload, summary, error)) {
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
        if (topic == "sbl/rod") {
            int rod_seq = 0;
            std::vector<sbl::RodReading> incoming;
            bool snapshot = false;
            if (!sbl::read_rods(payload, rod_seq, incoming, snapshot, error)) {
                std::cerr << "rod seq " << rod_seq << ": " << error << '\n';
                web.edit([&](sbl::WebView::State& state) {
                    state.rod.has = true;
                    state.rod.seq = rod_seq;
                    state.rod.detail = error;
                    state.rod.ms = sbl::WebView::now_ms();
                });
                continue;
            }
            if (snapshot) {
                latest_rods = incoming;
            } else if (!incoming.empty()) {
                const sbl::RodReading& one = incoming.front();
                sbl::RodReading* found = nullptr;
                for (sbl::RodReading& rod : latest_rods) {
                    if (rod.id == one.id) {
                        found = &rod;
                        break;
                    }
                }
                if (found != nullptr) {
                    *found = one;
                } else {
                    latest_rods.push_back(one);
                }
            }
            if (await_step2) {
                if (snapshot) {
                    calibration_rods.clear();
                }
                for (const sbl::RodReading& rod : incoming) {
                    if (rod.id.empty() || !rod.has_surface || !rod.has_solved) {
                        continue;
                    }
                    sbl::RodReading* found = nullptr;
                    for (sbl::RodReading& kept : calibration_rods) {
                        if (kept.id == rod.id) {
                            found = &kept;
                            break;
                        }
                    }
                    if (found != nullptr) {
                        *found = rod;
                    } else {
                        calibration_rods.push_back(rod);
                    }
                }
                std::string transmitter_id;
                std::string receiver_id;
                if (sbl::choose_sound_speed_pair(calibration_rods, transmitter_id, receiver_id)) {
                    await_step2 = false;
                    pending_step2.has = true;
                    pending_step2.seq = step1_seq;
                    pending_step2.transmitter_id = transmitter_id;
                    pending_step2.receiver_id = receiver_id;
                    std::cout.setf(std::ios::fixed);
                    std::cout.precision(6);
                    std::cout << "sound-speed: 齐备连杆 " << calibration_rods.size();
                    for (const sbl::RodReading& rod : calibration_rods) {
                        const sbl::Vec3 point = sbl::underwater_from_surface(rod);
                        std::cout << ' ' << rod.id << ' ' << point.x << ' ' << point.y << ' ' << point.z;
                    }
                    std::cout << " transmitter " << transmitter_id << " receiver " << receiver_id << '\n';
                    publish_step2();
                }
            }
            if (await_speed) {
                bool receiver_updated = false;
                for (const sbl::RodReading& rod : incoming) {
                    if (rod.id == cal_receiver_id && rod.has_dt && rod.dt_us > 0) {
                        receiver_updated = true;
                        break;
                    }
                }
                const sbl::RodReading* transmitter = find_rod(latest_rods, cal_transmitter_id);
                const sbl::RodReading* receiver = find_rod(latest_rods, cal_receiver_id);
                double distance = 0.0;
                double speed = 0.0;
                if (receiver_updated && transmitter != nullptr && receiver != nullptr &&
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
            std::string rod_payload;
            if (!sbl::rod_position_message(rod_seq, latest_rods, rod_payload)) {
                web.edit([&](sbl::WebView::State& state) {
                    state.rod.has = true;
                    state.rod.seq = rod_seq;
                    state.rod.published = false;
                    state.rod.items = latest_rods;
                    state.rod.detail = "出水端或姿态未到齐";
                    state.rod.ms = sbl::WebView::now_ms();
                });
                continue;
            }
            if (!subscriber.publish("sbl/rod/position", rod_payload, error)) {
                std::cerr << error << "，2 秒后重试\n";
                web.edit([&](sbl::WebView::State& state) {
                    state.rod.has = true;
                    state.rod.seq = rod_seq;
                    state.rod.published = false;
                    state.rod.items = latest_rods;
                    state.rod.detail = error;
                    state.rod.ms = sbl::WebView::now_ms();
                });
                connect_mqtt();
                continue;
            }
            web.edit([&](sbl::WebView::State& state) {
                state.rod.has = true;
                state.rod.seq = rod_seq;
                state.rod.published = true;
                state.rod.items = latest_rods;
                state.rod.detail = "已发布 sbl/rod/position";
                state.rod.ms = sbl::WebView::now_ms();
            });
            std::cout.setf(std::ios::fixed);
            std::cout.precision(6);
            std::cout << "published: sbl/rod/position seq " << rod_seq;
            for (const char* id : kRodStations) {
                const sbl::RodReading* rod = find_rod(latest_rods, id);
                if (rod == nullptr || !rod->has_surface || !rod->has_solved) {
                    continue;
                }
                const sbl::Vec3 point = sbl::underwater_from_surface(*rod);
                std::cout << ' ' << id << ' ' << point.x << ' ' << point.y << ' ' << point.z;
            }
            std::cout << '\n';
            continue;
        }
        if (topic != "sbl/evaluate") {
            continue;
        }
        if (!positioning) {
            continue;
        }
        sbl::EvaluateFix fix;
        std::vector<sbl::LayoutReceiver> receivers;
        if (!sbl::read_evaluate(payload, request, fix, receivers, error)) {
            std::cerr << "seq " << fix.seq << ": " << error << '\n';
            web.edit([&](sbl::WebView::State& state) {
                state.evaluate.has = true;
                state.evaluate.seq = fix.seq;
                state.evaluate.has_sound_speed = fix.has_sound_speed;
                state.evaluate.sound_speed_mps = fix.sound_speed_mps;
                state.evaluate.detail = error;
                state.evaluate.ms = sbl::WebView::now_ms();
            });
            continue;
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
        apply_rod_positions(receivers, latest_rods);
        std::vector<sbl::AssignRequest> pending;
        if (!registry.observe(receivers, pending, error)) {
            std::cerr << error << '\n';
            show_scene(fix, receivers, nullptr, true, error);
            continue;
        }
        bool publish_failed = false;
        for (const sbl::AssignRequest& assign : pending) {
            if (!subscriber.publish("sbl/base/assign", sbl::assign_message(assign), error)) {
                std::cerr << error << "，2 秒后重试\n";
                publish_failed = true;
                break;
            }
            std::cout << "published: sbl/base/assign base_id " << assign.base_id << " receiver "
                      << assign.receiver_id << '\n';
            web.edit([&](sbl::WebView::State& state) {
                state.assigns.push_back("base_id " + std::to_string(assign.base_id) + " " + assign.receiver_id);
                if (state.assigns.size() > 8) {
                    state.assigns.erase(state.assigns.begin());
                }
                state.assign_ms = sbl::WebView::now_ms();
                fill_stations(state, registry);
            });
        }
        if (publish_failed) {
            connect_mqtt();
            continue;
        }
        if (!sbl::apply_confirmed_bases(registry, receivers, request, fix.bases, error)) {
            std::cerr << "seq " << fix.seq << ": " << error << '\n';
            show_scene(fix, receivers, nullptr, true, error);
            continue;
        }
        std::cout << "seq: " << fix.seq << " transmitter: " << fix.transmitter_id << '\n';
        if (request.stations == sbl::StationCount::Two && fix.has_height) {
            std::cout.setf(std::ios::fixed);
            std::cout.precision(6);
            std::cout << "height: " << fix.height << '\n';
        }
        const std::string outbound = solve_and_report(request, fix);
        show_scene(fix, receivers, &fix.bases, false, "");
        web.edit([&](sbl::WebView::State& state) {
            sbl::WebView::read_position(state, outbound);
            state.fix.detail = "待发布";
        });
        if (!subscriber.publish("sbl/position", outbound, error)) {
            std::cerr << error << "，2 秒后重试\n";
            web.edit([&](sbl::WebView::State& state) { state.fix.detail = error; });
            connect_mqtt();
            continue;
        }
        web.edit([&](sbl::WebView::State& state) { state.fix.detail = "已发布 sbl/position"; });
        std::cout << "published: sbl/position seq " << fix.seq << '\n';
    }
}
