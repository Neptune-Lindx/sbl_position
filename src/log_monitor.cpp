#include "sbl/log_monitor.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <streambuf>

namespace sbl {
namespace {

constexpr std::size_t kMaxLines = 400;
constexpr std::size_t kMaxLineChars = 2000;
constexpr const char* kLogDir = "/home/neptune-lindx/src/C/sbl_position/log";

std::mutex g_mutex;
std::vector<LogLine> g_lines;
std::ofstream g_file;

std::string file_stamp() {
    const auto now = std::chrono::system_clock::now();
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()) % 1000;
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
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

void write_file(char byte) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_file.is_open()) {
        return;
    }
    g_file.put(byte);
    if (byte == '\n') {
        g_file.flush();
    }
}

std::int64_t clock_ms() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}

void remember(const std::string& text, bool error) {
    if (text.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    g_lines.push_back(LogLine{clock_ms(), error, text});
    if (g_lines.size() > kMaxLines) {
        g_lines.erase(g_lines.begin(), g_lines.end() - static_cast<std::ptrdiff_t>(kMaxLines));
    }
}

class LineTee : public std::streambuf {
public:
    LineTee(std::streambuf* sink, bool error) : sink_(sink), error_(error) {}

protected:
    int_type overflow(int_type ch) override {
        if (traits_type::eq_int_type(ch, traits_type::eof())) {
            return traits_type::not_eof(ch);
        }
        const char byte = traits_type::to_char_type(ch);
        if (sink_->sputc(byte) == traits_type::eof()) {
            return traits_type::eof();
        }
        take(byte);
        write_file(byte);
        return ch;
    }

    std::streamsize xsputn(const char* data, std::streamsize count) override {
        const std::streamsize wrote = sink_->sputn(data, count);
        const std::streamsize used = wrote > 0 ? wrote : 0;
        for (std::streamsize i = 0; i < used; ++i) {
            take(data[i]);
            write_file(data[i]);
        }
        return wrote;
    }

    int sync() override {
        const int result = sink_->pubsync();
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_file.is_open()) {
            g_file.flush();
        }
        return result;
    }

private:
    void take(char byte) {
        if (byte == '\n') {
            remember(pending_, error_);
            pending_.clear();
            return;
        }
        if (byte != '\r' && pending_.size() < kMaxLineChars) {
            pending_.push_back(byte);
        }
    }

    std::streambuf* sink_;
    bool error_;
    std::string pending_;
};

struct Session {
    LineTee* out{nullptr};
    LineTee* err{nullptr};
    std::streambuf* out_original{nullptr};
    std::streambuf* err_original{nullptr};

    ~Session() {
        if (out_original != nullptr) {
            std::cout.rdbuf(out_original);
        }
        if (err_original != nullptr) {
            std::cerr.rdbuf(err_original);
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        if (g_file.is_open()) {
            g_file.flush();
            g_file.close();
        }
        delete out;
        delete err;
        out = nullptr;
        err = nullptr;
    }
};

Session* g_session = nullptr;

std::string open_log_file() {
    namespace fs = std::filesystem;
    std::error_code code;
    fs::create_directories(kLogDir, code);
    if (code) {
        return {};
    }
    const fs::path path = fs::path(kLogDir) / (file_stamp() + ".log");
    g_file.open(path, std::ios::out | std::ios::binary);
    if (!g_file) {
        return {};
    }
    return path.string();
}

}  // namespace

void stop_and_close(int) {
    std::exit(0);
}

void monitor_stdio() {
    static Session session;
    if (g_session != nullptr) {
        return;
    }
    g_session = &session;
    std::signal(SIGINT, stop_and_close);
    std::signal(SIGTERM, stop_and_close);
    const std::string path = open_log_file();
    session.out_original = std::cout.rdbuf();
    session.err_original = std::cerr.rdbuf();
    session.out = new LineTee(session.out_original, false);
    session.err = new LineTee(session.err_original, true);
    std::cout.rdbuf(session.out);
    std::cerr.rdbuf(session.err);
    if (path.empty()) {
        std::cerr << "log: 无法创建 " << kLogDir << '\n';
        return;
    }
    std::cout << "log: " << path << '\n';
}

std::vector<LogLine> recent_logs() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_lines;
}

}  // namespace sbl
