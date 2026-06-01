#include "client/chat_client.h"

#include "comm/base64.h"
#include "comm/sha256.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

namespace chat {
namespace client {

namespace {

std::string trim(const std::string& value) {
    std::size_t begin = value.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return "";
    }
    std::size_t end = value.find_last_not_of(" \t\r\n");
    return value.substr(begin, end - begin + 1);
}

std::vector<std::string> split_limit(const std::string& value, std::size_t max_parts) {
    std::vector<std::string> parts;
    std::size_t pos = 0;
    while (parts.size() + 1 < max_parts) {
        std::size_t next = value.find_first_of(" \t", pos);
        if (next == std::string::npos) {
            break;
        }
        if (next > pos) {
            parts.push_back(value.substr(pos, next - pos));
        }
        pos = value.find_first_not_of(" \t", next);
        if (pos == std::string::npos) {
            return parts;
        }
    }
    std::string tail = trim(value.substr(pos));
    if (!tail.empty()) {
        parts.push_back(tail);
    }
    return parts;
}

std::string basename_of(const std::string& path) {
    std::size_t pos = path.find_last_of("/\\");
    if (pos == std::string::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

bool read_file(const std::string& path, std::string& data) {
    std::ifstream input(path.c_str(), std::ios::binary);
    if (!input) {
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    data = buffer.str();
    return true;
}

}  // namespace

ChatClient::ChatClient()
    : running_(false),
      next_request_(1) {}

ChatClient::~ChatClient() {
    stop();
}

bool ChatClient::connect_to(const std::string& host, std::uint16_t port, std::string& error) {
    socket_ = comm::Socket::connect_to(host, port, error);
    if (!socket_.is_valid()) {
        return false;
    }
    running_.store(true);
    receiver_ = std::thread(&ChatClient::receive_loop, this);
    return true;
}

void ChatClient::stop() {
    bool was_running = running_.exchange(false);
    if (socket_.is_valid()) {
        socket_.shutdown_both();
    }
    if (receiver_.joinable()) {
        receiver_.join();
    }
    if (was_running) {
        socket_.close();
    }
}

int ChatClient::run_interactive() {
    print_help();
    std::string line;
    while (running_.load() && std::getline(std::cin, line)) {
        if (!process_line(line)) {
            break;
        }
    }
    stop();
    return 0;
}

int ChatClient::run_script(const std::string& path) {
    std::ifstream input(path.c_str());
    if (!input) {
        std::cerr << "cannot open script: " << path << std::endl;
        stop();
        return 1;
    }
    std::string line;
    while (running_.load() && std::getline(input, line)) {
        if (!process_line(line)) {
            break;
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    stop();
    return 0;
}

bool ChatClient::process_line(const std::string& raw_line) {
    std::string line = trim(raw_line);
    if (line.empty() || line[0] == '#') {
        return true;
    }
    if (line == "/quit" || line == "/exit") {
        return false;
    }
    if (line == "/help") {
        print_help();
        return true;
    }

    std::vector<std::string> command_parts = split_limit(line, 2);
    if (command_parts.empty()) {
        return true;
    }

    std::vector<std::string> parts = split_limit(line, command_parts[0] == "/send" ? 3 : 4);
    if (parts.empty()) {
        return true;
    }

    comm::Fields fields;
    comm::Frame response;
    if (parts[0] == "/register" && parts.size() == 3) {
        fields["user"] = parts[1];
        fields["password"] = parts[2];
        response = request("REGISTER", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/login" && parts.size() == 3) {
        fields["user"] = parts[1];
        fields["password"] = parts[2];
        response = request("LOGIN", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/logout" && parts.size() == 1) {
        response = request("LOGOUT", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/create" && parts.size() == 2) {
        fields["room"] = parts[1];
        response = request("CREATE", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/join" && parts.size() == 2) {
        fields["room"] = parts[1];
        response = request("JOIN", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/leave" && parts.size() == 2) {
        fields["room"] = parts[1];
        response = request("LEAVE", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/send" && parts.size() == 3) {
        fields["room"] = parts[1];
        fields["text"] = parts[2];
        response = request("SEND", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/at" && parts.size() == 4) {
        fields["room"] = parts[1];
        fields["mentions"] = parts[2];
        fields["text"] = parts[3];
        response = request("SEND", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/quote" && parts.size() == 4) {
        fields["room"] = parts[1];
        fields["quote_id"] = parts[2];
        fields["text"] = parts[3];
        response = request("SEND", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/recall" && parts.size() == 3) {
        fields["message_id"] = parts[2];
        response = request("RECALL", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/forward" && parts.size() == 4) {
        fields["message_id"] = parts[2];
        fields["target_room"] = parts[3];
        response = request("FORWARD", fields, 3000);
        print_response(response);
    } else if (parts[0] == "/file" && parts.size() == 3) {
        send_file(parts[1], parts[2]);
    } else if (parts[0] == "/custom" && parts.size() >= 2) {
        fields["name"] = parts[1];
        fields["data"] = parts.size() >= 3 ? parts[2] : "";
        response = request("CUSTOM", fields, 3000);
        print_response(response);
    } else {
        std::cerr << "unknown command or invalid arguments. type /help" << std::endl;
    }

    return true;
}

comm::Frame ChatClient::request(const std::string& command, const comm::Fields& fields, int timeout_ms) {
    std::string request_id;
    if (!send_request_only(command, fields, request_id)) {
        comm::Frame response = comm::make_response("0", comm::ResponseCode::ConnectionLost, "send failed");
        return response;
    }

    std::unique_lock<std::mutex> lock(response_mutex_);
    bool ready = response_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&] {
        return responses_.find(request_id) != responses_.end() || !running_.load();
    });
    if (!ready) {
        return comm::make_response(request_id, comm::ResponseCode::ConnectionLost, "request timeout");
    }
    auto it = responses_.find(request_id);
    if (it == responses_.end()) {
        return comm::make_response(request_id, comm::ResponseCode::ConnectionLost, "connection closed");
    }
    comm::Frame response = it->second;
    responses_.erase(it);
    return response;
}

bool ChatClient::send_request_only(const std::string& command, const comm::Fields& fields, std::string& request_id) {
    request_id = next_request_id();
    comm::Frame frame = comm::make_request(request_id, command);
    for (const auto& item : fields) {
        frame.fields[item.first] = item.second;
    }

    std::string payload;
    try {
        payload = comm::encode_payload(frame);
    } catch (const std::exception& ex) {
        std::cerr << "encode failed: " << ex.what() << std::endl;
        return false;
    }

    std::lock_guard<std::mutex> lock(send_mutex_);
    return socket_.send_frame(payload);
}

void ChatClient::receive_loop() {
    std::string payload;
    while (running_.load() && socket_.receive_frame(payload)) {
        try {
            comm::Frame frame = comm::decode_payload(payload);
            std::string type = frame.get_or("type", "");
            if (type == "RESPONSE") {
                std::lock_guard<std::mutex> lock(response_mutex_);
                responses_[frame.get_or("request_id", "0")] = frame;
                response_cv_.notify_all();
            } else if (type == "EVENT") {
                handle_event(frame);
            }
        } catch (const std::exception& ex) {
            std::cerr << "invalid frame: " << ex.what() << std::endl;
        }
    }
    running_.store(false);
    response_cv_.notify_all();
}

void ChatClient::handle_event(const comm::Frame& event) {
    std::string name = event.get_or("event", "");
    if (name == "MESSAGE") {
        std::cout << "[" << event.get_or("room", "?") << "] "
                  << event.get_or("sender", "?") << ": "
                  << event.get_or("text", "");
        if (!event.get_or("message_id", "").empty()) {
            std::cout << " #" << event.get_or("message_id", "");
        }
        if (!event.get_or("quote_id", "").empty()) {
            std::cout << " quote=" << event.get_or("quote_id", "");
        }
        if (!event.get_or("forward_from", "").empty()) {
            std::cout << " forward=" << event.get_or("forward_from", "");
        }
        std::cout << std::endl;
    } else if (name == "RECALL") {
        std::cout << "[" << event.get_or("room", "?") << "] "
                  << event.get_or("sender", "?") << " recalled "
                  << event.get_or("message_id", "") << std::endl;
    } else if (name == "FILE_OFFER") {
        std::cout << "[" << event.get_or("room", "?") << "] "
                  << event.get_or("sender", "?") << " is sending file "
                  << event.get_or("filename", "") << " ("
                  << event.get_or("size", "0") << " bytes)" << std::endl;
    } else if (name == "FILE_DONE") {
        std::cout << "[" << event.get_or("room", "?") << "] file complete: "
                  << event.get_or("filename", "") << " checksum="
                  << event.get_or("checksum", "") << std::endl;
    } else {
        std::cout << "event " << name << std::endl;
    }
}

void ChatClient::print_response(const comm::Frame& response) const {
    std::cout << response.get_or("code", "0") << " " << response.get_or("message", "") << std::endl;
    if (response.has("message_id")) {
        std::cout << "message_id=" << response.get_or("message_id", "") << std::endl;
    }
    if (response.has("transfer_id")) {
        std::cout << "transfer_id=" << response.get_or("transfer_id", "") << std::endl;
    }
}

void ChatClient::print_help() const {
    std::cout << "commands:\n"
              << "  /register USER PASSWORD\n"
              << "  /login USER PASSWORD\n"
              << "  /logout\n"
              << "  /create ROOM\n"
              << "  /join ROOM\n"
              << "  /leave ROOM\n"
              << "  /send ROOM TEXT\n"
              << "  /at ROOM USER1,USER2 TEXT\n"
              << "  /quote ROOM MESSAGE_ID TEXT\n"
              << "  /recall ROOM MESSAGE_ID\n"
              << "  /forward ROOM MESSAGE_ID TARGET_ROOM\n"
              << "  /file ROOM PATH\n"
              << "  /custom NAME DATA\n"
              << "  /quit\n";
}

bool ChatClient::send_file(const std::string& room, const std::string& path) {
    std::string data;
    if (!read_file(path, data)) {
        std::cerr << "cannot read file: " << path << std::endl;
        return false;
    }

    comm::Fields offer;
    offer["room"] = room;
    offer["filename"] = basename_of(path);
    offer["size"] = std::to_string(data.size());
    offer["checksum"] = comm::sha256_hex(data);
    comm::Frame response = request("FILE_OFFER", offer, 3000);
    print_response(response);
    if (response.get_or("code", "") != "201") {
        return false;
    }

    std::string transfer_id = response.get_or("transfer_id", "");
    const std::size_t chunk_size = 4096;
    for (std::size_t offset = 0; offset < data.size(); offset += chunk_size) {
        comm::Fields chunk;
        chunk["transfer_id"] = transfer_id;
        chunk["seq"] = std::to_string(offset / chunk_size);
        chunk["data"] = comm::base64_encode(data.substr(offset, chunk_size));
        response = request("FILE_CHUNK", chunk, 5000);
        if (response.get_or("code", "") != "200") {
            print_response(response);
            return false;
        }
    }

    comm::Fields done;
    done["transfer_id"] = transfer_id;
    response = request("FILE_DONE", done, 5000);
    print_response(response);
    return response.get_or("code", "") == "200";
}

std::string ChatClient::next_request_id() {
    return "c" + std::to_string(next_request_.fetch_add(1));
}

}  // namespace client
}  // namespace chat
