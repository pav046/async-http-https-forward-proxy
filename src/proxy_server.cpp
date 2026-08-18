#include "proxy/proxy_server.hpp"

#include "proxy/logger.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include <array>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace proxy {
namespace {

namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = net::ip::tcp;
using Request = http::request<http::dynamic_body>;
using Response = http::response<http::dynamic_body>;

struct Destination {
    std::string host;
    std::string port;
    std::string target;
};

std::string endpoint_text(const tcp::socket& socket) {
    boost::system::error_code error;
    const auto endpoint = socket.remote_endpoint(error);
    if (error) {
        return "unknown";
    }
    return endpoint.address().to_string() + ':' + std::to_string(endpoint.port());
}

std::string lowercase(std::string_view value) {
    std::string result(value);
    for (char& character : result) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return result;
}

std::string trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.remove_suffix(1);
    }
    return std::string(value);
}

std::optional<Destination> parse_authority(std::string_view authority,
                                           std::string_view default_port) {
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        return std::nullopt;
    }

    Destination destination;
    destination.port = std::string(default_port);
    if (authority.front() == '[') {
        const auto closing_bracket = authority.find(']');
        if (closing_bracket == std::string_view::npos || closing_bracket == 1) {
            return std::nullopt;
        }
        destination.host = std::string(authority.substr(1, closing_bracket - 1));
        const auto suffix = authority.substr(closing_bracket + 1);
        if (!suffix.empty()) {
            if (suffix.front() != ':' || suffix.size() == 1) {
                return std::nullopt;
            }
            destination.port = std::string(suffix.substr(1));
        }
    } else {
        const auto colon = authority.rfind(':');
        if (colon != std::string_view::npos) {
            if (authority.find(':') != colon || colon == 0 || colon + 1 == authority.size()) {
                return std::nullopt;
            }
            destination.host = std::string(authority.substr(0, colon));
            destination.port = std::string(authority.substr(colon + 1));
        } else {
            destination.host = std::string(authority);
        }
    }

    if (destination.host.empty() || destination.port.empty()) {
        return std::nullopt;
    }
    unsigned port = 0;
    for (const char character : destination.port) {
        if (!std::isdigit(static_cast<unsigned char>(character))) {
            return std::nullopt;
        }
        port = port * 10U + static_cast<unsigned>(character - '0');
        if (port > 65535U) {
            return std::nullopt;
        }
    }
    if (port == 0) {
        return std::nullopt;
    }
    return destination;
}

std::optional<Destination> destination_for_http(const Request& request,
                                                 std::string& error_message) {
    const std::string raw_target(request.target());
    const std::string lowered = lowercase(raw_target);
    if (lowered.starts_with("https://")) {
        error_message = "HTTPS URLs must use the CONNECT method";
        return std::nullopt;
    }

    if (lowered.starts_with("http://")) {
        const std::size_t authority_start = 7;
        const auto path_start = raw_target.find_first_of("/?", authority_start);
        const auto authority = std::string_view(raw_target).substr(
            authority_start,
            path_start == std::string::npos ? std::string::npos : path_start - authority_start);
        auto destination = parse_authority(authority, "80");
        if (!destination) {
            error_message = "invalid absolute HTTP target";
            return std::nullopt;
        }
        if (path_start == std::string::npos) {
            destination->target = "/";
        } else if (raw_target[path_start] == '?') {
            destination->target = '/' + raw_target.substr(path_start);
        } else {
            destination->target = raw_target.substr(path_start);
        }
        return destination;
    }

    const auto host = request.find(http::field::host);
    if (host == request.end()) {
        error_message = "missing Host header";
        return std::nullopt;
    }
    auto destination = parse_authority(trim(host->value()), "80");
    if (!destination) {
        error_message = "invalid Host header";
        return std::nullopt;
    }
    destination->target = raw_target.empty() ? "/" : raw_target;
    return destination;
}

std::string host_header_for(const Destination& destination) {
    std::string value;
    if (destination.host.find(':') != std::string::npos) {
        value = '[' + destination.host + ']';
    } else {
        value = destination.host;
    }
    if (destination.port != "80") {
        value += ':' + destination.port;
    }
    return value;
}

