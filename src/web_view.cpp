#include "sbl/web_view.hpp"

#include <json/json.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>

namespace sbl {
namespace {

bool send_all(int fd, const char* data, std::size_t size) {
    while (size > 0) {
        const ssize_t wrote = ::send(fd, data, size, MSG_NOSIGNAL);
        if (wrote < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        data += wrote;
        size -= static_cast<std::size_t>(wrote);
    }
    return true;
}

Json::Value wire_json(const WebView::Wire& wire) {
    Json::Value item;
    item["sn"] = wire.sn;
    item["has_state"] = wire.has_state;
    item["has_session"] = wire.has_session;
    item["session_state"] = wire.session_state;
    item["has_role"] = wire.has_role;
    item["active_role"] = wire.active_role;
    item["sync_required"] = wire.sync_required;
    item["sync_token"] = wire.sync_token;
    item["has_measurement"] = wire.has_measurement;
    item["has_measurement_valid"] = wire.has_measurement_valid;
    item["valid"] = wire.measurement_valid;
    item["reason"] = wire.measurement_reason;
    item["has_time_valid"] = wire.has_time_valid;
    item["time_valid"] = wire.time_valid;
    item["has_surface_valid"] = wire.has_surface_valid;
    item["surface_valid"] = wire.surface_valid;
    item["has_attitude_valid"] = wire.has_attitude_valid;
    item["attitude_valid"] = wire.attitude_valid;
    item["has_depth"] = wire.has_depth;
    item["depth_m"] = wire.depth_m;
    item["has_depth_status"] = wire.has_depth_status;
    item["depth_status"] = wire.depth_status;
    item["has_emitter_ref"] = wire.has_emitter_ref;
    item["emitter_ref"] = wire.emitter_ref;
    item["session_id"] = wire.session_id;
    item["has_known_height"] = wire.has_known_height;
    item["height_m"] = wire.height_m;
    item["has_yaw"] = wire.has_yaw;
    item["yaw_deg"] = wire.yaw_deg;
    item["has_yaw_aiding"] = wire.has_yaw_aiding;
    item["yaw_aiding_state"] = wire.yaw_aiding_state;
    item["has_fix_quality"] = wire.has_fix_quality;
    item["fix_quality"] = wire.fix_quality;
    item["has_geo_valid"] = wire.has_geo_valid;
    item["geo_valid"] = wire.geo_valid;
    item["has_baseline"] = wire.has_baseline;
    item["baseline_valid"] = wire.baseline_valid;
    item["sol_status"] = wire.sol_status;
    item["pos_type"] = wire.pos_type;
    item["has_heading_obs"] = wire.has_heading_obs;
    item["heading_obs_valid"] = wire.heading_obs_valid;
    item["heading_deg"] = wire.heading_deg;
    item["heading_solution"] = wire.heading_solution;
    item["has_heading_state"] = wire.has_heading_state;
    item["heading_state"] = wire.heading_state;
    return item;
}

void send_response(int fd, int status, const char* reason, const char* content_type, const std::string& body) {
    std::ostringstream head;
    head << "HTTP/1.1 " << status << ' ' << reason << "\r\n"
         << "Content-Type: " << content_type << "\r\n"
         << "Content-Length: " << body.size() << "\r\n"
         << "Cache-Control: no-store\r\n"
         << "Connection: close\r\n\r\n";
    const std::string header = head.str();
    if (!send_all(fd, header.data(), header.size())) {
        return;
    }
    send_all(fd, body.data(), body.size());
}

std::string read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

bool file_ok(const std::string& path) {
    std::ifstream input(path);
    return static_cast<bool>(input);
}

std::string executable_dir() {
    char buffer[4096];
    const ssize_t length = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (length <= 0) {
        return {};
    }
    buffer[length] = '\0';
    std::string path(buffer);
    const auto slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        return {};
    }
    return path.substr(0, slash);
}

std::string find_html() {
    if (file_ok("web/index.html")) {
        return "web/index.html";
    }
    const std::string dir = executable_dir();
    if (!dir.empty() && file_ok(dir + "/../web/index.html")) {
        return dir + "/../web/index.html";
    }
    return {};
}

int web_port() {
    const char* text = std::getenv("WEB_PORT");
    if (text == nullptr || text[0] == '\0') {
        return 18080;
    }
    const int port = std::atoi(text);
    if (port <= 0 || port > 65535) {
        std::cerr << "WEB_PORT 无效，改用 18080\n";
        return 18080;
    }
    return port;
}

Json::Value point_json(const Vec3& point) {
    Json::Value value(Json::arrayValue);
    value.append(point.x);
    value.append(point.y);
    value.append(point.z);
    return value;
}

std::string request_target(const std::string& request, std::string& method) {
    method.clear();
    const auto space = request.find(' ');
    if (space == std::string::npos || space == 0) {
        return {};
    }
    method = request.substr(0, space);
    const auto start = space + 1;
    const auto end = request.find(' ', start);
    if (end == std::string::npos) {
        return {};
    }
    std::string path = request.substr(start, end - start);
    const auto query = path.find('?');
    if (query != std::string::npos) {
        path.resize(query);
    }
    return path;
}

void handle_client(int fd, const std::string& html_path, WebView& view) {
    std::string request;
    char buffer[2048];
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < 16384) {
        const ssize_t got = ::recv(fd, buffer, sizeof(buffer), 0);
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        if (got == 0) {
            break;
        }
        request.append(buffer, static_cast<std::size_t>(got));
    }
    std::string method;
    const std::string path = request_target(request, method);
    if (method.empty() || path.empty()) {
        send_response(fd, 400, "Bad Request", "text/plain; charset=utf-8", "请求不完整\n");
        return;
    }
    if (method == "POST" && path == "/api/sound-speed/calibrate") {
        view.request_sound_speed_calibration();
        send_response(fd, 200, "OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
        return;
    }
    if (method == "POST" && path == "/api/record") {
        view.request_record_toggle();
        send_response(fd, 200, "OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
        return;
    }
    if (method != "GET") {
        send_response(fd, 405, "Method Not Allowed", "text/plain; charset=utf-8", "不支持这个方法\n");
        return;
    }
    if (path == "/favicon.ico") {
        send_response(fd, 204, "No Content", "text/plain", "");
        return;
    }
    if (path == "/api/state") {
        send_response(fd, 200, "OK", "application/json; charset=utf-8", view.page_state_json());
        return;
    }
    if (path == "/" || path == "/index.html") {
        const std::string html = read_file(html_path);
        if (html.empty()) {
            send_response(fd, 404, "Not Found", "text/plain; charset=utf-8", "找不到 web/index.html\n");
            return;
        }
        send_response(fd, 200, "OK", "text/html; charset=utf-8", html);
        return;
    }
    send_response(fd, 404, "Not Found", "text/plain; charset=utf-8", "没有这个路径\n");
}

}  // namespace

std::int64_t WebView::now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void WebView::read_position(State& state, const std::string& payload) {
    state.fix = Fix{};
    state.fix.has = true;
    state.fix.ms = now_ms();
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    Json::Value root;
    std::string parse_error;
    std::istringstream input(payload);
    if (!Json::parseFromStream(builder, input, &root, &parse_error) || !root.isObject()) {
        state.fix.detail = "定位结果无法解析";
        return;
    }
    state.fix.seq = root.get("seq", 0).asInt();
    state.fix.transmitter_id = root.get("transmitter_id", "").asString();
    state.fix.algorithm = root.get("algorithm", "").asString();
    state.fix.status = root.get("status", "").asString();
    state.fix.message = root.get("message", "").asString();
    state.fix.solutions = root.get("solutions", 0).asInt();
    if (root["base_ids"].isArray()) {
        const int count = std::min(4, static_cast<int>(root["base_ids"].size()));
        for (int i = 0; i < count; ++i) {
            if (root["base_ids"][i].isNumeric()) {
                state.fix.base_ids[i] = root["base_ids"][i].asInt();
            }
        }
    }
    if (root.isMember("height") && root["height"].isNumeric()) {
        state.fix.has_height = true;
        state.fix.height = root["height"].asDouble();
    }
    if (root["position"].isArray() && root["position"].size() >= 3 && root["position"][0].isNumeric() &&
        root["position"][1].isNumeric() && root["position"][2].isNumeric()) {
        state.fix.has_point = true;
        state.fix.point.x = root["position"][0].asDouble();
        state.fix.point.y = root["position"][1].asDouble();
        state.fix.point.z = root["position"][2].asDouble();
    }
    if (root.isMember("combinations") && root["combinations"].isNumeric()) {
        state.fix.has_combinations = true;
        state.fix.combinations = root["combinations"].asInt();
        state.fix.succeeded = root.get("succeeded", 0).asInt();
    }
    if (root.isMember("max_error_x") && root["max_error_x"].isNumeric()) {
        state.fix.has_max_error = true;
        state.fix.max_error_x = root["max_error_x"].asDouble();
        state.fix.max_error_y = root.get("max_error_y", 0.0).asDouble();
    }
    if (root.isMember("max_error_z") && root["max_error_z"].isNumeric()) {
        state.fix.has_max_error_z = true;
        state.fix.max_error_z = root["max_error_z"].asDouble();
    }
    if (root.isMember("sigma_x") && root["sigma_x"].isNumeric()) {
        state.fix.has_sigma = true;
        state.fix.sigma_x = root["sigma_x"].asDouble();
        state.fix.sigma_y = root.get("sigma_y", 0.0).asDouble();
    }
    if (root.isMember("sigma_z") && root["sigma_z"].isNumeric()) {
        state.fix.has_sigma_z = true;
        state.fix.sigma_z = root["sigma_z"].asDouble();
    }
}

bool WebView::start(std::string& error) {
    try {
        std::thread(&WebView::serve, this).detach();
    } catch (const std::exception& ex) {
        error = ex.what();
        return false;
    }
    return true;
}

void WebView::edit(const std::function<void(State&)>& change) {
    std::lock_guard<std::mutex> lock(mutex_);
    change(state_);
}

void WebView::request_record_toggle() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++state_.record_clicks;
}

int WebView::take_record_clicks() {
    std::lock_guard<std::mutex> lock(mutex_);
    const int clicks = state_.record_clicks;
    state_.record_clicks = 0;
    return clicks;
}

void WebView::note_record(bool active, const std::string& dir, const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.recording = active;
    state_.record_dir = dir;
    state_.record_detail = detail;
}

void WebView::request_sound_speed_calibration() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++state_.sound_speed_next;
    state_.sound_speed_queue.push_back(state_.sound_speed_next);
    state_.sound_speed_step = "step1";
    state_.sound_speed_transmitter_id.clear();
    state_.sound_speed_receiver_id.clear();
    state_.sound_speed_samples = 0;
    state_.has_calibrated_speed = false;
    state_.calibrated_speed_mps = 0.0;
    state_.positioning = false;
    state_.sound_speed_calibrate_detail = "已排队";
    state_.sound_speed_calibrate_ms = now_ms();
}

