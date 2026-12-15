#include "sbl/rod.hpp"

#include "sbl/node_id.hpp"

#include <json/json.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <sstream>

namespace sbl {
namespace {

constexpr double kDegToRad = 0.017453292519943295;

Vec3 rotate_body_to_ship(double yaw_deg, double pitch_deg, double roll_deg, const Vec3& body) {
    const double heading = yaw_deg * kDegToRad;
    const double pitch = pitch_deg * kDegToRad;
    const double roll = roll_deg * kDegToRad;
    const double x1 = std::cos(roll) * body.x - std::sin(roll) * body.z;
    const double y1 = body.y;
    const double z1 = std::sin(roll) * body.x + std::cos(roll) * body.z;
    const double y2 = std::cos(pitch) * y1 - std::sin(pitch) * z1;
    const double z2 = std::sin(pitch) * y1 + std::cos(pitch) * z1;
    return Vec3{
        std::cos(heading) * x1 + std::sin(heading) * y2,
        -std::sin(heading) * x1 + std::cos(heading) * y2,
        z2,
    };
}

Vec3 body_lever_arm(const RodReading& rod) {
    if (rod.has_lever_arm) {
        const double norm2 = rod.lever_x * rod.lever_x + rod.lever_y * rod.lever_y + rod.lever_z * rod.lever_z;
        if (std::isfinite(norm2) && norm2 > 0.0) {
            return Vec3{rod.lever_x, rod.lever_y, rod.lever_z};
        }
    }
    return Vec3{0.0, 0.0, -rod.length_m};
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

bool sound_speed_candidate(const RodReading& rod) {
    const Vec3 arm = body_lever_arm(rod);
    const double norm2 = arm.x * arm.x + arm.y * arm.y + arm.z * arm.z;
    if (!rod.has_surface || !rod.has_solved || !std::isfinite(norm2) || !(norm2 > 0.0)) {
        return false;
    }
    return node_is_receiver_rod(rod.id);
}

bool choose_sound_speed_pair(const std::vector<RodReading>& rods, std::string& transmitter_id, std::string& receiver_id) {
    struct End {
        std::string id;
        Vec3 point;
    };
    std::vector<End> ends;
    for (const RodReading& rod : rods) {
        if (!sound_speed_candidate(rod)) {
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

std::vector<SoundSpeedDirection> sound_speed_directions(const std::vector<RodReading>& rods) {
    std::vector<std::string> ids;
    for (const RodReading& rod : rods) {
        if (!sound_speed_candidate(rod)) {
            continue;
        }
        if (std::find(ids.begin(), ids.end(), rod.id) == ids.end()) {
            ids.push_back(rod.id);
        }
    }
    std::sort(ids.begin(), ids.end());
    std::vector<SoundSpeedDirection> directions;
    for (const std::string& transmitter : ids) {
        for (const std::string& receiver : ids) {
            if (transmitter == receiver) {
                continue;
            }
            directions.push_back(SoundSpeedDirection{transmitter, receiver});
        }
    }
    return directions;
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
    const Vec3 arm = rotate_body_to_ship(rod.yaw_deg, rod.pitch_deg, rod.roll_deg, body_lever_arm(rod));
    return Vec3{rod.surface.x + arm.x, rod.surface.y + arm.y, rod.surface.z + arm.z};
}

bool rod_position_message(int seq, const std::vector<RodReading>& rods, std::string& payload) {
    Json::Value bases(Json::arrayValue);
    for (const RodReading& rod : rods) {
        if (!rod.has_surface || !rod.has_solved) {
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
