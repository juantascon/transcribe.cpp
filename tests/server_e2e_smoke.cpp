// server_e2e_smoke.cpp - end-to-end smoke for the example OpenAI-compatible
// server: spawn the real binary, then talk HTTP to it over a real socket.
//
// The transcription model is the synthetic parakeet fixture. It loads and
// creates a session (that is the wiring under test), but its toy hparams
// cannot encode real audio, so a well-formed transcription request is
// expected to answer either 200 with a "text" field or 500 with the
// OpenAI-shaped error envelope. Both shapes are validated; the happy-path
// transcript itself is covered by the model-gated server real smoke.
//
// POSIX only (fork/exec + sockets); the server itself builds on Windows,
// this harness does not.

#include "net.h"

#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#ifndef TRANSCRIBE_TEST_SERVER_BIN
#    error "TRANSCRIBE_TEST_SERVER_BIN must be defined by the build system"
#endif
#ifndef TRANSCRIBE_TEST_FIXTURES_DIR
#    error "TRANSCRIBE_TEST_FIXTURES_DIR must be defined by the build system"
#endif
#ifndef TRANSCRIBE_TEST_SAMPLES_DIR
#    error "TRANSCRIBE_TEST_SAMPLES_DIR must be defined by the build system"
#endif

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

const char * k_api_key = "sk-smoke";

bool read_file(const std::string & path, std::string & out) {
    std::FILE * f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    char   buf[65536];
    size_t n = 0;
    out.clear();
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    std::fclose(f);
    return true;
}

// Spawn the server and return its listening port, or -1 on failure.
pid_t spawn_server(const std::string & model, int & out_port) {
    int pipe_fds[2];
    if (pipe(pipe_fds) != 0) {
        std::fprintf(stderr, "FAIL pipe(): %s\n", std::strerror(errno));
        return -1;
    }

    const pid_t pid = fork();
    if (pid < 0) {
        std::fprintf(stderr, "FAIL fork(): %s\n", std::strerror(errno));
        return -1;
    }

    if (pid == 0) {
        dup2(pipe_fds[1], STDOUT_FILENO);
        close(pipe_fds[0]);
        close(pipe_fds[1]);

        const char * argv[] = {
            TRANSCRIBE_TEST_SERVER_BIN, "-m",        (char *) model.c_str(), "--port", (char *) "0", "--api-key",
            (char *) k_api_key,         "--threads", (char *) "2",           nullptr
        };
        execv(argv[0], (char * const *) argv);
        std::fprintf(stderr, "FAIL execv(%s): %s\n", argv[0], std::strerror(errno));
        _exit(127);
    }

    close(pipe_fds[1]);

    // The server prints "listening on <host>:<port>" once bound.
    std::string   line;
    char          c        = 0;
    const ssize_t got_read = read(pipe_fds[0], &c, 1);
    while (got_read > 0) {
        line += c;
        if (c == '\n') {
            break;
        }
        if (read(pipe_fds[0], &c, 1) <= 0) {
            break;
        }
    }
    close(pipe_fds[0]);

    const size_t colon = line.rfind(':');
    if (colon == std::string::npos) {
        std::fprintf(stderr, "FAIL server did not announce a port: '%s'\n", line.c_str());
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
        return -1;
    }
    out_port = std::atoi(line.c_str() + colon + 1);
    if (out_port <= 0) {
        std::fprintf(stderr, "FAIL bad port in '%s'\n", line.c_str());
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
        return -1;
    }
    return pid;
}

// Real exchange: connect, write the whole request, read until EOF.
std::string http_exchange(int port, const std::string & request) {
    srv::endpoint conn;
    std::string   error;
    if (!srv::net_connect("127.0.0.1", port, conn, error)) {
        std::fprintf(stderr, "FAIL connect: %s\n", error.c_str());
        return {};
    }
    if (!srv::net_write_all(conn, request.data(), request.size())) {
        std::fprintf(stderr, "FAIL write\n");
        srv::net_close(conn);
        return {};
    }

    std::string response;
    char        buf[8192];
    for (;;) {
        const long n = srv::net_read_some(conn, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        response.append(buf, static_cast<size_t>(n));
    }
    srv::net_close(conn);
    return response;
}

int status_of(const std::string & response) {
    const size_t space = response.find(' ');
    if (space == std::string::npos) {
        return -1;
    }
    return std::atoi(response.c_str() + space + 1);
}

bool has_header(const std::string & response, const char * needle) {
    return response.find(needle) != std::string::npos;
}

std::string get_request(const char * path, const char * authorization) {
    std::string req = "GET ";
    req += path;
    req += " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    if (authorization != nullptr) {
        req += "Authorization: ";
        req += authorization;
        req += "\r\n";
    }
    req += "\r\n";
    return req;
}

