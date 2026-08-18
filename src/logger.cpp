#include "proxy/logger.hpp"

#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace proxy {

Logger& Logger::instance() {
    static Logger logger;
    return logger;
}

void Logger::log(LogLevel level, std::string_view message) {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm local_time{};
#ifdef _WIN32
    localtime_s(&local_time, &time);
#else
    localtime_r(&time, &local_time);
#endif

    const char* label = "INFO";
    if (level == LogLevel::warning) {
        label = "WARN";
    } else if (level == LogLevel::error) {
        label = "ERROR";
    }

    std::lock_guard lock(mutex_);
    std::clog << std::put_time(&local_time, "%Y-%m-%dT%H:%M:%S") << ' ' << label << ' '
              << message << '\n';
}

void log_info(std::string_view message) { Logger::instance().log(LogLevel::info, message); }
void log_warning(std::string_view message) { Logger::instance().log(LogLevel::warning, message); }
void log_error(std::string_view message) { Logger::instance().log(LogLevel::error, message); }

}  // namespace proxy

