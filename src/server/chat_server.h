#ifndef CHATROOM_SERVER_CHAT_SERVER_H
#define CHATROOM_SERVER_CHAT_SERVER_H

#include "comm/protocol.h"
#include "comm/socket.h"

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace chat {
namespace server {

class ChatServer {
public:
    ChatServer(std::string host, std::uint16_t port);
    int run_forever();

private:
    struct Connection {
        Connection(std::uint64_t id, comm::Socket socket);

        bool is_authenticated() const;
        bool in_room(const std::string& room) const;
        std::string user() const;
        void authenticate(const std::string& user);
        bool deauthenticate(std::string& user);
        void join_room(const std::string& room);
        bool leave_room(const std::string& room);

        std::uint64_t id;
        comm::Socket socket;
        mutable std::mutex send_mutex;
        mutable std::mutex state_mutex;
        bool authenticated;
        std::string username;
        std::set<std::string> rooms;
    };

    struct UserRecord {
        std::string salt;
        std::string password_hash;
    };

    struct MessageRecord {
        std::string id;
        std::string sender;
        std::string room;
        std::string kind;
        std::string text;
        std::string mentions;
        std::string quote_id;
        std::string forward_from;
        std::string created_at;
        std::string filename;
        std::size_t file_size = 0;
        std::string checksum;
        std::string data;
        bool recalled;
    };

    struct FileTransfer {
        std::string id;
        std::string sender;
        std::string room;
        std::string filename;
        std::size_t expected_size;
        std::string expected_checksum;
        std::string data;
        bool done;
    };

    void handle_connection(std::shared_ptr<Connection> connection);
    void handle_request(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_register(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_login(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_logout(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_create(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_join(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_leave(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_send(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_recall(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_forward(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_file_offer(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_file_chunk(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_file_done(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_file_info(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_file_get(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    void handle_custom(const std::shared_ptr<Connection>& connection, const comm::Frame& request);

    bool require_auth(const std::shared_ptr<Connection>& connection, const comm::Frame& request);
    bool require_existing_room(const std::shared_ptr<Connection>& connection, const comm::Frame& request, const std::string& room);
    bool require_joined_room(const std::shared_ptr<Connection>& connection, const comm::Frame& request, const std::string& room);
    bool send_frame(const std::shared_ptr<Connection>& connection, const comm::Frame& frame);
    bool send_response(const std::shared_ptr<Connection>& connection, const std::string& request_id, comm::ResponseCode code, const std::string& message);
    bool send_response(comm::Frame& response, const std::shared_ptr<Connection>& connection);
    void broadcast_to_room(const std::string& room, const comm::Frame& event);
    std::vector<std::shared_ptr<Connection>> connections_in_room(const std::string& room);
    void remove_connection(std::uint64_t id);
    void cleanup_connections_locked();

    std::string next_message_id();
    std::string next_transfer_id();

    std::string host_;
    std::uint16_t port_;
    std::mutex mutex_;
    std::vector<std::weak_ptr<Connection>> connections_;
    std::unordered_map<std::string, UserRecord> users_;
    std::unordered_map<std::string, std::uint64_t> active_users_;
    std::unordered_map<std::string, MessageRecord> messages_;
    std::unordered_map<std::string, FileTransfer> transfers_;
    std::set<std::string> rooms_;
    std::atomic<std::uint64_t> next_connection_id_;
    std::atomic<std::uint64_t> next_message_id_;
    std::atomic<std::uint64_t> next_transfer_id_;
};

}  // namespace server
}  // namespace chat

#endif
