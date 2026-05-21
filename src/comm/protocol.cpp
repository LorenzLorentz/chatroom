#include "comm/protocol.h"

#include <cctype>
#include <iomanip>
#include <sstream>

namespace chat {
namespace comm {

namespace {

const char* kMagic = "CHAT/1";

bool is_unreserved(unsigned char ch) {
    return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~';
}

int hex_value(char ch) {
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

bool is_valid_key(const std::string& key) {
    if (key.empty()) {
        return false;
    }
    for (char ch : key) {
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_') {
            return false;
        }
    }
    return true;
}

}  // namespace

ProtocolError::ProtocolError(const std::string& message) : std::runtime_error(message) {}

bool Frame::has(const std::string& key) const {
    return fields.find(key) != fields.end();
}

std::string Frame::get(const std::string& key) const {
    auto it = fields.find(key);
    if (it == fields.end()) {
        throw ProtocolError("missing field: " + key);
    }
    return it->second;
}

std::string Frame::get_or(const std::string& key, const std::string& fallback) const {
    auto it = fields.find(key);
    if (it == fields.end()) {
        return fallback;
    }
    return it->second;
}

std::string percent_encode(const std::string& value) {
    std::ostringstream out;
    out << std::uppercase << std::hex;
    for (unsigned char ch : value) {
        if (is_unreserved(ch)) {
            out << static_cast<char>(ch);
        } else {
            out << '%' << std::setw(2) << std::setfill('0') << static_cast<int>(ch);
        }
    }
    return out.str();
}

std::string percent_decode(const std::string& value) {
    std::string out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] != '%') {
            out.push_back(value[i]);
            continue;
        }
        if (i + 2 >= value.size()) {
            throw ProtocolError("truncated percent escape");
        }
        int high = hex_value(value[i + 1]);
        int low = hex_value(value[i + 2]);
        if (high < 0 || low < 0) {
            throw ProtocolError("invalid percent escape");
        }
        out.push_back(static_cast<char>((high << 4) | low));
        i += 2;
    }
    return out;
}

std::string encode_payload(const Frame& frame) {
    std::ostringstream out;
    out << kMagic << '\n';
    for (const auto& item : frame.fields) {
        if (!is_valid_key(item.first)) {
            throw ProtocolError("invalid field key: " + item.first);
        }
        out << item.first << '=' << percent_encode(item.second) << '\n';
    }
    return out.str();
}

Frame decode_payload(const std::string& payload) {
    std::istringstream in(payload);
    std::string line;
    if (!std::getline(in, line)) {
        throw ProtocolError("empty payload");
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (line != kMagic) {
        throw ProtocolError("invalid protocol magic");
    }

    Frame frame;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        std::size_t pos = line.find('=');
        if (pos == std::string::npos) {
            throw ProtocolError("invalid field line");
        }
        std::string key = line.substr(0, pos);
        if (!is_valid_key(key)) {
            throw ProtocolError("invalid field key");
        }
        frame.fields[key] = percent_decode(line.substr(pos + 1));
    }
    return frame;
}

Frame make_request(const std::string& request_id, const std::string& command) {
    Frame frame;
    frame.fields["type"] = "REQUEST";
    frame.fields["version"] = "1";
    frame.fields["request_id"] = request_id;
    frame.fields["command"] = command;
    return frame;
}

Frame make_response(const std::string& request_id, ResponseCode code, const std::string& message) {
    Frame frame;
    frame.fields["type"] = "RESPONSE";
    frame.fields["version"] = "1";
    frame.fields["request_id"] = request_id;
    frame.fields["code"] = code_to_string(code);
    frame.fields["message"] = message;
    return frame;
}

Frame make_event(const std::string& event) {
    Frame frame;
    frame.fields["type"] = "EVENT";
    frame.fields["version"] = "1";
    frame.fields["event"] = event;
    return frame;
}

std::string code_to_string(ResponseCode code) {
    return std::to_string(static_cast<int>(code));
}

std::vector<std::string> split_csv(const std::string& value) {
    std::vector<std::string> result;
    std::string current;
    std::istringstream in(value);
    while (std::getline(in, current, ',')) {
        if (!current.empty()) {
            result.push_back(current);
        }
    }
    return result;
}

std::string join_csv(const std::vector<std::string>& values) {
    std::ostringstream out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << values[i];
    }
    return out.str();
}

bool is_valid_name(const std::string& value, std::size_t max_length) {
    if (value.empty() || value.size() > max_length) {
        return false;
    }
    for (char ch : value) {
        unsigned char uch = static_cast<unsigned char>(ch);
        if (!std::isalnum(uch) && ch != '_' && ch != '-') {
            return false;
        }
    }
    return true;
}

bool parse_u64(const std::string& value, unsigned long long& parsed) {
    if (value.empty()) {
        return false;
    }
    unsigned long long result = 0;
    for (char ch : value) {
        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
        unsigned digit = static_cast<unsigned>(ch - '0');
        unsigned long long next = result * 10ULL + digit;
        if (next < result) {
            return false;
        }
        result = next;
    }
    parsed = result;
    return true;
}

}  // namespace comm
}  // namespace chat
