// main.cpp - transcribe-server: an OpenAI-compatible HTTP server example.
//
// Implements POST /v1/audio/transcriptions (response_format json|text) plus
// GET /healthz, on top of the public C ABI. Deliberately dependency-free and
// single-threaded: one model, one session, requests handled one at a time in
// accept order (concurrent clients queue in the listen backlog). That is the
// predictable posture for a GPU-backed model, where parallel decodes only
// contend for the same device.
//
// Audio input is 16 kHz mono WAV, the only format the runtime accepts; other
// rates are rejected with the same message transcribe-cli gives.

#include "http.h"
#include "multipart.h"
#include "net.h"
#include "openai.h"
#include "transcribe.h"
#include "wav.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace srv = transcribe_server;

namespace {

// Upload ceiling. OpenAI's own limit is 25 MB; the runtime wants 16 kHz mono
// float32, so 64 MiB is already ~17 minutes of audio.
constexpr size_t k_max_body_bytes = 64u * 1024u * 1024u;

struct server_options {
    std::string model_path;
    std::string host = "127.0.0.1";
    int         port = 8080;
    std::string api_key;  // empty = no authentication
    std::string language;
    int         n_threads = 0;
    bool        quiet     = false;
};

struct server_state {
    transcribe_model *   model   = nullptr;
    transcribe_session * session = nullptr;
    std::string          api_key;
    std::string          language;
};

void print_usage(const char * argv0) {
    std::fprintf(stderr,
                 "usage: %s -m MODEL [options]\n"
                 "\n"
                 "OpenAI-compatible endpoint:\n"
                 "  POST /v1/audio/transcriptions   multipart/form-data: file (16 kHz mono WAV),\n"
                 "                                  model, language, prompt,\n"
                 "                                  response_format=json|text\n"
                 "  GET  /healthz                   liveness probe, no auth\n"
                 "\n"
                 "options:\n"
                 "  -m, --model PATH      GGUF model file (ASR role); required\n"
                 "      --host ADDR       bind address, numeric IPv4 (default 127.0.0.1)\n"
                 "      --port N          bind port, 0 = ephemeral (default 8080)\n"
                 "      --api-key KEY     require 'Authorization: Bearer KEY'; unset = open\n"
                 "  -l, --language ISO    default language hint when the request omits one\n"
                 "  -t, --threads N       CPU threads per transcription (default: all cores)\n"
                 "  -q, --quiet           suppress library log output\n"
                 "  -h, --help            show this help\n",
                 argv0);
}

void log_cb(transcribe_log_level level, const char * msg, void * userdata) {
    (void) userdata;
    const char * prefix = "[?]";
    switch (level) {
        case TRANSCRIBE_LOG_LEVEL_NONE:
            return;
        case TRANSCRIBE_LOG_LEVEL_INFO:
            prefix = "[info]";
            break;
        case TRANSCRIBE_LOG_LEVEL_WARN:
            prefix = "[warn]";
            break;
        case TRANSCRIBE_LOG_LEVEL_ERROR:
            prefix = "[error]";
            break;
        case TRANSCRIBE_LOG_LEVEL_DEBUG:
            prefix = "[debug]";
            break;
        case TRANSCRIBE_LOG_LEVEL_CONT:
            prefix = "";
            break;
    }
    std::fprintf(stderr, "%s %s%s", prefix, msg,
                 (msg != nullptr && *msg && msg[std::strlen(msg) - 1] == '\n') ? "" : "\n");
}

bool parse_args(int argc, char ** argv, server_options & out) {
    for (int i = 1; i < argc; ++i) {
        const std::string a          = argv[i];
        auto              take_value = [&](const char * name) -> const char * {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s requires an argument\n", name);
                return nullptr;
            }
            return argv[++i];
        };

        if (a == "-h" || a == "--help") {
            print_usage(argv[0]);
            std::exit(0);
        } else if (a == "-m" || a == "--model") {
            const char * v = take_value(a.c_str());
            if (v == nullptr) {
                return false;
            }
            out.model_path = v;
        } else if (a == "--host") {
            const char * v = take_value(a.c_str());
            if (v == nullptr) {
                return false;
            }
            out.host = v;
        } else if (a == "--port") {
            const char * v = take_value(a.c_str());
            if (v == nullptr) {
                return false;
            }
            out.port = std::atoi(v);
            if (out.port < 0 || out.port > 65535) {
                std::fprintf(stderr, "error: --port must be 0..65535\n");
                return false;
            }
        } else if (a == "--api-key") {
            const char * v = take_value(a.c_str());
            if (v == nullptr) {
                return false;
            }
            out.api_key = v;
        } else if (a == "-l" || a == "--language") {
            const char * v = take_value(a.c_str());
            if (v == nullptr) {
                return false;
            }
            out.language = v;
        } else if (a == "-t" || a == "--threads") {
            const char * v = take_value(a.c_str());
            if (v == nullptr) {
                return false;
            }
            out.n_threads = std::atoi(v);
            if (out.n_threads < 0) {
                std::fprintf(stderr, "error: --threads must be >= 0\n");
                return false;
            }
        } else if (a == "-q" || a == "--quiet") {
            out.quiet = true;
        } else {
            std::fprintf(stderr, "error: unknown option '%s' (try --help)\n", a.c_str());
            return false;
        }
    }

