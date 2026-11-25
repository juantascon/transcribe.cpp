// multipart.h - multipart/form-data parsing for the example server.
//
// Only what the OpenAI transcription endpoint uses: flat parts with
// Content-Disposition (name, optional filename) and an optional
// Content-Type. Nested multipart and Content-Transfer-Encoding are not
// supported; a client that sends them gets a 400 rather than mangled audio.

#pragma once

#include <string>
#include <vector>

namespace transcribe_server {

struct multipart_part {
    std::string name;
    std::string filename;      // empty when the part has no filename
    std::string content_type;  // empty when the part has no Content-Type
    std::string data;          // raw bytes, CRLF-stripped at the part edges
};

enum class multipart_state {
    ok,
    no_boundary,  // Content-Type is not multipart/form-data with a boundary
    malformed     // framing violated (missing CRLF, unterminated body, ...)
};

// Parse `body` using the boundary declared in `content_type`. Parts without a
// `name` parameter are skipped (they cannot be addressed by field name).
multipart_state multipart_parse(const std::string &           content_type,
                                const std::string &           body,
                                std::vector<multipart_part> & out);

}  // namespace transcribe_server
