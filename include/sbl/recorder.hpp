#pragma once

#include <string>
#include <unordered_set>

namespace sbl {

// 采集开关打开时，把收到的 MQTT 按基站分目录保存，定位结果写入 robot/。
class Recorder {
public:
    bool active() const { return active_; }
    const std::string& session() const { return session_; }

    bool start(std::string& error);
    void stop();
    void capture(const std::string& topic, const std::string& payload);
    void capture_position(const std::string& payload);

private:
    bool active_{false};
    std::string session_;
    std::unordered_set<std::string> transmitters_;
};

}  // namespace sbl
