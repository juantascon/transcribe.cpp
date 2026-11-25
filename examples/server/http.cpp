// http.cpp - implementation of the example server's HTTP/1.1 subset.

#include "http.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace transcribe_server {

namespace {

constexpr size_t k_max_header_bytes = 32 * 1024;

// Case-insensitive ASCII compare for header names (HTTP field names are
// case-insensitive; every real client sends a different casing than we do).
bool name_equals(const std::string & lower_name, const char * name) {
    const size_t n = std::strlen(name);
    if (lower_name.size() != n) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (lower_name[i] != c) {
            return false;
        }
    }
    return true;
}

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

// Split "METHOD TARGET VERSION"; returns false on anything malformed.
bool parse_request_line(const std::string & line, std::string & method, std::string & target) {
    const size_t first_space = line.find(' ');
    if (first_space == std::string::npos || first_space == 0) {
        return false;
    }
    const size_t second_space = line.find(' ', first_space + 1);
    if (second_space == std::string::npos || second_space == first_space + 1) {
        return false;
    }
    const std::string version = line.substr(second_space + 1);
    if (version.compare(0, 5, "HTTP/") != 0) {
        return false;
    }
    method = line.substr(0, first_space);
    target = line.substr(first_space + 1, second_space - first_space - 1);
    return true;
}

}  // namespace

parse_state http_parse_request(const std::string & buffer, size_t max_body, http_request & out) {
    out = http_request();

    const size_t header_end = buffer.find("\r\n\r\n");
    if (header_end == std::string::npos) {
        if (buffer.size() > k_max_header_bytes) {
            return parse_state::bad_request;
        }
        return parse_state::incomplete;
    }
    if (header_end > k_max_header_bytes) {
        return parse_state::bad_request;
    }

    const std::string head = buffer.substr(0, header_end);
    size_t            pos  = 0;

    const size_t      line_end     = head.find("\r\n");
    const std::string request_line = line_end == std::string::npos ? head : head.substr(0, line_end);
    if (!parse_request_line(request_line, out.method, out.path)) {
        return parse_state::bad_request;
    }
    pos = line_end == std::string::npos ? head.size() : line_end + 2;

    const size_t query_pos = out.path.find('?');
    if (query_pos != std::string::npos) {
        out.query = out.path.substr(query_pos + 1);
        out.path  = out.path.substr(0, query_pos);
    }

    bool expect_continue    = false;
    bool has_content_length = false;
    while (pos < head.size()) {
        const size_t      eol  = head.find("\r\n", pos);
        const size_t      end  = eol == std::string::npos ? head.size() : eol;
        const std::string line = head.substr(pos, end - pos);
        pos                    = end + 2;

        if (line.empty()) {
            continue;
        }
        if (line[0] == ' ' || line[0] == '\t') {
            // Obsolete line folding: not worth supporting.
            return parse_state::bad_request;
        }
        const size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) {
            return parse_state::bad_request;
        }
        const std::string name  = to_lower(line.substr(0, colon));
        const std::string value = trim(line.substr(colon + 1));

        if (name_equals(name, "content-length")) {
            char *                   parse_end = nullptr;
            const unsigned long long parsed    = std::strtoull(value.c_str(), &parse_end, 10);
            if (parse_end == nullptr || *parse_end != '\0' || value.empty()) {
                return parse_state::bad_request;
            }
            out.content_length = static_cast<size_t>(parsed);
            has_content_length = true;
        } else if (name_equals(name, "content-type")) {
            out.content_type = value;
        } else if (name_equals(name, "authorization")) {
            out.authorization = value;
        } else if (name_equals(name, "transfer-encoding")) {
            return parse_state::unsupported_transfer;
        } else if (name_equals(name, "expect")) {
            expect_continue = to_lower(value) == "100-continue";
        }
    }

    if (!has_content_length) {
        // Only bodiless methods may omit it; a POST without framing is a
        // malformed request, not an empty one.
        if (out.method != "GET" && out.method != "HEAD" && out.method != "DELETE") {
            return parse_state::bad_request;
        }
        out.content_length = 0;
    }
    if (out.content_length > max_body) {
        return parse_state::too_large;
    }

    const size_t body_start = header_end + 4;
    const size_t available  = buffer.size() - body_start;
    if (available < out.content_length) {
        return expect_continue ? parse_state::need_continue : parse_state::incomplete;
    }

    out.body = buffer.substr(body_start, out.content_length);
    return parse_state::ok;
}

std::string http_serialize(const http_response & res) {
    std::string out = "HTTP/1.1 ";
    out += std::to_string(res.status);
    out += ' ';
    out += http_reason(res.status);
    out += "\r\nContent-Type: ";
    out += res.content_type;
    out += "\r\nContent-Length: ";
    out += std::to_string(res.body.size());
    out += "\r\nConnection: close\r\n\r\n";
    out += res.body;
    return out;
}

const char * http_reason(int status) {
    switch (status) {
        case 100:
            return "Continue";
        case 200:
            return "OK";
        case 204:
            return "No Content";
        case 400:
            return "Bad Request";
        case 401:
            return "Unauthorized";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 413:
            return "Payload Too Large";
        case 500:
            return "Internal Server Error";
        default:
            return "Unknown";
    }
}

}  // namespace transcribe_server
