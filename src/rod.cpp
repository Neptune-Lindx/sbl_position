#include "sbl/rod.hpp"

#include <json/json.h>

#include <cmath>
#include <random>
#include <sstream>

namespace sbl {
namespace {

constexpr double kDegToRad = 0.017453292519943295;

Vec3 rod_arm(double yaw_deg, double pitch_deg, double roll_deg, double length_m) {
    const double heading = yaw_deg * kDegToRad;
    const double pitch = pitch_deg * kDegToRad;
    const double roll = roll_deg * kDegToRad;
    const double cos_heading = std::cos(heading);
    const double sin_heading = std::sin(heading);
    const double cos_pitch = std::cos(pitch);
    const double sin_pitch = std::sin(pitch);
    const double cos_roll = std::cos(roll);
    const double sin_roll = std::sin(roll);
    return Vec3{
        length_m * (cos_heading * sin_roll + sin_heading * sin_pitch * cos_roll),
        length_m * (-sin_heading * sin_roll + cos_heading * sin_pitch * cos_roll),
        length_m * (-cos_pitch * cos_roll),
    };
}

bool read_xyz(const Json::Value& node, Vec3& point) {
    if (!node.isObject() || !node["x"].isNumeric() || !node["y"].isNumeric() || !node["z"].isNumeric()) {
        return false;
    }
    point = Vec3{node["x"].asDouble(), node["y"].asDouble(), node["z"].asDouble()};
    return true;
}

}  // namespace

bool read_one_rod(const Json::Value& row, RodReading& rod, std::string& error) {
    rod = RodReading{};
    rod.id = row.get("id", "").asString();
    if (rod.id.empty() || !row["length_m"].isNumeric()) {
        error = "连杆 id 或杆长无效";
        return false;
    }
    rod.length_m = row["length_m"].asDouble();
    if (row.isMember("surface") && !row["surface"].isNull()) {
        if (!read_xyz(row["surface"], rod.surface)) {
            error = "连杆 " + rod.id + " 出水端坐标无效";
            return false;
        }
        rod.has_surface = true;
    }
    const Json::Value& solved = row["solved"];
    if (row.isMember("solved") && !solved.isNull()) {
        if (!solved.isObject() || !solved["pitch_deg"].isNumeric() || !solved["roll_deg"].isNumeric() ||
            !solved["yaw_deg"].isNumeric()) {
            error = "连杆 " + rod.id + " 姿态无效";
            return false;
        }
        rod.pitch_deg = solved["pitch_deg"].asDouble();
        rod.roll_deg = solved["roll_deg"].asDouble();
        rod.yaw_deg = solved["yaw_deg"].asDouble();
        rod.has_solved = true;
    }
    if (row.isMember("dt") && !row["dt"].isNull() && row["dt"].isNumeric()) {
        const double value = row["dt"].asDouble();
        if (std::isfinite(value)) {
            rod.dt_us = static_cast<int>(std::llround(value));
            rod.has_dt = true;
        }
    }
    return true;
}

bool read_rods(const std::string& payload, int& seq, std::vector<RodReading>& rods, bool& snapshot, std::string& error) {
    Json::CharReaderBuilder builder;
    builder["collectComments"] = false;
    Json::Value root;
    std::string parse_error;
    std::istringstream input(payload);
    if (!Json::parseFromStream(builder, input, &root, &parse_error) || !root.isObject()) {
        error = "连杆报文不是 JSON 对象";
        return false;
    }
    seq = root.get("seq", 0).asInt();
    rods.clear();
    if (root.get("schema", "").asString() == "sbl.rod.v1") {
        snapshot = true;
        const Json::Value& rows = root["rods"];
        if (!rows.isArray()) {
            error = "连杆报文缺少 rods";
            return false;
        }
        for (const Json::Value& row : rows) {
            RodReading rod;
            if (!read_one_rod(row, rod, error)) {
                return false;
            }
            rods.push_back(rod);
        }
        return true;
    }
    if (root.isMember("id") && root.isMember("length_m") && root.isMember("surface") && root.isMember("solved")) {
        snapshot = false;
        RodReading rod;
        if (!read_one_rod(root, rod, error)) {
            return false;
        }
        rods.push_back(rod);
        return true;
    }
    error = "不支持的连杆 schema";
    return false;
}

bool choose_sound_speed_pair(const std::vector<RodReading>& rods, std::string& transmitter_id, std::string& receiver_id) {
    struct End {
        std::string id;
        Vec3 point;
    };
    std::vector<End> ends;
    for (const RodReading& rod : rods) {
        if (rod.id.empty() || !rod.has_surface || !rod.has_solved) {
            continue;
        }
        ends.push_back(End{rod.id, underwater_from_surface(rod)});
    }
    if (ends.size() < 2) {
        return false;
    }
    std::size_t first = 0;
    std::size_t second = 1;
    if (ends.size() > 2) {
        double best = -1.0;
        for (std::size_t i = 0; i < ends.size(); ++i) {
            for (std::size_t j = i + 1; j < ends.size(); ++j) {
                const double dx = ends[i].point.x - ends[j].point.x;
                const double dy = ends[i].point.y - ends[j].point.y;
                const double dz = ends[i].point.z - ends[j].point.z;
                const double distance2 = dx * dx + dy * dy + dz * dz;
                if (distance2 > best) {
                    best = distance2;
                    first = i;
                    second = j;
                }
            }
        }
    }
    std::mt19937 rng{std::random_device{}()};
    if (std::uniform_int_distribution<int>(0, 1)(rng) == 0) {
        transmitter_id = ends[first].id;
        receiver_id = ends[second].id;
    } else {
        transmitter_id = ends[second].id;
        receiver_id = ends[first].id;
    }
    return true;
}

bool sound_speed_from_pair(const RodReading& transmitter, const RodReading& receiver, double& distance_m, double& speed_mps) {
    if (!transmitter.has_surface || !transmitter.has_solved || !receiver.has_surface || !receiver.has_solved ||
        !receiver.has_dt || receiver.dt_us <= 0) {
        return false;
    }
    const Vec3 start = underwater_from_surface(transmitter);
    const Vec3 end = underwater_from_surface(receiver);
    const double dx = start.x - end.x;
    const double dy = start.y - end.y;
    const double dz = start.z - end.z;
    const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double speed = distance * 1.0e6 / static_cast<double>(receiver.dt_us);
    if (!std::isfinite(distance) || distance <= 0.0 || !std::isfinite(speed) || speed <= 0.0) {
        return false;
    }
    distance_m = distance;
    speed_mps = speed;
    return true;
}

Vec3 underwater_from_surface(const RodReading& rod) {
    const Vec3 arm = rod_arm(rod.yaw_deg, rod.pitch_deg, rod.roll_deg, rod.length_m);
    return Vec3{rod.surface.x + arm.x, rod.surface.y + arm.y, rod.surface.z + arm.z};
}

bool rod_position_message(int seq, const std::vector<RodReading>& rods, std::string& payload) {
    Json::Value bases(Json::arrayValue);
    for (const RodReading& rod : rods) {
        if ((rod.id != "rx-1" && rod.id != "rx-3") || !rod.has_surface || !rod.has_solved) {
            continue;
        }
        const Vec3 point = underwater_from_surface(rod);
        Json::Value item;
        item["id"] = rod.id;
        item["x"] = point.x;
        item["y"] = point.y;
        item["z"] = point.z;
        bases.append(item);
    }
    if (bases.empty()) {
        return false;
    }
    Json::Value root;
    root["schema"] = "sbl.rod_position.v1";
    root["seq"] = seq;
    root["bases"] = bases;
    Json::StreamWriterBuilder builder;
    builder["indentation"] = "";
    builder["precision"] = 6;
    builder["precisionType"] = "decimal";
    payload = Json::writeString(builder, root);
    return true;
}

}  // namespace sbl
