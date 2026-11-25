// net.h - portable listening/connecting sockets for the example server.
//
// Thin shim over POSIX sockets and Winsock so the server source stays free of
// #ifdef blocks. Numeric IPv4 literals only (no DNS); the server is meant for
// local or explicitly configured deployments.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace transcribe_server {

struct endpoint {
    intptr_t fd = -1;
};

// Process-wide socket setup (WSAStartup on Windows). Call once before any
// other net_* function; returns false if the platform refused.
bool net_init();

bool net_listen(const std::string & host, int port, endpoint & out, int * out_port, std::string & error);

// Blocking accept. Returns an endpoint with fd < 0 on error/interruption.
endpoint net_accept(const endpoint & listener);

bool net_connect(const std::string & host, int port, endpoint & out, std::string & error);

// >0 bytes read, 0 on orderly EOF, -1 on error or read timeout.
long net_read_some(const endpoint & conn, void * buf, size_t cap);

bool net_write_all(const endpoint & conn, const void * data, size_t size);

void net_close(endpoint & conn);

}  // namespace transcribe_server
