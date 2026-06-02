#ifndef CHATROOM_CLIENT_CHAT_CLIENT_H
#define CHATROOM_CLIENT_CHAT_CLIENT_H

#include "comm/protocol.h"
#include "comm/socket.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#include <termios.h>
#endif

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
    struct UiMessage {
        std::string type;
        std::string room;
        std::string sender;
        std::string text;
        std::string message_id;
        std::string mentions;
        std::string quote_id;
        std::string forward_from;
        std::string filename;
        std::string size;
        std::string checksum;
        std::string time;
    };

    bool process_line(const std::string& line);
    comm::Frame request(const std::string& command, const comm::Fields& fields, int timeout_ms);
    bool send_request_only(const std::string& command, const comm::Fields& fields, std::string& request_id);
    void receive_loop();
    void handle_event(const comm::Frame& event);
    void print_response(const comm::Frame& response);
    void print_help();
    bool send_file(const std::string& room, const std::string& path);
    bool show_file_info(const std::string& file_id);
    bool save_file(const std::string& file_id, const std::string& path);
    std::string next_request_id();
    bool enable_raw_mode();
    void disable_raw_mode();
    bool read_interactive_line(std::string& line);
    void apply_response_state(const std::string& command, const comm::Fields& fields, const comm::Frame& response);
    void add_status_line(const std::string& line);
    void render_ui();
    void render_ui_locked();
    std::string current_room_snapshot() const;
    bool known_room(const std::string& room) const;

    comm::Socket socket_;
    std::atomic<bool> running_;
    std::thread receiver_;
    std::mutex send_mutex_;
    std::mutex response_mutex_;
    std::condition_variable response_cv_;
    std::map<std::string, comm::Frame> responses_;
    std::atomic<std::uint64_t> next_request_;

    std::atomic<bool> ui_enabled_;
    bool terminal_raw_;
    std::string host_;
    std::uint16_t port_;
    mutable std::mutex ui_mutex_;
    std::string current_user_;
    std::string current_room_;
    std::set<std::string> joined_rooms_;
    std::deque<UiMessage> messages_;
    std::deque<std::string> status_lines_;
    std::string input_buffer_;
#if !defined(_WIN32)
    struct termios original_termios_;
#endif
};

}  // namespace client
}  // namespace chat

#endif
