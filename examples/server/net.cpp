// net.cpp - POSIX/Winsock implementation of the example server's socket shim.

#include "net.h"

#include <cstring>

#ifdef _WIN32
#    include <winsock2.h>
#    include <ws2tcpip.h>
#else
#    include <arpa/inet.h>
#    include <netinet/in.h>
#    include <sys/socket.h>
#    include <sys/time.h>
#    include <unistd.h>

#    include <cerrno>
#endif

namespace transcribe_server {

namespace {

// A stalled client must not pin the (single-threaded) server forever.
constexpr int k_io_timeout_seconds = 30;

#ifdef _WIN32
using native_socket = SOCKET;

int last_socket_error() {
    return WSAGetLastError();
}

bool make_socket(transcribe_server::endpoint & out) {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        return false;
    }
    out.fd = static_cast<intptr_t>(s);
    return true;
}

void set_timeouts(native_socket s) {
    const DWORD ms = k_io_timeout_seconds * 1000;
    (void) setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&ms), sizeof(ms));
    (void) setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&ms), sizeof(ms));
}

void set_reuse_address(native_socket s) {
    const BOOL value = TRUE;
    (void) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&value), sizeof(value));
}
#else
using native_socket = int;

int last_socket_error() {
    return errno;
}

bool make_socket(transcribe_server::endpoint & out) {
    const int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        return false;
    }
    out.fd = static_cast<intptr_t>(s);
    return true;
}

void set_timeouts(native_socket s) {
    struct timeval tv;
    tv.tv_sec  = k_io_timeout_seconds;
    tv.tv_usec = 0;
    (void) setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void) setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void set_reuse_address(native_socket s) {
    const int value = 1;
    (void) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &value, sizeof(value));
}
#endif

native_socket handle_of(const transcribe_server::endpoint & ep) {
    return static_cast<native_socket>(ep.fd);
}

bool fill_address(const std::string & host, int port, struct sockaddr_in & addr, std::string & error) {
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(static_cast<unsigned short>(port));
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        error = "host must be a numeric IPv4 address (e.g. 127.0.0.1), got '" + host + "'";
        return false;
    }
    return true;
}

}  // namespace

bool net_init() {
#ifdef _WIN32
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
#else
    return true;
#endif
}

bool net_listen(const std::string & host, int port, endpoint & out, int * out_port, std::string & error) {
    out.fd = -1;
    if (!make_socket(out)) {
        error = "socket() failed (" + std::to_string(last_socket_error()) + ")";
        return false;
    }

    const native_socket s = handle_of(out);
    set_reuse_address(s);

    struct sockaddr_in addr;
    if (!fill_address(host, port, addr, error)) {
        net_close(out);
        return false;
    }
    if (bind(s, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        error = "bind(" + host + ":" + std::to_string(port) + ") failed (" + std::to_string(last_socket_error()) + ")";
        net_close(out);
        return false;
    }
    if (listen(s, 16) != 0) {
        error = "listen() failed (" + std::to_string(last_socket_error()) + ")";
        net_close(out);
        return false;
    }

    if (out_port != nullptr) {
        struct sockaddr_in bound;
#ifdef _WIN32
        int len = sizeof(bound);
#else
        socklen_t len = sizeof(bound);
#endif
        std::memset(&bound, 0, sizeof(bound));
        if (getsockname(s, reinterpret_cast<struct sockaddr *>(&bound), &len) == 0) {
            *out_port = static_cast<int>(ntohs(bound.sin_port));
        }
    }
    return true;
}

endpoint net_accept(const endpoint & listener) {
    endpoint conn;
#ifdef _WIN32
    const SOCKET s = accept(handle_of(listener), nullptr, nullptr);
    if (s == INVALID_SOCKET) {
        return conn;
    }
    conn.fd = static_cast<intptr_t>(s);
#else
    const int s = accept(handle_of(listener), nullptr, nullptr);
    if (s < 0) {
        return conn;
    }
    conn.fd = static_cast<intptr_t>(s);
#endif
    set_timeouts(handle_of(conn));
    return conn;
}

bool net_connect(const std::string & host, int port, endpoint & out, std::string & error) {
    out.fd = -1;
    if (!make_socket(out)) {
        error = "socket() failed (" + std::to_string(last_socket_error()) + ")";
        return false;
    }

    struct sockaddr_in addr;
    if (!fill_address(host, port, addr, error)) {
        net_close(out);
        return false;
    }
    if (connect(handle_of(out), reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        error =
            "connect(" + host + ":" + std::to_string(port) + ") failed (" + std::to_string(last_socket_error()) + ")";
        net_close(out);
        return false;
    }
    set_timeouts(handle_of(out));
    return true;
}

long net_read_some(const endpoint & conn, void * buf, size_t cap) {
    if (conn.fd < 0 || cap == 0) {
        return -1;
    }
#ifdef _WIN32
    const int n = recv(handle_of(conn), static_cast<char *>(buf), static_cast<int>(cap), 0);
#else
    ssize_t n = 0;
    do {
        n = recv(handle_of(conn), buf, cap, 0);
    } while (n < 0 && errno == EINTR);
#endif
    if (n == 0) {
        return 0;
    }
    if (n < 0) {
        return -1;
    }
    return static_cast<long>(n);
}

bool net_write_all(const endpoint & conn, const void * data, size_t size) {
    const char * p       = static_cast<const char *>(data);
    size_t       written = 0;
    while (written < size) {
        const size_t remaining = size - written;
#ifdef _WIN32
        const int n = send(handle_of(conn), p + written, static_cast<int>(remaining), 0);
#else
        ssize_t n = send(handle_of(conn), p + written, remaining, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
#endif
        if (n <= 0) {
            return false;
        }
        written += static_cast<size_t>(n);
    }
    return true;
}

void net_close(endpoint & conn) {
    if (conn.fd < 0) {
        return;
    }
#ifdef _WIN32
    closesocket(static_cast<native_socket>(conn.fd));
#else
    close(static_cast<native_socket>(conn.fd));
#endif
    conn.fd = -1;
}

}  // namespace transcribe_server
