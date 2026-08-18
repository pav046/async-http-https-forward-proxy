#!/usr/bin/env python3
"""Black-box integration checks for HTTP forwarding and CONNECT tunnelling."""

from __future__ import annotations

import contextlib
import http.client
import http.server
import os
import signal
import socket
import socketserver
import subprocess
import sys
import threading
import time


class OriginHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self) -> None:
        body = f"GET {self.path} via={self.headers.get('Via', '')}".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self) -> None:
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        response = b"POST " + self.path.encode() + b" body=" + body
        self.send_response(200)
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

    def log_message(self, _format: str, *_args: object) -> None:
        pass


class EchoHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        while True:
            data = self.request.recv(65536)
            if not data:
                return
            self.request.sendall(data)


class ThreadedServer(socketserver.ThreadingMixIn):
    daemon_threads = True


class OriginServer(ThreadedServer, http.server.HTTPServer):
    pass


class EchoServer(ThreadedServer, socketserver.TCPServer):
    allow_reuse_address = True


def free_port() -> int:
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def wait_until_listening(port: int, process: subprocess.Popen[str]) -> None:
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        if process.poll() is not None:
            raise RuntimeError("proxy exited before accepting connections")
        with contextlib.closing(socket.socket()) as sock:
            sock.settimeout(0.1)
            if sock.connect_ex(("127.0.0.1", port)) == 0:
                return
        time.sleep(0.02)
    raise RuntimeError("proxy did not start within five seconds")


def test_http(proxy_port: int, origin_port: int) -> None:
    connection = http.client.HTTPConnection("127.0.0.1", proxy_port, timeout=3)
    url = f"http://127.0.0.1:{origin_port}/hello?value=42"
    connection.request("GET", url)
    response = connection.getresponse()
    body = response.read().decode()
    assert response.status == 200, response.status
    assert body == "GET /hello?value=42 via=1.1 async-forward-proxy", body

    connection.request(
        "POST",
        f"http://127.0.0.1:{origin_port}/submit",
        body=b"payload",
        headers={"Content-Type": "text/plain"},
    )
    response = connection.getresponse()
    body = response.read()
    assert response.status == 200, response.status
    assert body == b"POST /submit body=payload", body
    connection.close()


def test_connect(proxy_port: int, echo_port: int) -> None:
    payload = b"bytes sent immediately after CONNECT\x00\xff"
    with socket.create_connection(("127.0.0.1", proxy_port), timeout=3) as sock:
        request = (
            f"CONNECT 127.0.0.1:{echo_port} HTTP/1.1\r\n"
            f"Host: 127.0.0.1:{echo_port}\r\n\r\n"
        ).encode() + payload
        sock.sendall(request)
        received = b""
        while b"\r\n\r\n" not in received:
            received += sock.recv(4096)
        header, tunneled = received.split(b"\r\n\r\n", 1)
        assert header.startswith(b"HTTP/1.1 200"), header
        while len(tunneled) < len(payload):
            tunneled += sock.recv(4096)
        assert tunneled == payload, tunneled


def test_invalid_connect(proxy_port: int) -> None:
    with socket.create_connection(("127.0.0.1", proxy_port), timeout=3) as sock:
        sock.sendall(b"CONNECT malformed:port HTTP/1.1\r\nHost: malformed\r\n\r\n")
        response = sock.recv(4096)
        assert response.startswith(b"HTTP/1.1 400"), response


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {sys.argv[0]} /path/to/async-forward-proxy", file=sys.stderr)
        return 2

    binary = os.path.abspath(sys.argv[1])
    proxy_port = free_port()
    origin = OriginServer(("127.0.0.1", 0), OriginHandler)
    echo = EchoServer(("127.0.0.1", 0), EchoHandler)
    servers = [origin, echo]
    threads = [threading.Thread(target=server.serve_forever, daemon=True) for server in servers]
    for thread in threads:
        thread.start()

    process = subprocess.Popen(
        [binary, "--listen-address", "127.0.0.1", "--port", str(proxy_port), "--threads", "2"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        wait_until_listening(proxy_port, process)
        test_http(proxy_port, int(origin.server_address[1]))
        test_connect(proxy_port, int(echo.server_address[1]))
        test_invalid_connect(proxy_port)
        print("all proxy integration tests passed")
        return 0
    except Exception:
        process.send_signal(signal.SIGTERM)
        _stdout, stderr = process.communicate(timeout=3)
        print(stderr, file=sys.stderr)
        raise
    finally:
        if process.poll() is None:
            process.send_signal(signal.SIGTERM)
            process.wait(timeout=3)
        for server in servers:
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    raise SystemExit(main())

