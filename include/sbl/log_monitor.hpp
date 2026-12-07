#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sbl {

// 终端一行输出。error 为 true 时来自标准错误。
struct LogLine {
    std::int64_t ms{0};
    bool error{false};
    std::string text;
};

// 把标准输出和标准错误按行记下来，原来的终端打印保留。
// 同时写入 log/ 下一个带启动时间的文件。进程退出时关闭这个文件。
void monitor_stdio();

// 最近的日志，旧的在前。超过上限时丢掉最旧的行。
std::vector<LogLine> recent_logs();

}  // namespace sbl
