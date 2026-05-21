#include "client/chat_client.h"

#include <csignal>
#include <cstdint>
#include <iostream>
#include <string>

namespace {

void print_usage(const char* program) {
    std::cerr << "usage: " << program << " [--host HOST] [--port PORT] [--script PATH]" << std::endl;
}

bool parse_port(const std::string& value, std::uint16_t& port) {
    if (value.empty()) {
        return false;
    }
    unsigned long parsed = 0;
    for (char ch : value) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        parsed = parsed * 10UL + static_cast<unsigned long>(ch - '0');
        if (parsed > 65535UL) {
            return false;
        }
    }
    port = static_cast<std::uint16_t>(parsed);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);
#endif

    std::string host = "127.0.0.1";
    std::uint16_t port = 5555;
    std::string script;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--port" && i + 1 < argc) {
            if (!parse_port(argv[++i], port)) {
                print_usage(argv[0]);
                return 2;
            }
        } else if (arg == "--script" && i + 1 < argc) {
            script = argv[++i];
        } else if (arg == "--help") {
            print_usage(argv[0]);
            return 0;
        } else {
            print_usage(argv[0]);
            return 2;
        }
    }

    chat::client::ChatClient client;
    std::string error;
    if (!client.connect_to(host, port, error)) {
        std::cerr << "connect failed: " << error << std::endl;
        return 1;
    }

    if (!script.empty()) {
        return client.run_script(script);
    }
    return client.run_interactive();
}
