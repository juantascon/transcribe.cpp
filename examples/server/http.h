// http.h - minimal HTTP/1.1 request parsing and response serialization for the
// example OpenAI-compatible server.
//
// Scope on purpose: one request per connection ("Connection: close"), no
// chunked transfer, no HTTP/2, no TLS. That is what the OpenAI transcription
// endpoint needs, and it keeps the example dependency-free. Parsing is pure
// (bytes in, struct out) so it is unit-tested without sockets.

#pragma once

#include <string>

namespace transcribe_server {

// Result of one parse attempt on the bytes received so far.
enum class parse_state {
    incomplete,           // need more bytes
    need_continue,        // headers complete, client waits for 100-continue
    ok,                   // request fully parsed into http_request
    bad_request,          // malformed or unframed request
    too_large,            // body exceeds the caller's cap
    unsupported_transfer  // Transfer-Encoding: chunked (not implemented)
};

struct http_request {
    std::string method;
    std::string path;   // target without the query string
    std::string query;  // target after '?', empty when absent
    std::string content_type;
    std::string authorization;
    std::string body;  // exactly content_length bytes when parse_state::ok
    size_t      content_length = 0;
};

struct http_response {
    int         status       = 200;
    std::string content_type = "application/json";
    std::string body;
};

// Parse `buffer` as a single HTTP/1.1 request. `max_body` bounds the
// Content-Length the caller is willing to accept.
//
// need_continue is returned once per buffer state when the client sent
// "Expect: 100-continue" and the body is still incomplete; the caller should
// write "HTTP/1.1 100 Continue\r\n\r\n" and keep reading.
parse_state http_parse_request(const std::string & buffer, size_t max_body, http_request & out);

// Serialize a response with "Connection: close" and an exact Content-Length.
std::string http_serialize(const http_response & res);

// Status reason phrase ("OK", "Bad Request", ...).
const char * http_reason(int status);

}  // namespace transcribe_server