template <typename Message>
void remove_hop_by_hop_headers(Message& message, bool remove_framing) {
    std::vector<std::string> connection_headers;
    const auto connection = message.find(http::field::connection);
    if (connection != message.end()) {
        std::string_view value = connection->value();
        while (!value.empty()) {
            const auto comma = value.find(',');
            const auto token = trim(value.substr(0, comma));
            if (!token.empty()) {
                connection_headers.push_back(token);
            }
            if (comma == std::string_view::npos) {
                break;
            }
            value.remove_prefix(comma + 1);
        }
    }

    message.erase(http::field::connection);
    message.erase(http::field::keep_alive);
    message.erase(http::field::proxy_authenticate);
    message.erase(http::field::proxy_authorization);
    message.erase(http::field::te);
    message.erase(http::field::trailer);
    message.erase(http::field::upgrade);
    message.erase("Proxy-Connection");
    for (const auto& name : connection_headers) {
        message.erase(name);
    }
    if (remove_framing) {
        message.erase(http::field::transfer_encoding);
        message.erase(http::field::content_length);
    }
}

class Tunnel : public std::enable_shared_from_this<Tunnel> {
public:
    Tunnel(beast::tcp_stream client, beast::tcp_stream upstream, beast::flat_buffer pending,
           std::chrono::seconds timeout, std::string label)
        : client_(std::move(client)),
          upstream_(std::move(upstream)),
          pending_(std::move(pending)),
          timer_(client_.get_executor()),
          timeout_(timeout),
          label_(std::move(label)),
          started_(std::chrono::steady_clock::now()) {
        client_.expires_never();
        upstream_.expires_never();
    }

    void run() {
        arm_timer();
        if (pending_.size() > 0) {
            auto self = shared_from_this();
            net::async_write(upstream_, pending_.data(),
                             [self](boost::system::error_code error, std::size_t bytes) {
                                 if (error) {
                                     self->fail("initial tunnel write", error);
                                     return;
                                 }
                                 self->pending_.consume(bytes);
                                 self->client_to_upstream_bytes_ += bytes;
                                 self->arm_timer();
                                 self->start_relays();
                             });
            return;
        }
        start_relays();
    }

private:
    void start_relays() {
        read_client();
        read_upstream();
    }

    void arm_timer() {
        timer_.expires_after(timeout_);
        auto self = shared_from_this();
        timer_.async_wait([self](boost::system::error_code error) {
            if (!error) {
                log_warning(self->label_ + " tunnel inactivity timeout");
                self->close();
            }
        });
    }

    void read_client() {
        auto self = shared_from_this();
        client_.async_read_some(net::buffer(client_to_upstream_),
                                [self](boost::system::error_code error, std::size_t bytes) {
                                    if (error) {
                                        self->finish_direction(true, error);
                                        return;
                                    }
                                    self->arm_timer();
                                    net::async_write(
                                        self->upstream_,
                                        net::buffer(self->client_to_upstream_.data(), bytes),
                                        [self](boost::system::error_code write_error,
                                               std::size_t written) {
                                            if (write_error) {
                                                self->fail("tunnel client->upstream", write_error);
                                                return;
                                            }
                                            self->client_to_upstream_bytes_ += written;
                                            self->arm_timer();
                                            self->read_client();
                                        });
                                });
    }

    void read_upstream() {
        auto self = shared_from_this();
        upstream_.async_read_some(net::buffer(upstream_to_client_),
                                  [self](boost::system::error_code error, std::size_t bytes) {
                                      if (error) {
                                          self->finish_direction(false, error);
                                          return;
                                      }
                                      self->arm_timer();
                                      net::async_write(
                                          self->client_,
                                          net::buffer(self->upstream_to_client_.data(), bytes),
                                          [self](boost::system::error_code write_error,
                                                 std::size_t written) {
                                              if (write_error) {
                                                  self->fail("tunnel upstream->client", write_error);
                                                  return;
                                              }
                                              self->upstream_to_client_bytes_ += written;
                                              self->arm_timer();
                                              self->read_upstream();
                                          });
                                  });
    }

    void finish_direction(bool from_client, const boost::system::error_code& error) {
        if (error != net::error::eof && error != net::error::operation_aborted) {
            fail(from_client ? "tunnel client read" : "tunnel upstream read", error);
            return;
        }
        if (closed_) {
            return;
        }
        boost::system::error_code ignored;
        if (from_client) {
            client_finished_ = true;
            upstream_.socket().shutdown(tcp::socket::shutdown_send, ignored);
        } else {
            upstream_finished_ = true;
            client_.socket().shutdown(tcp::socket::shutdown_send, ignored);
        }
        if (client_finished_ && upstream_finished_) {
            close();
        }
    }

