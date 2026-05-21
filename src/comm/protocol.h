#ifndef CHATROOM_COMM_PROTOCOL_H
#define CHATROOM_COMM_PROTOCOL_H

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace chat {
namespace comm {

using Fields = std::map<std::string, std::string>;

class ProtocolError : public std::runtime_error {
public:
    explicit ProtocolError(const std::string& message);
};

enum class ResponseCode {
    Ok = 200,
    Created = 201,
    NeedAuth = 331,
    BadRequest = 400,
    Unauthorized = 401,
    Forbidden = 403,
    NotFound = 404,
    Conflict = 409,
    ServerBusy = 421,
    ConnectionLost = 426,
    TransferFailed = 451,
    ServerError = 500
};

struct Frame {
    Fields fields;

    bool has(const std::string& key) const;
    std::string get(const std::string& key) const;
    std::string get_or(const std::string& key, const std::string& fallback) const;
};

std::string encode_payload(const Frame& frame);
Frame decode_payload(const std::string& payload);

Frame make_request(const std::string& request_id, const std::string& command);
Frame make_response(const std::string& request_id, ResponseCode code, const std::string& message);
Frame make_event(const std::string& event);

std::string code_to_string(ResponseCode code);
std::string percent_encode(const std::string& value);
std::string percent_decode(const std::string& value);
std::vector<std::string> split_csv(const std::string& value);
std::string join_csv(const std::vector<std::string>& values);
bool is_valid_name(const std::string& value, std::size_t max_length);
bool parse_u64(const std::string& value, unsigned long long& parsed);

}  // namespace comm
}  // namespace chat

#endif
