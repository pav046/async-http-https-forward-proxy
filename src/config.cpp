#include "proxy/config.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace proxy {
namespace {

template <typename T>
T parse_number(std::string_view text, std::string_view option, T minimum, T maximum) {
    T value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        value < minimum || value > maximum) {
        throw std::invalid_argument("invalid value for " + std::string(option) + ": " +
                                    std::string(text));
    }
    return value;
}

std::string_view require_value(int& index, int argc, char* argv[], std::string_view option) {
    if (++index >= argc) {
        throw std::invalid_argument("missing value for " + std::string(option));
    }
    return argv[index];
}

void apply_environment(Config& config) {
    if (const char* value = std::getenv("PROXY_LISTEN_ADDRESS")) {
        config.listen_address = value;
    }
    if (const char* value = std::getenv("PROXY_PORT")) {
        config.port = parse_number<std::uint16_t>(value, "PROXY_PORT", 1, 65535);
    }
    if (const char* value = std::getenv("PROXY_THREADS")) {
        config.threads = parse_number<std::size_t>(value, "PROXY_THREADS", 1, 1024);
    }
    if (const char* value = std::getenv("PROXY_TIMEOUT_SECONDS")) {
        const auto seconds = parse_number<std::int64_t>(value, "PROXY_TIMEOUT_SECONDS", 1, 86400);
        config.timeout = std::chrono::seconds(seconds);
    }
    if (const char* value = std::getenv("PROXY_MAX_BODY_MB")) {
        const auto megabytes = parse_number<std::uint64_t>(value, "PROXY_MAX_BODY_MB", 1, 4096);
        config.max_body_bytes = megabytes * 1024ULL * 1024ULL;
    }
}

}  // namespace

ParseResult parse_config(int argc, char* argv[]) {
    ParseResult result;
    apply_environment(result.config);

    for (int index = 1; index < argc; ++index) {
        const std::string_view option(argv[index]);
        if (option == "--help" || option == "-h") {
            result.show_help = true;
        } else if (option == "--listen-address") {
            result.config.listen_address = require_value(index, argc, argv, option);
        } else if (option == "--port") {
            result.config.port = parse_number<std::uint16_t>(
                require_value(index, argc, argv, option), option, 1, 65535);
        } else if (option == "--threads") {
            result.config.threads = parse_number<std::size_t>(
                require_value(index, argc, argv, option), option, 1, 1024);
        } else if (option == "--timeout") {
            const auto seconds = parse_number<std::int64_t>(
                require_value(index, argc, argv, option), option, 1, 86400);
            result.config.timeout = std::chrono::seconds(seconds);
        } else if (option == "--max-body-mb") {
            const auto megabytes = parse_number<std::uint64_t>(
                require_value(index, argc, argv, option), option, 1, 4096);
            result.config.max_body_bytes = megabytes * 1024ULL * 1024ULL;
        } else {
            throw std::invalid_argument("unknown option: " + std::string(option));
        }
    }

    if (result.config.threads == 0) {
        result.config.threads = std::max(1U, std::thread::hardware_concurrency());
    }
    return result;
}

void print_help(std::ostream& output, const char* executable) {
    output << "Usage: " << executable << " [options]\n\n"
           << "Asynchronous HTTP/HTTPS forward proxy.\n\n"
           << "Options:\n"
           << "  --listen-address ADDRESS  Address to bind (default: 0.0.0.0)\n"
           << "  --port PORT               TCP port (default: 8080)\n"
           << "  --threads COUNT           I/O worker threads (default: CPU count)\n"
           << "  --timeout SECONDS         Inactivity timeout (default: 30)\n"
           << "  --max-body-mb MB          Max buffered HTTP body (default: 64)\n"
           << "  -h, --help                Show this help\n\n"
           << "The same settings are available as PROXY_LISTEN_ADDRESS, PROXY_PORT,\n"
           << "PROXY_THREADS, PROXY_TIMEOUT_SECONDS and PROXY_MAX_BODY_MB.\n";
}

}  // namespace proxy