std::vector<int> WebView::take_sound_speed_calibrations() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<int> seqs = state_.sound_speed_queue;
    state_.sound_speed_queue.clear();
    return seqs;
}

void WebView::restore_sound_speed_calibrations(const std::vector<int>& seqs) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.sound_speed_queue.insert(state_.sound_speed_queue.begin(), seqs.begin(), seqs.end());
    state_.sound_speed_calibrate_detail = "待重发";
    state_.sound_speed_calibrate_ms = now_ms();
}

void WebView::note_sound_speed_calibration(int seq, const std::string& step, const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.sound_speed_calibrate_seq = seq;
    state_.sound_speed_step = step;
    state_.sound_speed_calibrate_detail = detail;
    state_.sound_speed_calibrate_ms = now_ms();
}

void WebView::note_sound_speed_pair(int seq, const std::string& transmitter_id, const std::string& receiver_id,
                                    const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.sound_speed_calibrate_seq = seq;
    state_.sound_speed_step = "step2";
    state_.sound_speed_transmitter_id = transmitter_id;
    state_.sound_speed_receiver_id = receiver_id;
    state_.sound_speed_samples = 0;
    state_.has_calibrated_speed = false;
    state_.calibrated_speed_mps = 0.0;
    state_.sound_speed_calibrate_detail = detail;
    state_.sound_speed_calibrate_ms = now_ms();
}

