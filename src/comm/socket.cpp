#include "comm/socket.h"

#include <cerrno>
#include <cstring>
#include <limits>
#include <sstream>

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace chat {
namespace comm {

namespace {

const std::uint32_t kMaxFrameSize = 16U * 1024U * 1024U;

std::string last_error(const std::string& prefix) {
    std::ostringstream out;
    out << prefix << ": " << std::strerror(errno);
    return out.str();
}

std::string port_to_string(std::uint16_t port) {
    return std::to_string(static_cast<unsigned>(port));
}

bool set_reuse_addr(int fd) {
    int yes = 1;
    return setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) == 0;
}

void set_no_sigpipe_if_supported(int fd) {
#ifdef SO_NOSIGPIPE
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#else
    (void)fd;
#endif
}

}  // namespace

Socket::Socket() : fd_(-1) {}

Socket::Socket(int fd) : fd_(fd) {
    if (fd_ >= 0) {
        set_no_sigpipe_if_supported(fd_);
    }
}

Socket::~Socket() {
    close();
}

Socket::Socket(Socket&& other) noexcept : fd_(other.fd_) {
    other.fd_ = -1;
}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = other.fd_;
        other.fd_ = -1;
    }
    return *this;
}

Socket Socket::connect_to(const std::string& host, std::uint16_t port, std::string& error) {
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* result = nullptr;
    int rc = getaddrinfo(host.c_str(), port_to_string(port).c_str(), &hints, &result);
    if (rc != 0) {
        error = std::string("getaddrinfo: ") + gai_strerror(rc);
        return Socket();
    }

    for (struct addrinfo* item = result; item != nullptr; item = item->ai_next) {
        int fd = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd < 0) {
            continue;
        }
        set_no_sigpipe_if_supported(fd);
        if (::connect(fd, item->ai_addr, item->ai_addrlen) == 0) {
            freeaddrinfo(result);
            return Socket(fd);
        }
        ::close(fd);
    }

    error = last_error("connect");
    freeaddrinfo(result);
    return Socket();
}

Socket Socket::listen_on(const std::string& host, std::uint16_t port, int backlog, std::string& error) {
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    struct addrinfo* result = nullptr;
    const char* host_ptr = host.empty() ? nullptr : host.c_str();
    int rc = getaddrinfo(host_ptr, port_to_string(port).c_str(), &hints, &result);
    if (rc != 0) {
        error = std::string("getaddrinfo: ") + gai_strerror(rc);
        return Socket();
    }

    for (struct addrinfo* item = result; item != nullptr; item = item->ai_next) {
        int fd = ::socket(item->ai_family, item->ai_socktype, item->ai_protocol);
        if (fd < 0) {
            continue;
        }
        set_reuse_addr(fd);
        set_no_sigpipe_if_supported(fd);
        if (::bind(fd, item->ai_addr, item->ai_addrlen) == 0 && ::listen(fd, backlog) == 0) {
            freeaddrinfo(result);
            return Socket(fd);
        }
        ::close(fd);
    }

    error = last_error("bind/listen");
    freeaddrinfo(result);
    return Socket();
}

bool Socket::is_valid() const {
    return fd_ >= 0;
}

int Socket::fd() const {
    return fd_;
}

Socket Socket::accept_one(std::string& error) const {
    for (;;) {
        int accepted = ::accept(fd_, nullptr, nullptr);
        if (accepted >= 0) {
            return Socket(accepted);
        }
        if (errno == EINTR) {
            continue;
        }
        error = last_error("accept");
        return Socket();
    }
}

bool Socket::send_frame(const std::string& payload) {
    if (payload.size() > kMaxFrameSize) {
        return false;
    }
    std::uint32_t size = htonl(static_cast<std::uint32_t>(payload.size()));
    const char* header = reinterpret_cast<const char*>(&size);
    return send_all(header, sizeof(size)) && send_all(payload.data(), payload.size());
}

bool Socket::receive_frame(std::string& payload) {
    std::uint32_t network_size = 0;
    char* header = reinterpret_cast<char*>(&network_size);
    if (!receive_all(header, sizeof(network_size))) {
        return false;
    }
    std::uint32_t size = ntohl(network_size);
    if (size > kMaxFrameSize) {
        return false;
    }
    payload.assign(size, '\0');
    if (size == 0) {
        return true;
    }
    return receive_all(&payload[0], size);
}

void Socket::shutdown_both() {
    if (fd_ >= 0) {
        ::shutdown(fd_, SHUT_RDWR);
    }
}

void Socket::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool Socket::send_all(const char* data, std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
        ssize_t rc = ::send(fd_, data + sent, size - sent, MSG_NOSIGNAL);
        if (rc > 0) {
            sent += static_cast<std::size_t>(rc);
            continue;
        }
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

bool Socket::receive_all(char* data, std::size_t size) {
    std::size_t received = 0;
    while (received < size) {
        ssize_t rc = ::recv(fd_, data + received, size - received, 0);
        if (rc > 0) {
            received += static_cast<std::size_t>(rc);
            continue;
        }
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

}  // namespace comm
}  // namespace chat
