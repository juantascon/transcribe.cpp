// multipart.cpp - implementation of the example server's multipart/form-data
// parser.

#include "multipart.h"

#include <string>

namespace transcribe_server {

namespace {

std::string to_lower(const std::string & in) {
    std::string out = in;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] >= 'A' && out[i] <= 'Z') {
            out[i] = static_cast<char>(out[i] - 'A' + 'a');
        }
    }
    return out;
}

std::string trim(const std::string & in) {
    size_t begin = 0;
    size_t end   = in.size();
    while (begin < end && (in[begin] == ' ' || in[begin] == '\t')) {
        ++begin;
    }
    while (end > begin && (in[end - 1] == ' ' || in[end - 1] == '\t')) {
        --end;
    }
    return in.substr(begin, end - begin);
}

// Extract `boundary=...` from a Content-Type value. Returns false when the
// media type is not multipart/form-data or the boundary is missing.
bool extract_boundary(const std::string & content_type, std::string & out) {
    const std::string lower = to_lower(content_type);
    if (lower.compare(0, 19, "multipart/form-data") != 0) {
        return false;
    }

    size_t pos = lower.find("boundary=");
    if (pos == std::string::npos) {
        return false;
    }
    pos += std::string("boundary=").size();

    size_t end = content_type.find(';', pos);
    if (end == std::string::npos) {
        end = content_type.size();
    }
    std::string value = trim(content_type.substr(pos, end - pos));
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        value = value.substr(1, value.size() - 2);
    }
    if (value.empty()) {
        return false;
    }
    out = value;
    return true;
}

// Read a `param=value` (quoted or token) out of a header value such as
// `form-data; name="file"; filename="a.wav"`.
std::string header_param(const std::string & header_value, const char * param_name) {
    const std::string lower_name = to_lower(param_name);
    size_t            pos        = 0;
    while (pos < header_value.size()) {
        const size_t found = to_lower(header_value).find(lower_name + "=", pos);
        if (found == std::string::npos) {
            return {};
        }
        // Must sit at a parameter boundary, not inside another name.
        const bool at_boundary = found == 0 || header_value[found - 1] == ';' || header_value[found - 1] == ' ';
        size_t     value_pos   = found + lower_name.size() + 1;
        if (!at_boundary) {
            pos = value_pos;
            continue;
        }
        if (value_pos < header_value.size() && header_value[value_pos] == '"') {
            ++value_pos;
            const size_t close = header_value.find('"', value_pos);
            if (close == std::string::npos) {
                return {};
            }
            return header_value.substr(value_pos, close - value_pos);
        }
        size_t close = header_value.find(';', value_pos);
        if (close == std::string::npos) {
            close = header_value.size();
        }
        return trim(header_value.substr(value_pos, close - value_pos));
    }
    return {};
}

bool parse_part_headers(const std::string & header_block, multipart_part & part) {
    bool   has_disposition = false;
    size_t pos             = 0;
    while (pos < header_block.size()) {
        size_t eol = header_block.find("\r\n", pos);
        if (eol == std::string::npos) {
            eol = header_block.size();
        }
        const std::string line = header_block.substr(pos, eol - pos);
        pos                    = eol + 2;

        const size_t colon = line.find(':');
        if (colon == std::string::npos) {
            return false;
        }
        const std::string name  = to_lower(trim(line.substr(0, colon)));
        const std::string value = trim(line.substr(colon + 1));

        if (name == "content-disposition") {
            has_disposition = true;
            part.name       = header_param(value, "name");
            part.filename   = header_param(value, "filename");
        } else if (name == "content-type") {
            part.content_type = value;
        }
    }
    return has_disposition;
}

}  // namespace

multipart_state multipart_parse(const std::string &           content_type,
                                const std::string &           body,
                                std::vector<multipart_part> & out) {
    out.clear();

    std::string boundary;
    if (!extract_boundary(content_type, boundary)) {
        return multipart_state::no_boundary;
    }

    const std::string delimiter = "--" + boundary;

    size_t cursor = body.find(delimiter);
    if (cursor == std::string::npos) {
        return multipart_state::malformed;
    }
    cursor += delimiter.size();

    for (;;) {
        if (body.compare(cursor, 2, "--") == 0) {
            return multipart_state::ok;  // closing delimiter
        }
        if (body.compare(cursor, 2, "\r\n") != 0) {
            return multipart_state::malformed;
        }
        cursor += 2;

        const size_t next = body.find("\r\n" + delimiter, cursor);
        if (next == std::string::npos) {
            return multipart_state::malformed;
        }

        const std::string raw_part = body.substr(cursor, next - cursor);

        multipart_part part;
        std::string    header_block;
        std::string    data;
        if (raw_part.compare(0, 2, "\r\n") == 0) {
            // No part headers at all: an unnamed payload cannot be addressed.
            data = raw_part.substr(2);
            header_block.clear();
        } else {
            const size_t split = raw_part.find("\r\n\r\n");
            if (split == std::string::npos) {
                return multipart_state::malformed;
            }
            header_block = raw_part.substr(0, split);
            data         = raw_part.substr(split + 4);
            if (!parse_part_headers(header_block, part)) {
                return multipart_state::malformed;
            }
        }
        part.data = data;
        if (!part.name.empty()) {
            out.push_back(part);
        }

        cursor = next + 2 + delimiter.size();
    }
}

}  // namespace transcribe_server