void WebView::note_sound_speed_progress(int samples, const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.sound_speed_samples = samples;
    state_.sound_speed_calibrate_detail = detail;
    state_.sound_speed_calibrate_ms = now_ms();
}

void WebView::note_sound_speed_done(int seq, double speed_mps, int samples, const std::string& detail) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_.sound_speed_calibrate_seq = seq;
    state_.sound_speed_step = "step3";
    state_.sound_speed_samples = samples;
    state_.has_calibrated_speed = true;
    state_.calibrated_speed_mps = speed_mps;
    state_.sound_speed_calibrate_detail = detail;
    state_.sound_speed_calibrate_ms = now_ms();
}

std::string WebView::page_state_json() const {
    return state_json();
}

std::string WebView::state_json() const {
    State state;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state = state_;
    }
    Json::Value root;
    Json::Value mqtt;
    mqtt["connected"] = state.mqtt_connected;
    mqtt["host"] = state.mqtt_host;
    mqtt["port"] = state.mqtt_port;
    mqtt["detail"] = state.mqtt_detail;
    mqtt["mode"] = state.mode;
    mqtt["positioning"] = state.positioning;
    Json::Value record;
    record["active"] = state.recording;
    record["dir"] = state.record_dir;
    record["detail"] = state.record_detail;
    mqtt["record"] = record;
    root["mqtt"] = mqtt;

    Json::Value evaluate;
    evaluate["has"] = state.evaluate.has;
    evaluate["seq"] = state.evaluate.seq;
    evaluate["transmitter_id"] = state.evaluate.transmitter_id;
    evaluate["has_height"] = state.evaluate.has_height;
    evaluate["height"] = state.evaluate.height;
    evaluate["has_sound_speed"] = state.evaluate.has_sound_speed;
    evaluate["sound_speed_mps"] = state.evaluate.sound_speed_mps;
    evaluate["transmitter_state_stale"] = state.evaluate.transmitter_state_stale;
    evaluate["transmitter_info_stale"] = state.evaluate.transmitter_info_stale;
    evaluate["detail"] = state.evaluate.detail;
    evaluate["ms"] = static_cast<Json::Int64>(state.evaluate.ms);
    evaluate["wire"] = wire_json(state.evaluate.wire);
    root["evaluate"] = evaluate;

    Json::Value bases(Json::arrayValue);
    for (const Base& base : state.bases) {
        Json::Value item;
        item["receiver_id"] = base.receiver_id;
        item["name"] = base.name;
        item["base_id"] = base.base_id;
        item["has_base_id"] = base.has_base_id;
        item["confirmed"] = base.confirmed;
        item["has_position"] = base.has_position;
        if (base.has_position) {
            item["position"] = point_json(base.position);
        }
        item["has_range"] = base.has_range;
        item["range"] = base.range;
        item["state_stale"] = base.state_stale;
        item["info_stale"] = base.info_stale;
        item["wire"] = wire_json(base.wire);
        Json::Value dts(Json::arrayValue);
        for (const Base::LinkDt& link : base.dts) {
            Json::Value row;
            row["transmitter_id"] = link.transmitter_id;
            row["dt_us"] = link.dt_us;
            dts.append(row);
        }
        item["dts"] = dts;
        item["has_dt"] = !base.dts.empty();
        item["used"] = base.used;
        bases.append(item);
    }
    root["bases"] = bases;

    Json::Value stations(Json::arrayValue);
    for (const Station& station : state.stations) {
        Json::Value item;
        item["base_id"] = station.base_id;
        item["receiver_id"] = station.receiver_id;
        item["confirmed"] = station.confirmed;
        stations.append(item);
    }
    root["stations"] = stations;

    Json::Value rod;
    rod["has"] = state.rod.has;
    rod["seq"] = state.rod.seq;
    rod["published"] = state.rod.published;
    rod["detail"] = state.rod.detail;
    rod["ms"] = static_cast<Json::Int64>(state.rod.ms);
    Json::Value items(Json::arrayValue);
    for (const RodReading& item : state.rod.items) {
        Json::Value row;
        row["id"] = item.id;
        row["length_m"] = item.length_m;
        row["has_surface"] = item.has_surface;
        if (item.has_surface) {
            row["surface"] = point_json(item.surface);
        }
        row["has_solved"] = item.has_solved;
        row["pitch_deg"] = item.pitch_deg;
        row["roll_deg"] = item.roll_deg;
        row["yaw_deg"] = item.yaw_deg;
        row["has_lever_arm"] = item.has_lever_arm;
        if (item.has_lever_arm) {
            row["lever_arm"] = point_json(Vec3{item.lever_x, item.lever_y, item.lever_z});
        }
        const bool underwater = item.has_surface && item.has_solved;
        row["has_underwater"] = underwater;
        if (underwater) {
            row["underwater"] = point_json(underwater_from_surface(item));
        }
        items.append(row);
    }
    rod["items"] = items;
    root["rod"] = rod;

    Json::Value fix;
    fix["has"] = state.fix.has;
    fix["seq"] = state.fix.seq;
    fix["transmitter_id"] = state.fix.transmitter_id;
    fix["algorithm"] = state.fix.algorithm;
    fix["status"] = state.fix.status;
    fix["message"] = state.fix.message;
    fix["solutions"] = state.fix.solutions;
    Json::Value ids(Json::arrayValue);
    for (int id : state.fix.base_ids) {
        ids.append(id);
    }
    fix["base_ids"] = ids;
    fix["has_height"] = state.fix.has_height;
    fix["height"] = state.fix.height;
    fix["has_point"] = state.fix.has_point;
    if (state.fix.has_point) {
        fix["position"] = point_json(state.fix.point);
    }
    fix["has_combinations"] = state.fix.has_combinations;
    fix["combinations"] = state.fix.combinations;
    fix["succeeded"] = state.fix.succeeded;
    fix["has_max_error"] = state.fix.has_max_error;
    fix["max_error_x"] = state.fix.max_error_x;
    fix["max_error_y"] = state.fix.max_error_y;
    fix["has_max_error_z"] = state.fix.has_max_error_z;
    fix["max_error_z"] = state.fix.max_error_z;
    fix["has_sigma"] = state.fix.has_sigma;
    fix["sigma_x"] = state.fix.sigma_x;
    fix["sigma_y"] = state.fix.sigma_y;
    fix["has_sigma_z"] = state.fix.has_sigma_z;
    fix["sigma_z"] = state.fix.sigma_z;
    fix["detail"] = state.fix.detail;
    fix["ms"] = static_cast<Json::Int64>(state.fix.ms);
    root["fix"] = fix;

    Json::Value ack;
    ack["text"] = state.ack;
    ack["ms"] = static_cast<Json::Int64>(state.ack_ms);
    root["ack"] = ack;

    Json::Value assign;
    Json::Value lines(Json::arrayValue);
    for (const std::string& line : state.assigns) {
        lines.append(line);
    }
    assign["lines"] = lines;
    assign["ms"] = static_cast<Json::Int64>(state.assign_ms);
    root["assign"] = assign;

    Json::Value calibrate;
    calibrate["pending"] = static_cast<int>(state.sound_speed_queue.size());
    calibrate["seq"] = state.sound_speed_calibrate_seq;
    calibrate["step"] = state.sound_speed_step;
    calibrate["transmitter_id"] = state.sound_speed_transmitter_id;
    calibrate["receiver_id"] = state.sound_speed_receiver_id;
    calibrate["samples"] = state.sound_speed_samples;
    calibrate["has_sound_speed"] = state.has_calibrated_speed;
    calibrate["sound_speed_mps"] = state.calibrated_speed_mps;
    calibrate["detail"] = state.sound_speed_calibrate_detail;
    calibrate["session_id"] = state.sound_speed_session_id;
    calibrate["command_seq"] = static_cast<Json::Int64>(state.sound_speed_command_seq);
    calibrate["ms"] = static_cast<Json::Int64>(state.sound_speed_calibrate_ms);
    root["sound_speed_calibrate"] = calibrate;

    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    writer["precision"] = 6;
    writer["precisionType"] = "decimal";
    return Json::writeString(writer, root);
}

