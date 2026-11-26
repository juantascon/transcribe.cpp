// openai.h - OpenAI-compatible request mapping and response shapes for the
// example server (POST /v1/audio/transcriptions).

#pragma once

#include "http.h"
#include "multipart.h"

#include <string>
#include <vector>

namespace transcribe_server {

struct transcription_params {
    std::string            model;            // accepted for client compatibility, unused
    std::string            language;         // BCP-47-ish hint, "" = auto
    std::string            prompt;           // context prompt, "" = none
    std::string            response_format;  // "json" (default) or "text"
    const multipart_part * audio = nullptr;
};

// Map the parsed form parts onto transcription_params. On failure returns
// false and fills `error` with a client-safe message.
bool openai_parse_transcription(const std::vector<multipart_part> & parts,
                                transcription_params &              out,
                                std::string &                       error);

// Response shapes. The error envelope matches OpenAI's
// {"error":{"message":...,"type":...,"param":null,"code":null}}; `param`
// names the offending form field when we can know it (nullptr otherwise).
http_response openai_error(int status, const std::string & message, const char * param = nullptr);

// Error envelope for a failed transcribe_run(). Client-side parameter mistakes
// (unsupported language, too-long audio, ...) answer 400 with `param` naming
// the field, the way OpenAI's own API rejects a bad request; genuine
// server-side failures (OOM, backend, truncated decode) stay 500. `run_status`
// is a transcribe_status (include/transcribe.h), taken as int to match
// transcribe_status_string().
http_response openai_run_error(int run_status, const std::string & message);
http_response openai_transcription_json(const char * text);
http_response openai_transcription_text(const char * text);

}  // namespace transcribe_server
