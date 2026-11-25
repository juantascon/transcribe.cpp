// server_http_unit.cpp - unit test for the example server's HTTP/1.1 parsing.
//
// The server is an example, but its request parsing is the boundary every
// OpenAI-compatible client crosses, so it is covered by the same gate as the
// public ABI. Pure logic: no sockets here (server_e2e_smoke owns the wire).

#include "http.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace srv = transcribe_server;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

bool has_infix(const std::string & haystack, const char * needle) {
    return haystack.find(needle) != std::string::npos;
}

const std::string kJsonRequest =
    "POST /v1/audio/transcriptions?x=1 HTTP/1.1\r\n"
    "Host: 127.0.0.1\r\n"
    "content-TYPE: multipart/form-data; boundary=abc\r\n"
    "content-length: 7\r\n"
    "Authorization: Bearer sk-test\r\n"
    "\r\n"
    "{\"a\":1}";

void test_post_with_body() {
    srv::http_request req;
    CHECK(srv::http_parse_request(kJsonRequest, 1024, req) == srv::parse_state::ok);

    // Header names are matched case-insensitively, values are trimmed.
    CHECK(req.method == "POST");
    CHECK(req.path == "/v1/audio/transcriptions");
    CHECK(req.query == "x=1");
    CHECK(req.content_type == "multipart/form-data; boundary=abc");
    CHECK(req.authorization == "Bearer sk-test");
    CHECK(req.content_length == 7);
    CHECK(req.body == "{\"a\":1}");
}

void test_incomplete_body() {
    srv::http_request req;
    const std::string partial = kJsonRequest.substr(0, kJsonRequest.size() - 3);
    CHECK(srv::http_parse_request(partial, 1024, req) == srv::parse_state::incomplete);

    // Headers only, no body yet.
    srv::http_request header_only;
    const std::string headers = kJsonRequest.substr(0, kJsonRequest.find("\r\n\r\n") + 4);
    CHECK(srv::http_parse_request(headers, 1024, header_only) == srv::parse_state::incomplete);
}

void test_get_without_body() {
    srv::http_request req;
    CHECK(srv::http_parse_request("GET /healthz HTTP/1.1\r\nHost: h\r\n\r\n", 1024, req) == srv::parse_state::ok);
    CHECK(req.method == "GET");
    CHECK(req.path == "/healthz");
    CHECK(req.query.empty());
    CHECK(req.content_length == 0);
    CHECK(req.body.empty());
}

void test_missing_content_length() {
    srv::http_request req;
    const std::string raw = "POST /v1/audio/transcriptions HTTP/1.1\r\nHost: h\r\n\r\n";
    CHECK(srv::http_parse_request(raw, 1024, req) == srv::parse_state::bad_request);
}

void test_chunked_is_rejected() {
    srv::http_request req;
    const std::string raw =
        "POST /v1/audio/transcriptions HTTP/1.1\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "0\r\n\r\n";
    CHECK(srv::http_parse_request(raw, 1024, req) == srv::parse_state::unsupported_transfer);
}

void test_body_too_large() {
    srv::http_request req;
    CHECK(srv::http_parse_request(kJsonRequest, 4, req) == srv::parse_state::too_large);
}

void test_malformed_request_line() {
    srv::http_request req;
    CHECK(srv::http_parse_request("nonsense\r\n\r\n", 1024, req) == srv::parse_state::bad_request);

    srv::http_request req2;
    CHECK(srv::http_parse_request("POST /x FOO/1.1\r\nContent-Length: 0\r\n\r\n", 1024, req2) ==
          srv::parse_state::bad_request);
}

void test_expect_continue() {
    const std::string headers =
        "POST /v1/audio/transcriptions HTTP/1.1\r\n"
        "Expect: 100-continue\r\n"
        "Content-Length: 4\r\n"
        "\r\n";

    srv::http_request req;
    CHECK(srv::http_parse_request(headers, 1024, req) == srv::parse_state::need_continue);

    srv::http_request complete;
    CHECK(srv::http_parse_request(headers + "body", 1024, complete) == srv::parse_state::ok);
    CHECK(complete.body == "body");
}

void test_serialize() {
    srv::http_response res;
    res.status       = 200;
    res.content_type = "application/json";
    res.body         = "{\"text\":\"hi\"}";

    const std::string raw = srv::http_serialize(res);
    CHECK(has_infix(raw, "HTTP/1.1 200 OK\r\n"));
    CHECK(has_infix(raw, "Content-Type: application/json\r\n"));
    CHECK(has_infix(raw, "Content-Length: 13\r\n"));
    CHECK(has_infix(raw, "Connection: close\r\n"));
    CHECK(raw.compare(raw.size() - res.body.size(), res.body.size(), res.body) == 0);
    CHECK(has_infix(raw, "\r\n\r\n{\"text\":\"hi\"}"));

    srv::http_response err;
    err.status       = 400;
    err.content_type = "application/json";
    err.body         = "{}";
    CHECK(has_infix(srv::http_serialize(err), "HTTP/1.1 400 Bad Request\r\n"));
    CHECK(std::string(srv::http_reason(500)) == "Internal Server Error");
    CHECK(std::string(srv::http_reason(401)) == "Unauthorized");
    CHECK(std::string(srv::http_reason(404)) == "Not Found");
    CHECK(std::string(srv::http_reason(413)) == "Payload Too Large");
}

}  // namespace

int main() {
    test_post_with_body();
    test_incomplete_body();
    test_get_without_body();
    test_missing_content_length();
    test_chunked_is_rejected();
    test_body_too_large();
    test_malformed_request_line();
    test_expect_continue();
    test_serialize();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("server_http_unit: ok\n");
    return EXIT_SUCCESS;
}
