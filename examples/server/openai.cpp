// openai.cpp - implementation of the OpenAI-compatible request/response
// shapes used by the example server.

#include "openai.h"

#include <cstdio>

namespace transcribe_server {

namespace {

// Minimal JSON string escape: the characters the JSON spec requires. The
// transcript is UTF-8 and passes through untouched.
std::string json_escape(const char * s) {
    std::string out;
    for (const char * p = s != nullptr ? s : ""; *p != '\0'; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c == '"') {
            out += "\\\"";
        } else if (c == '\\') {
            out += "\\\\";
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

const char * error_type_for(int status) {
    return status >= 500 ? "server_error" : "invalid_request_error";
}

}  // namespace

bool openai_parse_transcription(const std::vector<multipart_part> & parts,
                                transcription_params &              out,
                                std::string &                       error) {
    out = transcription_params();
    error.clear();

    for (size_t i = 0; i < parts.size(); ++i) {
        const multipart_part & part = parts[i];
        if (part.name == "file") {
            out.audio = &part;
        } else if (part.name == "model") {
            out.model = part.data;
        } else if (part.name == "language") {
            out.language = part.data;
        } else if (part.name == "prompt") {
            out.prompt = part.data;
        } else if (part.name == "response_format") {
            out.response_format = part.data;
        }
        // Unknown fields (temperature, timestamp_granularities, ...) are
        // ignored: rejecting them would break clients for no benefit.
    }

    if (out.audio == nullptr) {
        error = "you must provide a \"file\" part containing a 16 kHz mono WAV";
        return false;
    }
    if (out.response_format.empty()) {
        out.response_format = "json";
    }
    if (out.response_format != "json" && out.response_format != "text") {
        error =
            "unsupported response_format \"" + out.response_format + "\"; this server supports \"json\" and \"text\"";
        return false;
    }
    return true;
}

http_response openai_error(int status, const std::string & message) {
    http_response res;
    res.status       = status;
    res.content_type = "application/json";
    res.body = "{\"error\":{\"message\":\"" + json_escape(message.c_str()) + "\",\"type\":\"" + error_type_for(status) +
               "\",\"param\":null,\"code\":null}}";
    return res;
}

http_response openai_transcription_json(const char * text) {
    http_response res;
    res.status       = 200;
    res.content_type = "application/json";
    res.body         = "{\"text\":\"" + json_escape(text) + "\"}";
    return res;
}

http_response openai_transcription_text(const char * text) {
    http_response res;
    res.status       = 200;
    res.content_type = "text/plain; charset=utf-8";
    res.body         = text != nullptr ? text : "";
    return res;
}

}  // namespace transcribe_server
