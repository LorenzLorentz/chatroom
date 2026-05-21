#ifndef CHATROOM_COMM_BASE64_H
#define CHATROOM_COMM_BASE64_H

#include <string>

namespace chat {
namespace comm {

std::string base64_encode(const std::string& input);
bool base64_decode(const std::string& input, std::string& output);

}  // namespace comm
}  // namespace chat

#endif
