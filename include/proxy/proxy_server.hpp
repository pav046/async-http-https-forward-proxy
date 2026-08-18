#pragma once

#include "proxy/config.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <memory>

namespace proxy {

class ProxyServer : public std::enable_shared_from_this<ProxyServer> {
public:
    ProxyServer(boost::asio::io_context& io_context, const Config& config);
    void run();
    void stop();

private:
    void accept();

    boost::asio::io_context& io_context_;
    boost::asio::ip::tcp::acceptor acceptor_;
    Config config_;
};

}  // namespace proxy