// Build an OpenAI-style multipart transcription request. `extra_fields` are
// appended as simple text parts.
std::string multipart_request(const std::string &                                      wav,
                              const std::vector<std::pair<std::string, std::string>> & fields,
                              const char *                                             authorization) {
    const char * boundary = "----transcribe-test-boundary";

    std::string body;
    body += "--";
    body += boundary;
    body += "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"audio.wav\"\r\n";
    body += "Content-Type: audio/wav\r\n\r\n";
    body += wav;
    body += "\r\n";
    for (const auto & field : fields) {
        body += "--";
        body += boundary;
        body += "\r\nContent-Disposition: form-data; name=\"";
        body += field.first;
        body += "\"\r\n\r\n";
        body += field.second;
        body += "\r\n";
    }
    body += "--";
    body += boundary;
    body += "--\r\n";

    std::string req = "POST /v1/audio/transcriptions HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    req += "Content-Type: multipart/form-data; boundary=";
    req += boundary;
    req += "\r\n";
    if (authorization != nullptr) {
        req += "Authorization: ";
        req += authorization;
        req += "\r\n";
    }
    req += "Content-Length: ";
    req += std::to_string(body.size());
    req += "\r\n\r\n";
    req += body;
    return req;
}

// Multipart request with fields only (no `file` part): the shape a client
// produces when it forgets the audio.
std::string fields_only_request(const std::vector<std::pair<std::string, std::string>> & fields,
                                const char *                                             authorization) {
    const char * boundary = "----transcribe-test-boundary";

    std::string body;
    for (const auto & field : fields) {
        body += "--";
        body += boundary;
        body += "\r\nContent-Disposition: form-data; name=\"";
        body += field.first;
        body += "\"\r\n\r\n";
        body += field.second;
        body += "\r\n";
    }
    body += "--";
    body += boundary;
    body += "--\r\n";

    std::string req = "POST /v1/audio/transcriptions HTTP/1.1\r\nHost: 127.0.0.1\r\n";
    req += "Content-Type: multipart/form-data; boundary=";
    req += boundary;
    req += "\r\n";
    if (authorization != nullptr) {
        req += "Authorization: ";
        req += authorization;
        req += "\r\n";
    }
    req += "Content-Length: ";
    req += std::to_string(body.size());
    req += "\r\n\r\n";
    req += body;
    return req;
}

std::string bearer() {
    std::string value = "Bearer ";
    value += k_api_key;
    return value;
}

}  // namespace