    void fail(std::string_view operation, const boost::system::error_code& error) {
        if (!closed_ && error != net::error::operation_aborted) {
            log_warning(label_ + ' ' + std::string(operation) + ": " + error.message());
        }
        close();
    }

    void close() {
        if (closed_) {
            return;
        }
        closed_ = true;
        boost::system::error_code ignored;
        timer_.cancel();
        client_.socket().cancel(ignored);
        upstream_.socket().cancel(ignored);
        client_.socket().shutdown(tcp::socket::shutdown_both, ignored);
        upstream_.socket().shutdown(tcp::socket::shutdown_both, ignored);
        client_.socket().close(ignored);
        upstream_.socket().close(ignored);
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started_);
        log_info(label_ + " tunnel closed, sent=" +
                 std::to_string(client_to_upstream_bytes_) + " received=" +
                 std::to_string(upstream_to_client_bytes_) + " duration_ms=" +
                 std::to_string(elapsed.count()));
    }

    beast::tcp_stream client_;
    beast::tcp_stream upstream_;
    beast::flat_buffer pending_;
    net::steady_timer timer_;
    std::chrono::seconds timeout_;
    std::string label_;
    std::chrono::steady_clock::time_point started_;
    std::array<unsigned char, 32 * 1024> client_to_upstream_{};
    std::array<unsigned char, 32 * 1024> upstream_to_client_{};
    std::uint64_t client_to_upstream_bytes_{0};
    std::uint64_t upstream_to_client_bytes_{0};
    bool client_finished_{false};
    bool upstream_finished_{false};
    bool closed_{false};
};

class ClientSession : public std::enable_shared_from_this<ClientSession> {
public:
    ClientSession(tcp::socket socket, const Config& config)
        : client_(std::move(socket)), resolver_(client_.get_executor()),
          resolve_timer_(client_.get_executor()), config_(config),
          peer_(endpoint_text(client_.socket())) {}

    void run() {
        log_info(peer_ + " connected");
        read_request();
    }

private:
    void read_request() {
        request_parser_ = std::make_unique<http::request_parser<http::dynamic_body>>();
        request_parser_->body_limit(config_.max_body_bytes);
        client_.expires_after(config_.timeout);
        auto self = shared_from_this();
        http::async_read(client_, client_buffer_, *request_parser_,
                         [self](boost::system::error_code error, std::size_t) {
                             if (error == http::error::end_of_stream) {
                                 self->close_client();
                                 return;
                             }
                             if (error) {
                                 self->handle_read_error(error);
                                 return;
                             }
                             self->request_ = self->request_parser_->release();
                             self->handle_request();
                         });
    }

    void handle_read_error(const boost::system::error_code& error) {
        if (error == beast::error::timeout) {
            log_warning(peer_ + " client request timeout");
            close_client();
        } else if (error == http::error::body_limit) {
            send_error(http::status::payload_too_large, "HTTP message body is too large");
        } else if (error != net::error::operation_aborted) {
            log_warning(peer_ + " invalid client request: " + error.message());
            send_error(http::status::bad_request, "Invalid HTTP request");
        }
    }

    void handle_request() {
        if (request_.method() == http::verb::connect) {
            auto destination = parse_authority(request_.target(), "443");
            if (!destination) {
                send_error(http::status::bad_request, "Invalid CONNECT authority");
                return;
            }
            destination_ = std::move(*destination);
            log_info(peer_ + " CONNECT " + destination_.host + ':' + destination_.port);
            resolve_destination(true);
            return;
        }

        std::string error_message;
        auto destination = destination_for_http(request_, error_message);
        if (!destination) {
            send_error(http::status::bad_request, error_message);
            return;
        }
        destination_ = std::move(*destination);
        client_keep_alive_ = request_.keep_alive();
        const std::string method(request_.method_string());
        log_info(peer_ + ' ' + method + " http://" + destination_.host + ':' +
                 destination_.port + destination_.target);

        const bool absolute_form = lowercase(request_.target()).starts_with("http://");
        request_.target(destination_.target);
        if (absolute_form) {
            request_.set(http::field::host, host_header_for(destination_));
        }
        remove_hop_by_hop_headers(request_, true);
        request_.keep_alive(false);
        request_.prepare_payload();
        request_.set(http::field::via, "1.1 async-forward-proxy");
        resolve_destination(false);
    }

