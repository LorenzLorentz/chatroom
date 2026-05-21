#ifndef CHATROOM_CLIENT_CHAT_CLIENT_H
#define CHATROOM_CLIENT_CHAT_CLIENT_H

#include "comm/protocol.h"
#include "comm/socket.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace chat {
namespace client {

class ChatClient {
public:
    ChatClient();
    ~ChatClient();

    bool connect_to(const std::string& host, std::uint16_t port, std::string& error);
    void stop();
    int run_interactive();
    int run_script(const std::string& path);

private:
    bool process_line(const std::string& line);
    comm::Frame request(const std::string& command, const comm::Fields& fields, int timeout_ms);
    bool send_request_only(const std::string& command, const comm::Fields& fields, std::string& request_id);
    void receive_loop();
    void handle_event(const comm::Frame& event);
    void print_response(const comm::Frame& response) const;
    void print_help() const;
    bool send_file(const std::string& room, const std::string& path);
    std::string next_request_id();

    comm::Socket socket_;
    std::atomic<bool> running_;
    std::thread receiver_;
    std::mutex send_mutex_;
    std::mutex response_mutex_;
    std::condition_variable response_cv_;
    std::map<std::string, comm::Frame> responses_;
    std::atomic<std::uint64_t> next_request_;
};

}  // namespace client
}  // namespace chat

#endif
