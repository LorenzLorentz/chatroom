#ifndef CHATROOM_COMM_SOCKET_H
#define CHATROOM_COMM_SOCKET_H

#include <cstdint>
#include <string>

namespace chat {
namespace comm {

class Socket {
public:
    Socket();
    explicit Socket(int fd);
    ~Socket();

    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    static Socket connect_to(const std::string& host, std::uint16_t port, std::string& error);
    static Socket listen_on(const std::string& host, std::uint16_t port, int backlog, std::string& error);

    bool is_valid() const;
    int fd() const;
    Socket accept_one(std::string& error) const;
    bool send_frame(const std::string& payload);
    bool receive_frame(std::string& payload);
    void shutdown_both();
    void close();

private:
    bool send_all(const char* data, std::size_t size);
    bool receive_all(char* data, std::size_t size);

    int fd_;
};

}  // namespace comm
}  // namespace chat

#endif