    if (out.model_path.empty()) {
        std::fprintf(stderr, "error: -m/--model is required\n");
        return false;
    }
    return true;
}

bool authorized(const server_state & state, const srv::http_request & req) {
    if (state.api_key.empty()) {
        return true;
    }
    return req.authorization == "Bearer " + state.api_key;
}

// Message for a failed transcribe_run(). The library reports UNSUPPORTED_LANGUAGE
// without naming the valid set (it never sees what the client asked for), so
// the server adds both: otherwise a 400 leaves the caller guessing which code
// the model wanted.
std::string run_failure_message(server_state & state, int run_status, const std::string & language) {
    if (run_status != TRANSCRIBE_ERR_UNSUPPORTED_LANGUAGE) {
        return transcribe_status_string(run_status);
    }
    std::string             message = "unsupported language \"" + language + "\"";
    transcribe_capabilities caps;
    transcribe_capabilities_init(&caps);
    if (transcribe_model_get_capabilities(state.model, &caps) != TRANSCRIBE_OK || caps.n_languages <= 0) {
        return message;
    }
    message += "; this model supports:";
    for (int i = 0; i < caps.n_languages; ++i) {
        if (caps.languages[i] != nullptr) {
            message += i == 0 ? " " : ", ";
            message += caps.languages[i];
        }
    }
    return message;
}

srv::http_response handle_transcription(server_state & state, const srv::http_request & req) {
    std::vector<srv::multipart_part> parts;
    const srv::multipart_state       mp = srv::multipart_parse(req.content_type, req.body, parts);
    if (mp == srv::multipart_state::no_boundary) {
        return srv::openai_error(400, "expected a multipart/form-data body with a boundary (send the audio as 'file')");
    }
    if (mp != srv::multipart_state::ok) {
        return srv::openai_error(400, "malformed multipart/form-data body");
    }

    srv::transcription_params params;
    std::string               error;
    if (!srv::openai_parse_transcription(parts, params, error)) {
        return srv::openai_error(400, error);
    }

    std::vector<float> pcm;
    if (!transcribe_cli::load_wav_mono_16k_memory(params.audio->data.data(), params.audio->data.size(), pcm, error)) {
        return srv::openai_error(400, error);
    }

    const std::string & language = params.language.empty() ? state.language : params.language;

    transcribe_run_params rp;
    transcribe_run_params_init(&rp);
    if (!language.empty()) {
        rp.language = language.c_str();
    }
    if (!params.prompt.empty()) {
        rp.prompt = params.prompt.c_str();
    }

    const transcribe_status run_st = transcribe_run(state.session, pcm.data(), static_cast<int>(pcm.size()), &rp);
    if (run_st != TRANSCRIBE_OK) {
        return srv::openai_run_error(run_st, run_failure_message(state, run_st, language));
    }

    const char * text = transcribe_full_text(state.session);
    if (params.response_format == "text") {
        return srv::openai_transcription_text(text);
    }
    return srv::openai_transcription_json(text);
}

srv::http_response route(server_state & state, const srv::http_request & req) {
    if (req.method == "GET" && req.path == "/healthz") {
        srv::http_response res;
        res.body = "{\"status\":\"ok\"}";
        return res;
    }

    if (req.path == "/v1/audio/transcriptions") {
        if (req.method != "POST") {
            srv::http_response res = srv::openai_error(405, "use POST for /v1/audio/transcriptions");
            return res;
        }
        if (!authorized(state, req)) {
            return srv::openai_error(401, "invalid or missing API key");
        }
        return handle_transcription(state, req);
    }

    return srv::openai_error(404, "unknown path '" + req.path + "'");
}

