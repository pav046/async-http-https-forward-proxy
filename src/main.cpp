#include "proxy/config.hpp"
#include "proxy/logger.hpp"
#include "proxy/proxy_server.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/signal_set.hpp>

#include <csignal>
#include <exception>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

int main(int argc, char* argv[]) {
    try {
        const auto parsed = proxy::parse_config(argc, argv);
        if (parsed.show_help) {
            proxy::print_help(std::cout, argv[0]);
            return 0;
        }

        boost::asio::io_context io_context(static_cast<int>(parsed.config.threads));
        auto server = std::make_shared<proxy::ProxyServer>(io_context, parsed.config);
        server->run();

        boost::asio::signal_set signals(io_context, SIGINT, SIGTERM);
        signals.async_wait([server, &io_context](const boost::system::error_code&, int signal) {
            proxy::log_info("received signal " + std::to_string(signal) + ", shutting down");
            server->stop();
            io_context.stop();
        });

        std::vector<std::thread> workers;
        workers.reserve(parsed.config.threads > 0 ? parsed.config.threads - 1 : 0);
        for (std::size_t index = 1; index < parsed.config.threads; ++index) {
            workers.emplace_back([&io_context] { io_context.run(); });
        }
        io_context.run();
        for (auto& worker : workers) {
            worker.join();
        }
        proxy::log_info("proxy stopped");
        return 0;
    } catch (const std::exception& error) {
        proxy::log_error(error.what());
        return 1;
    }
}
