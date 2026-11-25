// server_multipart_unit.cpp - unit test for the example server's
// multipart/form-data parser.
//
// The parser is the only place client-supplied bytes become structured data,
// so the cases below cover the shapes a real OpenAI client produces (curl,
// openai-python) plus the malformed ones we answer with 400.

#include "multipart.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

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

const char * k_content_type = "multipart/form-data; boundary=----test";

// A two-part body: a text field and a binary "file" part whose payload
// deliberately contains the CRLF + dash sequences that a naive splitter
// trips over.
const std::string k_body =
    "------test\r\n"
    "Content-Disposition: form-data; name=\"model\"\r\n"
    "\r\n"
    "whisper-1\r\n"
    "------test\r\n"
    "Content-Disposition: form-data; name=\"file\"; filename=\"jfk.wav\"\r\n"
    "Content-Type: audio/wav\r\n"
    "\r\n"
    "RIFF\r\n\r\n----\x01\x02\r\n"
    "------test--\r\n";

void test_two_parts() {
    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse(k_content_type, k_body, parts) == srv::multipart_state::ok);
    CHECK(parts.size() == 2);
    if (parts.size() != 2) {
        return;
    }

    CHECK(parts[0].name == "model");
    CHECK(parts[0].filename.empty());
    CHECK(parts[0].data == "whisper-1");

    CHECK(parts[1].name == "file");
    CHECK(parts[1].filename == "jfk.wav");
    CHECK(parts[1].content_type == "audio/wav");
    CHECK(parts[1].data == "RIFF\r\n\r\n----\x01\x02");
}

void test_quoted_boundary() {
    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse("multipart/form-data; boundary=\"----test\"", k_body, parts) ==
          srv::multipart_state::ok);
    CHECK(parts.size() == 2);
}

void test_missing_boundary() {
    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse("multipart/form-data", k_body, parts) == srv::multipart_state::no_boundary);
    CHECK(srv::multipart_parse("application/json", k_body, parts) == srv::multipart_state::no_boundary);
}

void test_unterminated_body() {
    std::vector<srv::multipart_part> parts;
    const std::string                truncated = k_body.substr(0, k_body.find("------test--"));
    CHECK(srv::multipart_parse(k_content_type, truncated, parts) == srv::multipart_state::malformed);
}

void test_empty_body() {
    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse(k_content_type, "", parts) == srv::multipart_state::malformed);
}

void test_part_without_name_is_skipped() {
    const std::string body =
        "------test\r\n"
        "Content-Disposition: form-data; filename=\"x.wav\"\r\n"
        "\r\n"
        "data\r\n"
        "------test--\r\n";

    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse(k_content_type, body, parts) == srv::multipart_state::ok);
    CHECK(parts.empty());
}

void test_empty_file_part() {
    // An empty `file` payload must survive parsing: the request is only
    // rejected later, by the caller, with a message about the audio.
    const std::string body =
        "------test\r\n"
        "Content-Disposition: form-data; name=\"file\"; filename=\"empty.wav\"\r\n"
        "\r\n"
        "\r\n"
        "------test--\r\n";

    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse(k_content_type, body, parts) == srv::multipart_state::ok);
    CHECK(parts.size() == 1);
    if (parts.size() == 1) {
        CHECK(parts[0].name == "file");
        CHECK(parts[0].data.empty());
    }
}

void test_lf_only_line_endings_are_rejected() {
    // HTTP multipart requires CRLF; a client that sends bare LF gets a 400
    // rather than a silently truncated transcript.
    std::string body = k_body;
    for (size_t i = 0; i + 1 < body.size();) {
        if (body[i] == '\r' && body[i + 1] == '\n') {
            body.erase(i, 1);
        } else {
            ++i;
        }
    }
    std::vector<srv::multipart_part> parts;
    CHECK(srv::multipart_parse(k_content_type, body, parts) == srv::multipart_state::malformed);
}

}  // namespace

int main() {
    test_two_parts();
    test_quoted_boundary();
    test_missing_boundary();
    test_unterminated_body();
    test_empty_body();
    test_part_without_name_is_skipped();
    test_empty_file_part();
    test_lf_only_line_endings_are_rejected();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("server_multipart_unit: ok\n");
    return EXIT_SUCCESS;
}
