#include "comm/base64.h"

#include <array>

namespace chat {
namespace comm {

namespace {

const char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int decode_value(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return ch - 'A';
    }
    if (ch >= 'a' && ch <= 'z') {
        return ch - 'a' + 26;
    }
    if (ch >= '0' && ch <= '9') {
        return ch - '0' + 52;
    }
    if (ch == '+') {
        return 62;
    }
    if (ch == '/') {
        return 63;
    }
    return -1;
}

}  // namespace

std::string base64_encode(const std::string& input) {
    std::string output;
    output.reserve(((input.size() + 2) / 3) * 4);

    for (std::size_t i = 0; i < input.size(); i += 3) {
        unsigned char b0 = static_cast<unsigned char>(input[i]);
        unsigned char b1 = i + 1 < input.size() ? static_cast<unsigned char>(input[i + 1]) : 0;
        unsigned char b2 = i + 2 < input.size() ? static_cast<unsigned char>(input[i + 2]) : 0;

        output.push_back(kAlphabet[b0 >> 2]);
        output.push_back(kAlphabet[((b0 & 0x03) << 4) | (b1 >> 4)]);
        output.push_back(i + 1 < input.size() ? kAlphabet[((b1 & 0x0F) << 2) | (b2 >> 6)] : '=');
        output.push_back(i + 2 < input.size() ? kAlphabet[b2 & 0x3F] : '=');
    }

    return output;
}

bool base64_decode(const std::string& input, std::string& output) {
    if (input.size() % 4 != 0) {
        return false;
    }

    output.clear();
    output.reserve((input.size() / 4) * 3);

    for (std::size_t i = 0; i < input.size(); i += 4) {
        std::array<int, 4> value;
        for (std::size_t j = 0; j < 4; ++j) {
            char ch = input[i + j];
            if (ch == '=') {
                value[j] = -2;
            } else {
                value[j] = decode_value(static_cast<unsigned char>(ch));
                if (value[j] < 0) {
                    return false;
                }
            }
        }

        if (value[0] < 0 || value[1] < 0) {
            return false;
        }
        if (value[2] == -2 && value[3] != -2) {
            return false;
        }

        unsigned char b0 = static_cast<unsigned char>((value[0] << 2) | (value[1] >> 4));
        output.push_back(static_cast<char>(b0));

        if (value[2] != -2) {
            unsigned char b1 = static_cast<unsigned char>(((value[1] & 0x0F) << 4) | (value[2] >> 2));
            output.push_back(static_cast<char>(b1));
        }
        if (value[3] != -2) {
            unsigned char b2 = static_cast<unsigned char>(((value[2] & 0x03) << 6) | value[3]);
            output.push_back(static_cast<char>(b2));
        }
    }

    return true;
}

}  // namespace comm
}  // namespace chat