    void resolve_destination(bool tunnel) {
        client_.expires_after(config_.timeout);
        resolving_ = true;
        resolve_timed_out_ = false;
        auto self = shared_from_this();
        resolve_timer_.expires_after(config_.timeout);
        resolve_timer_.async_wait([self](boost::system::error_code error) {
            if (!error && self->resolving_) {
                self->resolve_timed_out_ = true;
                self->resolver_.cancel();
            }
        });
        resolver_.async_resolve(
            destination_.host, destination_.port,
            [self, tunnel](boost::system::error_code error, tcp::resolver::results_type results) {
                self->resolving_ = false;
                self->resolve_timer_.cancel();
                if (error) {
                    if (self->resolve_timed_out_) {
                        log_warning(self->peer_ + " DNS resolution timeout");
                        self->send_error(http::status::gateway_timeout,
                                         "DNS resolution timed out");
                        return;
                    }
                    self->upstream_failure("DNS resolution", error);
                    return;
                }
                self->upstream_ = std::make_unique<beast::tcp_stream>(self->client_.get_executor());
                self->upstream_->expires_after(self->config_.timeout);
                self->upstream_->async_connect(
                    results,
                    [self, tunnel](boost::system::error_code connect_error,
                                   const tcp::endpoint&) {
                        if (connect_error) {
                            self->upstream_failure("upstream connect", connect_error);
                            return;
                        }
                        if (tunnel) {
                            self->confirm_tunnel();
                        } else {
                            self->write_request();
                        }
                    });
            });
    }

    void confirm_tunnel() {
        static constexpr std::string_view response =
            "HTTP/1.1 200 Connection Established\r\n"
            "Proxy-Agent: async-forward-proxy/1.0\r\n\r\n";
        connect_response_ = std::string(response);
        client_.expires_after(config_.timeout);
        auto self = shared_from_this();
        net::async_write(client_, net::buffer(connect_response_),
                         [self](boost::system::error_code error, std::size_t) {
                             if (error) {
                                 self->log_and_close("CONNECT response", error);
                                 return;
                             }
                             auto tunnel = std::make_shared<Tunnel>(
                                 std::move(self->client_), std::move(*self->upstream_),
                                 std::move(self->client_buffer_), self->config_.timeout,
                                 self->peer_ + " -> " + self->destination_.host + ':' +
                                     self->destination_.port);
                             tunnel->run();
                         });
    }

    void write_request() {
        upstream_->expires_after(config_.timeout);
        auto self = shared_from_this();
        http::async_write(*upstream_, request_,
                          [self](boost::system::error_code error, std::size_t) {
                              if (error) {
                                  self->upstream_failure("upstream request write", error);
                                  return;
                              }
                              self->read_response();
                          });
    }

    void read_response() {
        response_parser_ = std::make_unique<http::response_parser<http::dynamic_body>>();
        response_parser_->body_limit(config_.max_body_bytes);
        if (request_.method() == http::verb::head) {
            response_parser_->skip(true);
        }
        upstream_->expires_after(config_.timeout);
        auto self = shared_from_this();
        http::async_read(*upstream_, upstream_buffer_, *response_parser_,
                         [self](boost::system::error_code error, std::size_t) {
                             if (error) {
                                 self->upstream_failure("upstream response read", error);
                                 return;
                             }
                             self->response_ = self->response_parser_->release();
                             self->write_response();
                         });
    }

    void write_response() {
        const auto status = response_.result_int();
        const bool interim = status >= 100 && status < 200 && status != 101;
        if (!interim) {
            const bool body_allowed = request_.method() != http::verb::head && status != 204 &&
                                      status != 304 && !(status >= 100 && status < 200);
            remove_hop_by_hop_headers(response_, body_allowed);
            if (body_allowed) {
                response_.content_length(response_.body().size());
            }
            response_.keep_alive(client_keep_alive_);
            response_.set(http::field::via, "1.1 async-forward-proxy");
        }

        client_.expires_after(config_.timeout);
        auto self = shared_from_this();
        http::async_write(client_, response_,
                          [self, interim](boost::system::error_code error, std::size_t) {
                              if (error) {
                                  self->log_and_close("client response write", error);
                                  return;
                              }
                              if (interim) {
                                  self->read_response();
                                  return;
                              }
                              self->finish_http_request();
                          });
    }

