// server_openai_unit.cpp - unit test for the OpenAI-compatible request
// mapping and response shapes of the example server.

#include "openai.h"
#include "transcribe.h"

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

bool has_infix(const std::string & haystack, const char * needle) {
    return haystack.find(needle) != std::string::npos;
}

srv::multipart_part make_part(const char * name, const char * data, const char * filename = nullptr) {
    srv::multipart_part part;
    part.name     = name;
    part.data     = data;
    part.filename = filename ? filename : "";
    return part;
}

void test_maps_fields() {
    std::vector<srv::multipart_part> parts;
    parts.push_back(make_part("file", "RIFFxxxx", "a.wav"));
    parts.push_back(make_part("model", "whisper-1"));
    parts.push_back(make_part("language", "en"));
    parts.push_back(make_part("prompt", "hello there"));
    parts.push_back(make_part("response_format", "text"));
    parts.push_back(make_part("temperature", "0"));  // unsupported, ignored

    srv::transcription_params params;
    std::string               error;
    CHECK(srv::openai_parse_transcription(parts, params, error));
    CHECK(error.empty());
    CHECK(params.audio == &parts[0]);
    CHECK(params.model == "whisper-1");
    CHECK(params.language == "en");
    CHECK(params.prompt == "hello there");
    CHECK(params.response_format == "text");
}

void test_default_format_is_json() {
    std::vector<srv::multipart_part> parts;
    parts.push_back(make_part("file", "RIFFxxxx", "a.wav"));

    srv::transcription_params params;
    std::string               error;
    CHECK(srv::openai_parse_transcription(parts, params, error));
    CHECK(params.response_format == "json");
    CHECK(params.language.empty());
    CHECK(params.prompt.empty());
}

void test_missing_file() {
    std::vector<srv::multipart_part> parts;
    parts.push_back(make_part("model", "whisper-1"));

    srv::transcription_params params;
    std::string               error;
    CHECK(!srv::openai_parse_transcription(parts, params, error));
    CHECK(has_infix(error, "file"));
}

void test_unsupported_response_format() {
    std::vector<srv::multipart_part> parts;
    parts.push_back(make_part("file", "RIFFxxxx", "a.wav"));
    parts.push_back(make_part("response_format", "srt"));

    srv::transcription_params params;
    std::string               error;
    CHECK(!srv::openai_parse_transcription(parts, params, error));
    CHECK(has_infix(error, "srt"));
    CHECK(has_infix(error, "response_format"));
}

void test_json_response() {
    const srv::http_response res = srv::openai_transcription_json("hello \"world\"\n\x01");
    CHECK(res.status == 200);
    CHECK(res.content_type == "application/json");
    CHECK(res.body == "{\"text\":\"hello \\\"world\\\"\\n\\u0001\"}");
}

void test_text_response() {
    const srv::http_response res = srv::openai_transcription_text("plain text\n");
    CHECK(res.status == 200);
    CHECK(has_infix(res.content_type, "text/plain"));
    CHECK(res.body == "plain text\n");
}

void test_error_envelope() {
    const srv::http_response res = srv::openai_error(400, "you must provide a \"file\" part");
    CHECK(res.status == 400);
    CHECK(res.content_type == "application/json");
    CHECK(has_infix(res.body, "\"error\":{"));
    CHECK(has_infix(res.body, "\"message\":\"you must provide a \\\"file\\\" part\""));
    CHECK(has_infix(res.body, "\"type\":\"invalid_request_error\""));
    CHECK(has_infix(res.body, "\"param\":null"));
    CHECK(has_infix(res.body, "\"code\":null"));

    const srv::http_response server_err = srv::openai_error(500, "boom");
    CHECK(server_err.status == 500);
    CHECK(has_infix(server_err.body, "\"type\":\"server_error\""));
}

void test_error_envelope_names_param() {
    const srv::http_response res = srv::openai_error(400, "bad language", "language");
    CHECK(res.status == 400);
    CHECK(has_infix(res.body, "\"param\":\"language\""));
}

// A failed transcribe_run() is a client error only when the request itself is
// at fault (bad language, bad prompt, audio the model cannot take); everything
// else is a server-side failure. OpenAI's envelope names the offending form
// field in `param`, so the mapping has to carry one where we can know it.
void test_run_error_mapping() {
    const srv::http_response lang = srv::openai_run_error(TRANSCRIBE_ERR_UNSUPPORTED_LANGUAGE, "unsupported language");
    CHECK(lang.status == 400);
    CHECK(has_infix(lang.body, "\"param\":\"language\""));
    CHECK(has_infix(lang.body, "\"type\":\"invalid_request_error\""));
    CHECK(has_infix(lang.body, "unsupported language"));

    CHECK(srv::openai_run_error(TRANSCRIBE_ERR_INVALID_ARG, "invalid argument").status == 400);
    CHECK(has_infix(srv::openai_run_error(TRANSCRIBE_ERR_INVALID_ARG, "invalid argument").body, "\"param\":null"));

    CHECK(srv::openai_run_error(TRANSCRIBE_ERR_UNSUPPORTED_TASK, "unsupported task").status == 400);
    const srv::http_response ts =
        srv::openai_run_error(TRANSCRIBE_ERR_UNSUPPORTED_TIMESTAMPS, "unsupported timestamp granularity");
    CHECK(ts.status == 400);
    CHECK(has_infix(ts.body, "\"param\":\"timestamp_granularities\""));

    // Audio-shaped client mistakes point at the upload itself.
    const srv::http_response too_long = srv::openai_run_error(TRANSCRIBE_ERR_INPUT_TOO_LONG, "input audio too long");
    CHECK(too_long.status == 400);
    CHECK(has_infix(too_long.body, "\"param\":\"file\""));
    const srv::http_response too_short = srv::openai_run_error(TRANSCRIBE_ERR_INPUT_TOO_SHORT, "input audio too short");
    CHECK(too_short.status == 400);
    CHECK(has_infix(too_short.body, "\"param\":\"file\""));

    // Genuine server-side failures stay 500.
    CHECK(srv::openai_run_error(TRANSCRIBE_ERR_OOM, "out of memory").status == 500);
    CHECK(srv::openai_run_error(TRANSCRIBE_ERR_OUTPUT_TRUNCATED, "output truncated").status == 500);
    CHECK(srv::openai_run_error(TRANSCRIBE_ERR_OUTPUT_REPETITION, "output repetition").status == 500);
    CHECK(srv::openai_run_error(TRANSCRIBE_ERR_BACKEND, "backend error").status == 500);
    const srv::http_response oom = srv::openai_run_error(TRANSCRIBE_ERR_OOM, "out of memory");
    CHECK(has_infix(oom.body, "\"param\":null"));
    CHECK(has_infix(oom.body, "\"type\":\"server_error\""));
}

void test_null_text_is_empty() {
    CHECK(srv::openai_transcription_json(nullptr).body == "{\"text\":\"\"}");
    CHECK(srv::openai_transcription_text(nullptr).body.empty());
}

}  // namespace

int main() {
    test_maps_fields();
    test_default_format_is_json();
    test_missing_file();
    test_unsupported_response_format();
    test_json_response();
    test_text_response();
    test_error_envelope();
    test_error_envelope_names_param();
    test_run_error_mapping();
    test_null_text_is_empty();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("server_openai_unit: ok\n");
    return EXIT_SUCCESS;
}