// Read one request off the connection and answer it. The connection is closed
// afterwards ("Connection: close"), so a client that needs more reconnects.
void handle_connection(server_state & state, srv::endpoint & conn) {
    std::string       buffer;
    srv::http_request req;
    bool              sent_continue = false;

    srv::parse_state parsed = srv::parse_state::incomplete;
    for (;;) {
        parsed = srv::http_parse_request(buffer, k_max_body_bytes, req);
        if (parsed == srv::parse_state::ok || parsed == srv::parse_state::bad_request ||
            parsed == srv::parse_state::too_large || parsed == srv::parse_state::unsupported_transfer) {
            break;
        }
        if (parsed == srv::parse_state::need_continue && !sent_continue) {
            const char * interim = "HTTP/1.1 100 Continue\r\n\r\n";
            (void) srv::net_write_all(conn, interim, std::strlen(interim));
            sent_continue = true;
        }

        char       chunk[16384];
        const long n = srv::net_read_some(conn, chunk, sizeof(chunk));
        if (n <= 0) {
            // Client hung up mid-request: nothing to answer.
            return;
        }
        buffer.append(chunk, static_cast<size_t>(n));
        if (buffer.size() > k_max_body_bytes + 32u * 1024u) {
            parsed = srv::parse_state::too_large;
            break;
        }
    }

    srv::http_response res;
    switch (parsed) {
        case srv::parse_state::ok:
            res = route(state, req);
            break;
        case srv::parse_state::too_large:
            res = srv::openai_error(413, "request body too large");
            break;
        case srv::parse_state::unsupported_transfer:
            res = srv::openai_error(400, "chunked transfer encoding is not supported; send a Content-Length");
            break;
        default:
            res = srv::openai_error(400, "malformed HTTP request");
            break;
    }

    const std::string raw = srv::http_serialize(res);
    (void) srv::net_write_all(conn, raw.data(), raw.size());
}

}  // namespace

int main(int argc, char ** argv) {
    server_options options;
    if (!parse_args(argc, argv, options)) {
        return EXIT_FAILURE;
    }

    // Writes to a socket the client already closed must not kill the server.
#ifndef _WIN32
    std::signal(SIGPIPE, SIG_IGN);
#endif

    if (!srv::net_init()) {
        std::fprintf(stderr, "error: socket layer init failed\n");
        return EXIT_FAILURE;
    }

    if (!options.quiet) {
        transcribe_log_set(log_cb, nullptr);
    }

    const transcribe_status backend_st = transcribe_init_backends_default();
    if (backend_st != TRANSCRIBE_OK) {
        std::fprintf(stderr, "warning: transcribe_init_backends_default() returned %s; using whatever registered\n",
                     transcribe_status_string(backend_st));
    }

    server_state state;
    state.api_key  = options.api_key;
    state.language = options.language;

    transcribe_model_load_params load_params;
    transcribe_model_load_params_init(&load_params);
    transcribe_status st = transcribe_model_load_file(options.model_path.c_str(), &load_params, &state.model);
    if (st != TRANSCRIBE_OK) {
        std::fprintf(stderr, "error: model load: %s\n", transcribe_status_string(st));
        return EXIT_FAILURE;
    }
    if ((transcribe_model_roles(state.model) & TRANSCRIBE_ROLE_ASR) == 0) {
        std::fprintf(stderr, "error: model '%s' has no ASR role; this server transcribes audio\n",
                     options.model_path.c_str());
        transcribe_model_free(state.model);
        return EXIT_FAILURE;
    }

    transcribe_session_params session_params;
    transcribe_session_params_init(&session_params);
    session_params.n_threads = options.n_threads;
    st                       = transcribe_session_init(state.model, &session_params, &state.session);
    if (st != TRANSCRIBE_OK) {
        std::fprintf(stderr, "error: session init: %s\n", transcribe_status_string(st));
        transcribe_model_free(state.model);
        return EXIT_FAILURE;
    }

    srv::endpoint listener;
    std::string   error;
    if (!srv::net_listen(options.host, options.port, listener, &options.port, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        transcribe_session_free(state.session);
        transcribe_model_free(state.model);
        return EXIT_FAILURE;
    }

    // One line on stdout, flushed: the smoke test discovers the port from it
    // (and so can a supervisor).
    std::printf("listening on %s:%d\n", options.host.c_str(), options.port);
    std::fflush(stdout);

    for (;;) {
        srv::endpoint conn = srv::net_accept(listener);
        if (conn.fd < 0) {
            continue;
        }
        handle_connection(state, conn);
        srv::net_close(conn);
    }
}
