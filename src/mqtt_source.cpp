#include "sbl/mqtt_source.hpp"

#include "sbl/node_id.hpp"

#include <json/json.h>

#include <poll.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <sstream>
#include <vector>

namespace sbl {
namespace {

std::string encode_remaining(std::size_t length) {
    std::string out;
    do {
        unsigned char byte = static_cast<unsigned char>(length % 128);
        length /= 128;
        if (length > 0) {
            byte = static_cast<unsigned char>(byte | 0x80);
        }
        out.push_back(static_cast<char>(byte));
    } while (length > 0);
    return out;
}

void append_mqtt_string(std::string& packet, const std::string& text) {
    packet.push_back(static_cast<char>((text.size() >> 8) & 0xff));
    packet.push_back(static_cast<char>(text.size() & 0xff));
    packet += text;
}

bool read_u16(const std::string& body, std::size_t& offset, int& value) {
    if (offset + 2 > body.size()) {
        return false;
    }
    value = (static_cast<unsigned char>(body[offset]) << 8) |
            static_cast<unsigned char>(body[offset + 1]);
    offset += 2;
    return true;
}

const Json::Value* find_result(const Json::Value& root, std::string& error) {
    const Json::Value& results = root["results"];
    if (!results.isArray() || results.empty()) {
        error = "报文没有 results";
        return nullptr;
    }
    const Json::Value* ok_robot = nullptr;
    const Json::Value* ok_any = nullptr;
    const Json::Value* robot_with_ranges = nullptr;
    for (const Json::Value& item : results) {
        if (!item.isObject()) {
            continue;
        }
        const bool ok = item.get("ok", false).asBool();
        const bool is_robot = item.get("role", "").asString() == "robot";
        if (ok && is_robot && ok_robot == nullptr) {
            ok_robot = &item;
        } else if (ok && ok_any == nullptr) {
            ok_any = &item;
        }
        if (is_robot && robot_with_ranges == nullptr && item["ranges"].isArray()) {
            robot_with_ranges = &item;
        }
    }
    if (ok_robot != nullptr) {
        return ok_robot;
    }
    if (ok_any != nullptr) {
        return ok_any;
    }
    // 评估端的 ok 只表示它自己的误差解算成功。三维模式只有两座站时会标失败，斜距仍可给双站用。
    if (robot_with_ranges != nullptr) {
        return robot_with_ranges;
    }
    error = "报文中没有成功的定位结果";
    return nullptr;
}

bool read_base_id(const Json::Value& node, int& base_id, bool& has_base_id, std::string& error) {
    has_base_id = false;
    base_id = 0;
    if (!node.isObject() || !node.isMember("base_id") || node["base_id"].isNull()) {
        return true;
    }
    const Json::Value& value = node["base_id"];
    if (!value.isInt() || value.asInt() <= 0) {
        error = "base_id 无效";
        return false;
    }
    base_id = value.asInt();
    has_base_id = true;
    return true;
}

}  // namespace

MqttSubscriber::~MqttSubscriber() {
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

bool MqttSubscriber::send_all(const unsigned char* data, std::size_t size, std::string& error) {
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t n = ::send(fd_, data + sent, size - sent, 0);
        if (n <= 0) {
            error = "MQTT 发送失败";
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

bool MqttSubscriber::connect(const std::string& host, int port, const std::string& client_id,
                             std::string& error) {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    const std::string port_text = std::to_string(port);
    if (getaddrinfo(host.c_str(), port_text.c_str(), &hints, &result) != 0) {
        error = "无法解析 MQTT 地址: " + host;
        return false;
    }
    int fd = -1;
    for (addrinfo* item = result; item != nullptr; item = item->ai_next) {
        fd = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (::connect(fd, item->ai_addr, item->ai_addrlen) == 0) {
            break;
        }
        ::close(fd);
        fd = -1;
    }
    freeaddrinfo(result);
    if (fd < 0) {
        error = "无法连接 MQTT Broker " + host + ":" + port_text;
        return false;
    }
    fd_ = fd;
    held_.clear();

    std::string variable;
    append_mqtt_string(variable, "MQTT");
    variable.push_back(4);
    variable.push_back(0x02);
    variable.push_back(0);
    variable.push_back(60);
    append_mqtt_string(variable, client_id);
    std::string packet;
    packet.push_back(0x10);
    packet += encode_remaining(variable.size());
    packet += variable;
    std::string body;
    unsigned char header = 0;
    if (!send_all(reinterpret_cast<const unsigned char*>(packet.data()), packet.size(), error) ||
        !read_packet(header, body, error)) {
        return false;
    }
    if (header != 0x20 || body.size() < 2 || static_cast<unsigned char>(body[1]) != 0) {
        error = "MQTT 连接被拒绝";
        return false;
    }
    return true;
}

bool MqttSubscriber::subscribe(const std::string& topic, int qos, std::string& error) {
    if (qos < 0) {
        qos = 0;
    }
    if (qos > 1) {
        qos = 1;
    }
    std::string variable;
    variable.push_back(0);
    variable.push_back(1);
    append_mqtt_string(variable, topic);
    variable.push_back(static_cast<char>(qos));
    std::string packet;
    packet.push_back(static_cast<char>(0x82));
    packet += encode_remaining(variable.size());
    packet += variable;
    if (!send_all(reinterpret_cast<const unsigned char*>(packet.data()), packet.size(), error)) {
        return false;
    }
    unsigned char header = 0;
    std::string body;
    if (!read_packet(header, body, error)) {
        return false;
    }
    if (header != 0x90 || body.size() < 3 || static_cast<unsigned char>(body[2]) > 2) {
        error = "订阅 " + topic + " 失败";
        return false;
    }
    return true;
}

bool MqttSubscriber::publish(const std::string& topic, const std::string& payload, std::string& error) {
    std::string variable;
    append_mqtt_string(variable, topic);
    variable += payload;
    std::string packet;
    packet.push_back(0x30);
    packet += encode_remaining(variable.size());
    packet += variable;
    return send_all(reinterpret_cast<const unsigned char*>(packet.data()), packet.size(), error);
}

bool MqttSubscriber::send_puback(int packet_id, std::string& error) {
    const unsigned char packet[] = {
        0x40,
        0x02,
        static_cast<unsigned char>((packet_id >> 8) & 0xff),
        static_cast<unsigned char>(packet_id & 0xff),
    };
    return send_all(packet, sizeof packet, error);
}

bool MqttSubscriber::take_publish(unsigned char header, const std::string& body, std::string& topic,
                                  std::string& payload, std::string& error) {
    std::size_t offset = 0;
    int topic_length = 0;
    if (!read_u16(body, offset, topic_length) || offset + static_cast<std::size_t>(topic_length) > body.size()) {
        error = "PUBLISH 主题长度非法";
        return false;
    }
    topic.assign(body, offset, static_cast<std::size_t>(topic_length));
    offset += static_cast<std::size_t>(topic_length);
    const int qos = (header >> 1) & 0x03;
    if (qos == 1) {
        int packet_id = 0;
        if (!read_u16(body, offset, packet_id)) {
            error = "PUBLISH 缺少报文标识";
            return false;
        }
        if (!send_puback(packet_id, error)) {
            return false;
        }
    } else if (qos > 1) {
        error = "不支持 QoS 2";
        return false;
    }
    payload.assign(body, offset, std::string::npos);
    return true;
}

bool MqttSubscriber::wait_readable(int timeout_ms, bool& ready, std::string& error) {
    ready = false;
    pollfd watched{};
    watched.fd = fd_;
    watched.events = POLLIN;
    const int result = ::poll(&watched, 1, timeout_ms);
    if (result < 0) {
        if (errno == EINTR) {
            return true;
        }
        error = "MQTT 连接已断开";
        return false;
    }
    if (result == 0) {
        return true;
    }
    if ((watched.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 && (watched.revents & POLLIN) == 0) {
        error = "MQTT 连接已断开";
        return false;
    }
    ready = true;
    return true;
}

bool MqttSubscriber::read_packet(unsigned char& header, std::string& body, std::string& error) {
    unsigned char first = 0;
    if (::recv(fd_, &first, 1, MSG_WAITALL) != 1) {
        error = "MQTT 连接已断开";
        return false;
    }
    header = first;
    std::size_t value = 0;
    int multiplier = 1;
    for (int i = 0; i < 4; ++i) {
        unsigned char byte = 0;
        if (::recv(fd_, &byte, 1, MSG_WAITALL) != 1) {
            error = "MQTT 报文长度不完整";
            return false;
        }
        value += static_cast<std::size_t>(byte & 0x7f) * static_cast<std::size_t>(multiplier);
        if ((byte & 0x80) == 0) {
            break;
        }
        multiplier *= 128;
        if (i == 3) {
            error = "MQTT 剩余长度非法";
            return false;
        }
    }
    body.assign(value, '\0');
    std::size_t got = 0;
    while (got < value) {
        const ssize_t n = ::recv(fd_, body.data() + got, value - got, 0);
        if (n <= 0) {
            error = "MQTT 报文不完整";
            return false;
        }
        got += static_cast<std::size_t>(n);
    }
    return true;
}

bool MqttSubscriber::read_publish(std::string& topic, std::string& payload, std::string& error) {
    if (!held_.empty()) {
        topic = held_.front().topic;
        payload = held_.front().payload;
        held_.pop_front();
        return true;
    }
    for (;;) {
        unsigned char header = 0;
        std::string body;
        if (!read_packet(header, body, error)) {
            return false;
        }
        const unsigned char type = static_cast<unsigned char>(header & 0xf0);
        if (type == 0xc0) {
            const unsigned char pingresp[] = {0xd0, 0x00};
            if (!send_all(pingresp, sizeof pingresp, error)) {
                return false;
            }
            continue;
        }
        if (type != 0x30) {
            continue;
        }
        return take_publish(header, body, topic, payload, error);
    }
}

bool MqttSubscriber::publish_qos1(const std::string& topic, const std::string& payload, std::string& error) {
    const int packet_id = packet_id_;
    packet_id_ = packet_id_ >= 65535 ? 1 : packet_id_ + 1;
    std::string variable;
    append_mqtt_string(variable, topic);
    variable.push_back(static_cast<char>((packet_id >> 8) & 0xff));
    variable.push_back(static_cast<char>(packet_id & 0xff));
    variable += payload;
    std::string packet;
    packet.push_back(0x32);
    packet += encode_remaining(variable.size());
    packet += variable;
    if (!send_all(reinterpret_cast<const unsigned char*>(packet.data()), packet.size(), error)) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline) {
        const int left = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
        bool ready = false;
        if (!wait_readable(left > 0 ? left : 0, ready, error)) {
            return false;
        }
        if (!ready) {
            error = "MQTT 命令没有 PUBACK";
            return false;
        }
        unsigned char header = 0;
        std::string body;
        if (!read_packet(header, body, error)) {
            return false;
        }
        const unsigned char type = static_cast<unsigned char>(header & 0xf0);
        if (type == 0x40 && body.size() >= 2) {
            const int ack_id = (static_cast<unsigned char>(body[0]) << 8) | static_cast<unsigned char>(body[1]);
            if (ack_id == packet_id) {
                return true;
            }
            continue;
        }
        if (type == 0xc0) {
            const unsigned char pingresp[] = {0xd0, 0x00};
            if (!send_all(pingresp, sizeof pingresp, error)) {
                return false;
            }
            continue;
        }
        if (type == 0x30) {
            Held held;
            if (!take_publish(header, body, held.topic, held.payload, error)) {
                return false;
            }
            held_.push_back(std::move(held));
        }
    }
    error = "MQTT 命令没有 PUBACK";
    return false;
}

bool read_evaluate(const std::string& payload, SolveRequest& request, EvaluateFix& fix,
                   std::vector<LayoutReceiver>& receivers, std::string& error) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    Json::Value root;
    std::string parse_error;
    std::istringstream input(payload);
    if (!Json::parseFromStream(builder, input, &root, &parse_error) || !root.isObject()) {
        error = "评估报文不是 JSON 对象";
        return false;
    }
    fix.seq = root.get("seq", 0).asInt();
    const std::string schema = root.get("schema", "").asString();
    if (schema != "sbl.evaluate.v1" && schema != "sbl.evaluate.v2") {
        error = "不支持的 schema: " + schema;
        return false;
    }
    fix.has_sound_speed = false;
    if (root["sound_speed_mps"].isNumeric()) {
        const double speed = root["sound_speed_mps"].asDouble();
        if (std::isfinite(speed)) {
            fix.sound_speed_mps = speed;
            fix.has_sound_speed = true;
        }
    }
    const Json::Value* result = find_result(root, error);
    if (result == nullptr) {
        return false;
    }
    fix.transmitter_id = result->get("transmitter_id", "").asString();
    fix.has_height = false;
    if ((*result)["z"].isNumeric()) {
        fix.height = (*result)["z"].asDouble();
        fix.has_height = true;
    }
    const Json::Value& transmitters = root["layout"]["transmitters"];
    if (!fix.has_height && transmitters.isArray()) {
        for (const Json::Value& transmitter : transmitters) {
            if (transmitter.get("id", "").asString() != fix.transmitter_id || !transmitter["z"].isNumeric()) {
                continue;
            }
            fix.height = transmitter["z"].asDouble();
            fix.has_height = true;
            break;
        }
    }
    if (!fix.has_height) {
        const Json::Value& position = (*result)["position"];
        if (position.isArray() && position.size() >= 3 && position[2].isNumeric()) {
            fix.height = position[2].asDouble();
            fix.has_height = true;
        }
    }
    if (request.stations == StationCount::Two) {
        if (!fix.has_height || !std::isfinite(fix.height)) {
            error = "报文缺少发射信标高度";
            return false;
        }
        request.slant_range.set_mobile_height(fix.height);
    }

    struct SeenRange {
        double range_m{0.0};
        int base_id{0};
        bool has_base_id{false};
    };
    std::vector<std::pair<std::string, SeenRange>> ranges;
    struct SeenDt {
        std::string receiver_id;
        std::string transmitter_id;
        int dt_us{0};
    };
    std::vector<SeenDt> time_diffs;
    if (root["results"].isArray()) {
        for (const Json::Value& item : root["results"]) {
            if (!item.isObject() || !item["ranges"].isArray()) {
                continue;
            }
            const std::string transmitter_id = item.get("transmitter_id", "").asString();
            for (const Json::Value& row : item["ranges"]) {
                if (!row["receiver_id"].isString()) {
                    continue;
                }
                int dt_us = 0;
                if (row["dt"].isIntegral()) {
                    dt_us = row["dt"].asInt();
                } else if (row["dt"].isNumeric() && std::isfinite(row["dt"].asDouble())) {
                    dt_us = static_cast<int>(std::llround(row["dt"].asDouble()));
                } else {
                    continue;
                }
                time_diffs.push_back(SeenDt{row["receiver_id"].asString(), transmitter_id, dt_us});
            }
        }
    }
    const Json::Value& range_rows = (*result)["ranges"];
    if (!range_rows.isArray()) {
        error = "结果缺少 ranges";
        return false;
    }
    for (const Json::Value& row : range_rows) {
        if (!row["receiver_id"].isString()) {
            continue;
        }
        if (!row.get("used", false).asBool() || !row.get("los", false).asBool()) {
            continue;
        }
        if (!row["range_m"].isNumeric()) {
            error = "斜距字段无效";
            return false;
        }
        SeenRange seen;
        seen.range_m = row["range_m"].asDouble();
        if (!read_base_id(row, seen.base_id, seen.has_base_id, error)) {
            return false;
        }
        ranges.emplace_back(row["receiver_id"].asString(), seen);
    }

    const Json::Value& receiver_rows = root["layout"]["receivers"];
    if (!receiver_rows.isArray()) {
        error = "报文缺少 layout.receivers";
        return false;
    }
    receivers.clear();
    for (const Json::Value& receiver : receiver_rows) {
        LayoutReceiver item;
        item.receiver_id = receiver.get("id", "").asString();
        item.name = receiver.get("name", "").asString();
        if (item.receiver_id.empty()) {
            error = "基站缺少 id";
            return false;
        }
        if (!read_base_id(receiver, item.base_id, item.has_base_id, error)) {
            return false;
        }
        if (receiver["x"].isNumeric() && receiver["y"].isNumeric() && receiver["z"].isNumeric()) {
            item.position = Vec3{receiver["x"].asDouble(), receiver["y"].asDouble(), receiver["z"].asDouble()};
            item.has_position = true;
        }
        const auto found = std::find_if(ranges.begin(), ranges.end(),
                                         [&](const std::pair<std::string, SeenRange>& range) {
                                             return range.first == item.receiver_id;
                                         });
        if (found != ranges.end()) {
            if (found->second.has_base_id) {
                if (item.has_base_id && item.base_id != found->second.base_id) {
                    error = "基站 " + item.receiver_id + " 的站号不一致";
                    return false;
                }
                item.base_id = found->second.base_id;
                item.has_base_id = true;
            }
            item.range = found->second.range_m;
            item.has_range = true;
        }
        const auto diff = std::find_if(time_diffs.begin(), time_diffs.end(),
                                        [&](const SeenDt& entry) { return entry.receiver_id == item.receiver_id; });
        if (diff != time_diffs.end()) {
            for (const SeenDt& entry : time_diffs) {
                if (entry.receiver_id == item.receiver_id) {
                    item.dts.push_back(LayoutReceiver::LinkDt{entry.transmitter_id, entry.dt_us});
                }
            }
        }
        receivers.push_back(item);
    }
    return true;
}

bool read_xbox(const std::string& topic, const std::string& payload, XboxInbound& inbound, std::string& error) {
    inbound = XboxInbound{};
    const std::string prefix = "incoming/data/xbox/";
    if (topic.compare(0, prefix.size(), prefix) != 0 || topic.find('/', prefix.size()) != std::string::npos) {
        inbound.kind = XboxKind::Ignore;
        return true;
    }
    const std::string sn = topic.substr(prefix.size());
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    Json::Value root;
    std::string parse_error;
    std::istringstream input(payload);
    if (!Json::parseFromStream(builder, input, &root, &parse_error) || !root.isObject() || !root["group"].isString() ||
        !root["data"].isObject()) {
        inbound.kind = XboxKind::Bad;
        error = "上行报文不是 {time, group, data}";
        return true;
    }
    inbound.group = root["group"].asString();
    const Json::Value& data = root["data"];
    const auto number = [](const Json::Value& node, const char* key, double& value) {
        if (!node.isObject() || !node[key].isNumeric()) {
            return false;
        }
        value = node[key].asDouble();
        return std::isfinite(value);
    };
    if (inbound.group == "xBoxRtkMeasurement") {
        inbound.kind = XboxKind::Measurement;
        XboxDevice& device = inbound.device;
        device.sn = sn;
        device.node_id = business_node_id(data.get("nodeId", "").asString(), sn);
        if (device.node_id.empty()) {
            inbound.kind = XboxKind::Bad;
            error = "测量缺少 nodeId";
            return true;
        }
        if (root["time"].isNumeric() && std::isfinite(root["time"].asDouble())) {
            device.time_ms = static_cast<std::int64_t>(std::llround(root["time"].asDouble()));
        }
        const bool time_valid = !data.isMember("timeValid") || data.get("timeValid", false).asBool();
        double gps_week = 0.0;
        double itow_ms = 0.0;
        if (time_valid && number(data, "gpsWeek", gps_week) && number(data, "itowMs", itow_ms) &&
            !(gps_week == 0.0 && itow_ms == 0.0)) {
            device.time_ms = static_cast<std::int64_t>(std::llround(gps_week)) * 604800000LL +
                             static_cast<std::int64_t>(std::llround(itow_ms));
        }
        if (data["recordId"].isNumeric() && std::isfinite(data["recordId"].asDouble())) {
            device.record_id = static_cast<int>(std::llround(data["recordId"].asDouble()));
        }
        device.robot = node_is_robot(device.node_id);
        const Json::Value& sbl = data["sbl"];
        if (sbl.isObject()) {
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            if (number(sbl, "x", x) && number(sbl, "y", y) && number(sbl, "z", z)) {
                device.underwater = Vec3{x, y, z};
                device.has_underwater = true;
            }
            double height_mm = 0.0;
            if (device.robot && sbl.isMember("knownHeightMm") && number(sbl, "knownHeightMm", height_mm)) {
                device.height_m = height_mm / 1000.0;
                device.has_height = true;
                device.has_known_height = true;
            }
            double depth_mm = 0.0;
            if (number(sbl, "depthMm", depth_mm)) {
                device.has_depth_report = true;
                device.depth_report_m = depth_mm / 1000.0;
                bool usable = depth_mm != 0.0;
                double depth_status = 0.0;
                if (number(sbl, "depthStatus", depth_status)) {
                    const int status = static_cast<int>(std::llround(depth_status));
                    device.has_depth_status = true;
                    device.depth_status = status;
                    usable = status == 2 || status == 3;
                }
                if (usable) {
                    device.depth_m = depth_mm / 1000.0;
                    device.has_depth = true;
                    if (device.robot && !sbl.isMember("knownHeightMm")) {
                        device.height_m = device.depth_m;
                        device.has_height = true;
                    }
                }
            }
            double base_id = 0.0;
            if (number(sbl, "baseId", base_id) && base_id >= 1.0 && std::floor(base_id) == base_id) {
                device.base_id = static_cast<int>(base_id);
                device.has_base_id = true;
            }
            const bool los = !sbl.isMember("los") || sbl.get("los", true).asBool();
            const bool used = sbl.get("used", false).asBool();
            double range_mm = 0.0;
            if (used && los && number(sbl, "rangeMm", range_mm)) {
                device.range_m = range_mm / 1000.0;
                device.has_range = std::isfinite(device.range_m) && device.range_m != 0.0;
            }
            double tof_us = 0.0;
            if (number(sbl, "tofUs", tof_us)) {
                device.tof_us = static_cast<int>(std::llround(tof_us));
                device.has_tof = true;
            }
            double speed_mm_s = 0.0;
            if (number(sbl, "soundSpeedMmS", speed_mm_s)) {
                device.sound_speed_mps = speed_mm_s / 1000.0;
                device.has_sound_speed = true;
            }
            double emitter_ref = 0.0;
            if (number(sbl, "emitterRef", emitter_ref) && emitter_ref >= 1.0) {
                device.emitter_ref = static_cast<int>(std::llround(emitter_ref));
                device.has_emitter_ref = true;
            }
        }
        const Json::Value& rtk = data["rtk"];
        if (rtk.isObject()) {
            if (rtk.isMember("surfaceValid")) {
                device.has_surface_flag = true;
                device.surface_valid = rtk.get("surfaceValid", false).asBool();
            } else if (rtk.isMember("valid")) {
                device.has_surface_flag = true;
                device.surface_valid = rtk.get("valid", false).asBool();
            }
            if (rtk.isMember("geoValid")) {
                device.has_geo_valid = true;
                device.geo_valid = rtk.get("geoValid", false).asBool();
            }
            double fix_quality = 0.0;
            if (number(rtk, "fixQuality", fix_quality)) {
                device.has_fix_quality = true;
                device.fix_quality = static_cast<int>(std::llround(fix_quality));
            }
            const Json::Value& baseline = rtk["baseline"].isObject() ? rtk["baseline"] : rtk;
            if (rtk["baseline"].isObject() || rtk.isMember("solStatus") || rtk.isMember("posType")) {
                device.has_baseline = true;
                device.baseline_valid = rtk["baseline"].isObject() ? baseline.get("valid", false).asBool() : true;
                device.sol_status = baseline.get("solStatus", "").asString();
                device.pos_type = baseline.get("posType", "").asString();
            }
            const bool surface_ok = rtk.isMember("surfaceValid") ? rtk.get("surfaceValid", false).asBool()
                                                                  : rtk.get("valid", false).asBool();
            double x = 0.0;
            double y = 0.0;
            double z = 0.0;
            if (surface_ok && number(rtk, "x", x) && number(rtk, "y", y) && number(rtk, "z", z)) {
                device.surface = Vec3{x, y, z};
                device.has_surface = true;
            }
        }
        const auto read_attitude = [&](const Json::Value& node, bool honor_valid) {
            if (!node.isObject()) {
                return false;
            }
            if (honor_valid && node.isMember("attitudeValid") && !node.get("attitudeValid", false).asBool()) {
                return true;
            }
            double roll = 0.0;
            double pitch = 0.0;
            double yaw = 0.0;
            if (!number(node, "rollDeg", roll) || !number(node, "pitchDeg", pitch) || !number(node, "yawDeg", yaw)) {
                return false;
            }
            device.roll_deg = roll;
            device.pitch_deg = pitch;
            device.yaw_deg = yaw;
            device.has_attitude = true;
            return true;
        };
        if (data.isMember("ahrs") && data["ahrs"].isObject() && data["ahrs"].isMember("attitudeValid")) {
            device.has_attitude_flag = true;
            device.attitude_valid = data["ahrs"].get("attitudeValid", false).asBool();
        }
        double yaw_aiding = 0.0;
        if (data["ahrs"].isObject() && number(data["ahrs"], "yawAidingState", yaw_aiding)) {
            device.has_yaw_aiding = true;
            device.yaw_aiding_state = static_cast<int>(std::llround(yaw_aiding));
        }
        const Json::Value& heading = data["heading"];
        if (heading.isObject()) {
            device.has_heading_obs = number(heading, "deg", device.heading_deg);
            device.heading_obs_valid = device.has_heading_obs && heading.get("valid", true).asBool();
            device.heading_solution = heading.get("solutionType", "").asString();
        }
        if (!data.isMember("ahrs") || !read_attitude(data["ahrs"], true)) {
            if (read_attitude(data["imu"], false)) {
                device.has_attitude_flag = true;
                device.attitude_valid = true;
            }
        } else if (!device.has_attitude_flag && device.has_attitude) {
            device.has_attitude_flag = true;
            device.attitude_valid = true;
        }
        const Json::Value& mount = data["mount"];
        double length_m = 0.0;
        if (number(mount, "lengthM", length_m) && length_m > 0.0) {
            device.length_m = length_m;
        }
        double lever_x = 0.0;
        double lever_y = 0.0;
        double lever_z = 0.0;
        if (number(mount, "leverArmX", lever_x) && number(mount, "leverArmY", lever_y) &&
            number(mount, "leverArmZ", lever_z)) {
            device.lever_x = lever_x;
            device.lever_y = lever_y;
            device.lever_z = lever_z;
            device.has_lever_arm = true;
        }
        device.has_measurement = true;
        device.session_id = data.get("sessionId", "").asString();
        if (data.isMember("timeValid")) {
            device.has_time_valid = true;
            device.time_valid = data.get("timeValid", false).asBool();
        }
        if (data.isMember("valid")) {
            device.has_measurement_valid = true;
            device.measurement_valid = data.get("valid", false).asBool();
        }
        device.measurement_reason = data.get("reason", "").asString();
        return true;
    }
    if (inbound.group == "xBoxRtkCommandResult") {
        inbound.kind = XboxKind::CommandResult;
        inbound.sn = sn;
        inbound.node_id = business_node_id(data.get("nodeId", "").asString(), sn);
        inbound.command = data.get("command", "").asString();
        inbound.cmd_id = data.get("cmdId", "").asString();
        inbound.reason = data.get("reason", "").asString();
        if (data["result"].isNumeric() && std::isfinite(data["result"].asDouble())) {
            inbound.result = static_cast<int>(std::llround(data["result"].asDouble()));
        } else {
            inbound.kind = XboxKind::Bad;
            error = "命令结果缺少 result";
        }
        return true;
    }
    if (inbound.group == "xBoxRtkState") {
        inbound.kind = XboxKind::State;
        inbound.sn = sn;
        inbound.node_id = business_node_id(data.get("nodeId", "").asString(), sn);
        inbound.sync_required = data.get("syncRequired", false).asBool();
        inbound.sync_token = data.get("syncToken", "").asString();
        const Json::Value& sbl = data["sbl"];
        if (sbl.isObject()) {
            if (sbl["bootId"].isUInt64()) {
                inbound.boot_id = sbl["bootId"].asString();
            }
            double session_state = 0.0;
            if (number(sbl, "sessionState", session_state)) {
                inbound.has_session_state = true;
                inbound.session_state = static_cast<int>(std::llround(session_state));
            }
            double active_role = 0.0;
            if (number(sbl, "activeRole", active_role)) {
                inbound.has_active_role = true;
                inbound.active_role = static_cast<int>(std::llround(active_role));
            }
        }
        double heading_state = 0.0;
        if (number(data, "headingState", heading_state)) {
            inbound.has_heading_state = true;
            inbound.heading_state = static_cast<int>(std::llround(heading_state));
        }
        return true;
    }
    if (inbound.group == "xBoxRtkInfo") {
        inbound.kind = XboxKind::Info;
        inbound.sn = sn;
        std::string named = data.get("xBoxRtkNodeId", "").asString();
        if (named.empty()) {
            named = data.get("nodeId", "").asString();
        }
        inbound.node_id = business_node_id(named, sn);
        return true;
    }
    if (inbound.group != "xBoxRtkData" && inbound.group != "xBoxRtkTxEvent") {
        error = "未知 group: " + inbound.group;
    }
    inbound.kind = XboxKind::Ignore;
    return true;
}

}  // namespace sbl