    void finish_http_request() {
        boost::system::error_code ignored;
        upstream_->socket().shutdown(tcp::socket::shutdown_both, ignored);
        upstream_->socket().close(ignored);
        upstream_.reset();
        upstream_buffer_.consume(upstream_buffer_.size());
        if (client_keep_alive_) {
            read_request();
        } else {
            close_client();
        }
    }

    void upstream_failure(std::string_view operation, const boost::system::error_code& error) {
        if (error == net::error::operation_aborted) {
            return;
        }
        log_warning(peer_ + ' ' + std::string(operation) + ": " + error.message());
        if (!error_response_started_) {
            send_error(error == beast::error::timeout ? http::status::gateway_timeout
                                                       : http::status::bad_gateway,
                       error == beast::error::timeout ? "Upstream operation timed out"
                                                      : "Upstream connection failed");
        } else {
            close_client();
        }
    }

    void send_error(http::status status, std::string_view message) {
        if (error_response_started_) {
            close_client();
            return;
        }
        error_response_started_ = true;
        error_response_ = http::response<http::string_body>(status, 11);
        error_response_.set(http::field::server, "async-forward-proxy/1.0");
        error_response_.set(http::field::content_type, "text/plain; charset=utf-8");
        error_response_.keep_alive(false);
        error_response_.body() = std::string(message) + '\n';
        error_response_.prepare_payload();
        client_.expires_after(config_.timeout);
        auto self = shared_from_this();
        http::async_write(client_, error_response_,
                          [self](boost::system::error_code, std::size_t) {
                              self->close_client();
                          });
    }

    void log_and_close(std::string_view operation, const boost::system::error_code& error) {
        if (error != net::error::operation_aborted) {
            log_warning(peer_ + ' ' + std::string(operation) + ": " + error.message());
        }
        close_client();
    }

    void close_client() {
        boost::system::error_code ignored;
        resolver_.cancel();
        resolving_ = false;
        resolve_timer_.cancel();
        client_.socket().shutdown(tcp::socket::shutdown_both, ignored);
        client_.socket().close(ignored);
        if (upstream_) {
            upstream_->socket().cancel(ignored);
            upstream_->socket().close(ignored);
        }
    }

    beast::tcp_stream client_;
    tcp::resolver resolver_;
    net::steady_timer resolve_timer_;
    Config config_;
    std::string peer_;
    beast::flat_buffer client_buffer_;
    beast::flat_buffer upstream_buffer_;
    std::unique_ptr<beast::tcp_stream> upstream_;
    std::unique_ptr<http::request_parser<http::dynamic_body>> request_parser_;
    std::unique_ptr<http::response_parser<http::dynamic_body>> response_parser_;
    Request request_;
    Response response_;
    http::response<http::string_body> error_response_;
    Destination destination_;
    std::string connect_response_;
    bool client_keep_alive_{false};
    bool error_response_started_{false};
    bool resolving_{false};
    bool resolve_timed_out_{false};
};

}  // namespace

ProxyServer::ProxyServer(net::io_context& io_context, const Config& config)
    : io_context_(io_context), acceptor_(net::make_strand(io_context)), config_(config) {
    const auto address = net::ip::make_address(config_.listen_address);
    const tcp::endpoint endpoint(address, config_.port);
    acceptor_.open(endpoint.protocol());
    acceptor_.set_option(net::socket_base::reuse_address(true));
    acceptor_.bind(endpoint);
    acceptor_.listen(net::socket_base::max_listen_connections);
}

void ProxyServer::run() {
    log_info("proxy listening on " + config_.listen_address + ':' +
             std::to_string(config_.port) + " with " + std::to_string(config_.threads) +
             " I/O thread(s)");
    accept();
}

void ProxyServer::stop() {
    net::dispatch(acceptor_.get_executor(), [self = shared_from_this()] {
        boost::system::error_code ignored;
        self->acceptor_.cancel(ignored);
        self->acceptor_.close(ignored);
    });
}

void ProxyServer::accept() {
    acceptor_.async_accept(
        net::make_strand(io_context_),
        [self = shared_from_this()](boost::system::error_code error, tcp::socket socket) {
            if (!error) {
                std::make_shared<ClientSession>(std::move(socket), self->config_)->run();
            } else if (error != net::error::operation_aborted) {
                log_error("accept failed: " + error.message());
            }
            if (self->acceptor_.is_open()) {
                self->accept();
            }
        });
}

}  // namespace proxy
