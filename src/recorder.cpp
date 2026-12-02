#include "sbl/recorder.hpp"

#include <json/json.h>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_set>

namespace sbl {
namespace {

namespace fs = std::filesystem;

std::string stamp_now() {
    using clock = std::chrono::system_clock;
    const auto now = clock::now();
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t seconds = clock::to_time_t(now);
    std::tm local {};
    localtime_r(&seconds, &local);
    char text[32];
    if (std::strftime(text, sizeof(text), "%Y%m%d_%H%M%S", &local) == 0) {
        return "00000000_000000_000";
    }
    std::ostringstream out;
    out << text << '_' << std::setw(3) << std::setfill('0') << millis.count();
    return out.str();
}

std::string folder_name(const std::string& id) {
    std::string name;
    name.reserve(id.size());
    for (unsigned char ch : id) {
        if (ch == '/' || ch == '\\') {
            name.push_back('_');
        } else {
            name.push_back(static_cast<char>(ch));
        }
    }
    if (name.empty() || name == "." || name == "..") {
        return "unknown";
    }
    return name;
}

std::string compact_json(const Json::Value& value) {
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "";
    writer["precision"] = 6;
    writer["precisionType"] = "decimal";
    return Json::writeString(writer, value);
}

bool write_text(const fs::path& path, const std::string& body, std::string& error) {
    std::error_code code;
    fs::create_directories(path.parent_path(), code);
    if (code) {
        error = "无法创建目录 " + path.parent_path().string();
        return false;
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        error = "无法写入 " + path.string();
        return false;
    }
    out << body;
    if (!body.empty() && body.back() != '\n') {
        out << '\n';
    }
    if (!out) {
        error = "写入失败 " + path.string();
        return false;
    }
    return true;
}

fs::path unique_file(const fs::path& dir, const std::string& stamp, const std::string& kind) {
    fs::path path = dir / (stamp + "_" + kind + ".json");
    int extra = 2;
    while (fs::exists(path)) {
        path = dir / (stamp + "_" + kind + "_" + std::to_string(extra) + ".json");
        ++extra;
    }
    return path;
}

bool parse_object(const std::string& payload, Json::Value& root) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    std::string error;
    std::istringstream input(payload);
    return Json::parseFromStream(builder, input, &root, &error) && root.isObject();
}

std::string device_id(const std::string& topic, const Json::Value& data) {
    if (data.isObject()) {
        const std::string node = data.get("nodeId", "").asString();
        if (!node.empty()) {
            return node;
        }
        const std::string registered = data.get("xBoxRtkNodeId", "").asString();
        if (!registered.empty()) {
            return registered;
        }
    }
    const std::string prefix = "incoming/data/xbox/";
    if (topic.compare(0, prefix.size(), prefix) != 0) {
        return "";
    }
    const std::string sn = topic.substr(prefix.size());
    if (sn.compare(0, 5, "xbox-") == 0 && sn.size() > 5) {
        return sn.substr(5);
    }
    return sn;
}

}  // namespace

bool Recorder::start(std::string& error) {
    const std::string stamp = stamp_now().substr(0, 15);
    const fs::path dir = fs::path("record") / stamp;
    std::error_code code;
    fs::create_directories(dir, code);
    if (code) {
        error = "无法创建采集目录 " + dir.string();
        return false;
    }
    std::error_code canon_error;
    fs::path stored = fs::weakly_canonical(dir, canon_error);
    if (canon_error) {
        stored = fs::absolute(dir);
    }
    session_ = stored.lexically_normal().string();
    transmitters_.clear();
    active_ = true;
    return true;
}

void Recorder::stop() {
    active_ = false;
}

void Recorder::capture(const std::string& topic, const std::string& payload) {
    if (!active_) {
        return;
    }
    Json::Value root;
    std::string error;
    if (!parse_object(payload, root)) {
        const fs::path path = unique_file(fs::path(session_) / "unknown", stamp_now(), "raw");
        write_text(path, payload, error);
        return;
    }
    const std::string stamp = stamp_now();
    const std::string group = root.get("group", "").asString();
    if (group.empty() || !root["data"].isObject()) {
        write_text(unique_file(fs::path(session_) / "unknown", stamp, "raw"), payload, error);
        return;
    }
    const std::string id = device_id(topic, root["data"]);
    const bool robot = id.compare(0, 3, "tx-") == 0;
    if (robot) {
        transmitters_.insert(id);
    }
    const fs::path dir = fs::path(session_) / (id.empty() ? "unknown" : robot ? "robot" : folder_name(id));
    std::string kind = "raw";
    if (group == "xBoxRtkMeasurement") {
        kind = "measurement";
    } else if (group == "xBoxRtkCommandResult") {
        kind = "command_result";
    } else if (group == "xBoxRtkInfo") {
        kind = "info";
    } else if (group == "xBoxRtkState") {
        kind = "state";
    } else if (group == "xBoxRtkTxEvent") {
        kind = "tx_event";
    } else if (group == "xBoxRtkData") {
        kind = "data";
    }
    Json::Value saved = root;
    saved["topic"] = topic;
    write_text(unique_file(dir, stamp, kind), compact_json(saved), error);
}

void Recorder::capture_position(const std::string& payload) {
    if (!active_) {
        return;
    }
    std::string error;
    const fs::path path = unique_file(fs::path(session_) / "robot", stamp_now(), "position");
    write_text(path, payload, error);
}

}  // namespace sbl