void WebView::serve() {
    const std::string html_path = find_html();
    const int first_port = web_port();
    if (html_path.empty()) {
        std::cerr << "找不到 web/index.html，页面暂时打不开\n";
    }
    int listen_fd = -1;
    int port = first_port;
    for (;;) {
        listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd < 0) {
            std::cerr << "网页端口无法创建，2 秒后重试\n";
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        const int yes = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(static_cast<uint16_t>(port));
        ::inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
        if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
            const int saved = errno;
            ::close(listen_fd);
            listen_fd = -1;
            if (saved == EADDRINUSE && port < first_port + 20 && port < 65535) {
                std::cerr << "网页端口 " << port << " 已被占用，改试 " << (port + 1) << '\n';
                ++port;
                continue;
            }
            std::cerr << "网页端口 " << port << " 无法监听，2 秒后重试\n";
            port = first_port;
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        if (::listen(listen_fd, 16) != 0) {
            std::cerr << "网页端口 " << port << " 无法监听，2 秒后重试\n";
            ::close(listen_fd);
            listen_fd = -1;
            std::this_thread::sleep_for(std::chrono::seconds(2));
            continue;
        }
        break;
    }
    std::cout << "web: http://127.0.0.1:" << port << '\n';
    for (;;) {
        const int client = ::accept(listen_fd, nullptr, nullptr);
        if (client < 0) {
            if (errno == EINTR) {
                continue;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        timeval timeout{};
        timeout.tv_sec = 3;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        handle_client(client, html_path, *this);
        ::close(client);
    }
}

}  // namespace sbl
