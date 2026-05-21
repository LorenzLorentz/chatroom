#ifndef CHATROOM_COMM_SHA256_H
#define CHATROOM_COMM_SHA256_H

#include <string>

namespace chat {
namespace comm {

std::string sha256_hex(const std::string& input);
std::string random_hex(std::size_t bytes);

}  // namespace comm
}  // namespace chat

#endif
