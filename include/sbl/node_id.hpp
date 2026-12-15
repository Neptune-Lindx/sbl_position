#pragma once

#include <string>

namespace sbl {

// 业务 nodeId 是短名，例如 rx-1。话题 {SN} 是 xbox- 加这个短名。
// 角色判断去掉一层 xbox- 前缀，所以 xbox-rx-1 和 rx-1 是同一种杆。
inline std::string node_role(std::string id) {
    for (char& ch : id) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    const std::string prefix = "xbox-";
    if (id.size() > prefix.size() && id.compare(0, prefix.size(), prefix) == 0) {
        return id.substr(prefix.size());
    }
    return id;
}

inline bool node_is_robot(const std::string& id) {
    const std::string role = node_role(id);
    return role.size() >= 3 && role.compare(0, 3, "tx-") == 0;
}

// 报文里的业务身份。V1.0 的 nodeId 是短名。旧仿真把 {SN} 填进 nodeId，这时改回短名。
inline std::string business_node_id(const std::string& node_id, const std::string& sn) {
    if (!node_id.empty()) {
        if (!sn.empty() && node_id == sn) {
            const std::string role = node_role(node_id);
            if (!role.empty()) {
                return role;
            }
        }
        return node_id;
    }
    if (!sn.empty()) {
        const std::string role = node_role(sn);
        return role.empty() ? sn : role;
    }
    return {};
}

// 接收杆：rx- 加正整数，不允许前导 0。xbox-rx-1 与 rx-1 都算。
inline bool node_is_receiver_rod(const std::string& id) {
    const std::string role = node_role(id);
    if (role.size() < 4 || role.compare(0, 3, "rx-") != 0 || role[3] == '0') {
        return false;
    }
    for (std::size_t i = 3; i < role.size(); ++i) {
        if (role[i] < '0' || role[i] > '9') {
            return false;
        }
    }
    return true;
}

}  // namespace sbl
