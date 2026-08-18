#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>

namespace proxy {

struct Config {
    std::string listen_address{"0.0.0.0"};
    std::uint16_t port{8080};
    std::size_t threads{0};
    std::chrono::seconds timeout{30};
    std::uint64_t max_body_bytes{64ULL * 1024ULL * 1024ULL};
};

struct ParseResult {
    Config config;
    bool show_help{false};
};

ParseResult parse_config(int argc, char* argv[]);
void print_help(std::ostream& output, const char* executable);

}  // namespace proxy