int main() {
    const char *      env_model  = std::getenv("TRANSCRIBE_SERVER_MODEL");
    const bool        real_model = env_model != nullptr && env_model[0] != '\0';
    const std::string model =
        real_model ? std::string(env_model) : std::string(TRANSCRIBE_TEST_FIXTURES_DIR) + "/tokenizer_minimal.gguf";
    const std::string wav_path = std::string(TRANSCRIBE_TEST_SAMPLES_DIR) + "/jfk.wav";

    std::string wav;
    if (!read_file(wav_path, wav)) {
        std::fprintf(stderr, "FAIL cannot read %s\n", wav_path.c_str());
        return EXIT_FAILURE;
    }
    if (!srv::net_init()) {
        std::fprintf(stderr, "FAIL net_init\n");
        return EXIT_FAILURE;
    }

    int         port = 0;
    const pid_t pid  = spawn_server(model, port);
    if (pid < 0) {
        return EXIT_FAILURE;
    }

    // 1. health check, no auth required.
    {
        const std::string res = http_exchange(port, get_request("/healthz", nullptr));
        CHECK(status_of(res) == 200);
        CHECK(has_header(res, "\"ok\""));
    }

    // 2. unknown route -> 404 in the OpenAI error envelope.
    {
        const std::string res = http_exchange(port, get_request("/v1/nope", bearer().c_str()));
        CHECK(status_of(res) == 404);
        CHECK(has_header(res, "\"error\""));
    }

    // 3. missing/incorrect bearer -> 401.
    {
        const std::string res = http_exchange(port, multipart_request(wav, {}, nullptr));
        CHECK(status_of(res) == 401);
        CHECK(has_header(res, "\"error\""));

        const std::string wrong = http_exchange(port, multipart_request(wav, {}, "Bearer nope"));
        CHECK(status_of(wrong) == 401);
    }

    // 4. missing `file` part -> 400 naming the file.
    {
        const std::string res = http_exchange(port, fields_only_request(
                                                        {
                                                            { "model", "whisper-1" }
        },
                                                        bearer().c_str()));
        CHECK(status_of(res) == 400);
        CHECK(has_header(res, "\"error\""));
        CHECK(has_header(res, "file"));
    }

    // 4b. present but empty `file` part -> 400 from the audio loader.
    {
        const std::string res = http_exchange(port, multipart_request("",
                                                                      {
                                                                          { "model", "whisper-1" }
        },
                                                                      bearer().c_str()));
        CHECK(status_of(res) == 400);
        CHECK(has_header(res, "\"error\""));
        CHECK(has_header(res, "empty"));
    }

    // 5. unsupported response_format -> 400 naming it.
    {
        const std::string res = http_exchange(port, multipart_request(wav,
                                                                      {
                                                                          { "response_format", "srt" }
        },
                                                                      bearer().c_str()));
        CHECK(status_of(res) == 400);
        CHECK(has_header(res, "response_format"));
    }

    // 6. non-audio payload -> 400 from the WAV loader.
    {
        const std::string res = http_exchange(port, multipart_request("not a wav file at all", {}, bearer().c_str()));
        CHECK(status_of(res) == 400);
        CHECK(has_header(res, "WAV"));
    }

    // 7. well-formed request: 200 with "text", or 500 with the error
    //    envelope when the synthetic fixture cannot encode. With a real
    //    model (TRANSCRIBE_SERVER_MODEL) the transcript must be there.
    {
        const std::string res    = http_exchange(port, multipart_request(wav,
                                                                         {
                                                                             { "model", "whisper-1" }
        },
                                                                         bearer().c_str()));
        const int         status = status_of(res);
        CHECK(has_header(res, "Content-Type: application/json"));
        if (real_model) {
            CHECK(status == 200);
            const size_t text_key = res.find("\"text\":\"");
            CHECK(text_key != std::string::npos);
            if (text_key != std::string::npos) {
                CHECK(res[text_key + std::strlen("\"text\":\"")] != '"');
            }
        } else {
            CHECK(status == 200 || status == 500);
            if (status == 200) {
                CHECK(has_header(res, "\"text\""));
            } else {
                CHECK(has_header(res, "\"error\""));
                CHECK(has_header(res, "\"message\""));
            }
        }
    }

    // 8. text response format carries a plain-text content type (only
    //    meaningful when the model can actually transcribe).
    {
        const std::string res    = http_exchange(port, multipart_request(wav,
                                                                         {
                                                                             { "response_format", "text" }
        },
                                                                         bearer().c_str()));
        const int         status = status_of(res);
        CHECK(status == 200 || status == 500);
        if (status == 200) {
            CHECK(has_header(res, "Content-Type: text/plain"));
        }
    }

    // 9. language validation. A code the model does not advertise is a client
    //    mistake, so it answers 400 with `param` naming the field (not 500),
    //    and an advertised code is accepted and reaches the decode. Needs a
    //    model that advertises general.languages, which the v3 parakeet
    //    fixture does (the default fixture has none, so this is its own
    //    server).
    if (!real_model) {
        int               lang_port  = 0;
        const std::string lang_model = std::string(TRANSCRIBE_TEST_FIXTURES_DIR) + "/tokenizer_minimal_v3.gguf";
        const pid_t       lang_pid   = spawn_server(lang_model, lang_port);
        CHECK(lang_pid > 0);
        if (lang_pid > 0) {
            const std::string bad = http_exchange(lang_port, multipart_request(wav,
                                                                               {
                                                                                   { "language", "zz" }
            },
                                                                               bearer().c_str()));
            CHECK(status_of(bad) == 400);
            CHECK(has_header(bad, "\"param\":\"language\""));
            CHECK(has_header(bad, "\"type\":\"invalid_request_error\""));
            CHECK(has_header(bad, "zz"));

            // An advertised code passes validation; what the toy model then
            // does with the audio is its own business (200 or 500).
            const std::string good        = http_exchange(lang_port, multipart_request(wav,
                                                                                       {
                                                                                           { "language", "en" }
            },
                                                                                       bearer().c_str()));
            const int         good_status = status_of(good);
            CHECK(good_status == 200 || good_status == 500);
            CHECK(!has_header(good, "\"param\":\"language\""));

            kill(lang_pid, SIGTERM);
            waitpid(lang_pid, nullptr, 0);
        }
    }

    kill(pid, SIGTERM);
    int child_status = 0;
    waitpid(pid, &child_status, 0);

    if (g_failures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("server_e2e_smoke: ok\n");
    return EXIT_SUCCESS;
}
