#pragma once

#include <mutex>
#include <string_view>

namespace proxy {

enum class LogLevel { info, warning, error };

class Logger {
public:
    static Logger& instance();
    void log(LogLevel level, std::string_view message);

private:
    std::mutex mutex_;
};

void log_info(std::string_view message);
void log_warning(std::string_view message);
void log_error(std::string_view message);

}  // namespace proxy

