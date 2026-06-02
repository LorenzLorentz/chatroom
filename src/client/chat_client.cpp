#include "client/chat_client.h"

#include "comm/base64.h"
#include "comm/sha256.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cctype>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

#if !defined(_WIN32)
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace chat {
namespace client {

namespace {

const std::size_t kMaxUiMessages = 300;
const std::size_t kMaxStatusLines = 8;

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

std::size_t command_max_parts(const std::string& command) {
    if (command == "/send" || command == "/custom") {
        return 3;
    }
    if (command == "/fileinfo") {
        return 2;
    }
    if (command == "/save") {
        return 3;
    }
    return 4;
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

bool write_file(const std::string& path, const std::string& data) {
    std::ofstream output(path.c_str(), std::ios::binary);
    if (!output) {
        return false;
    }
    output.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(output);
}

bool decode_file_data(const std::string& encoded, const std::string& encoding, std::string& data) {
    if (encoding == "base64url") {
        std::string normalized = encoded;
        std::replace(normalized.begin(), normalized.end(), '-', '+');
        std::replace(normalized.begin(), normalized.end(), '_', '/');
        return comm::base64_decode(normalized, data);
    }
    return comm::base64_decode(encoded, data);
}

bool success_response(const comm::Frame& response) {
    std::string code = response.get_or("code", "");
    return !code.empty() && code[0] == '2';
}

std::string now_hhmm() {
    std::time_t raw = std::time(nullptr);
    char buffer[8];
    struct tm time_info;
#if defined(_WIN32)
    localtime_s(&time_info, &raw);
#else
    localtime_r(&raw, &time_info);
#endif
    std::strftime(buffer, sizeof(buffer), "%H:%M", &time_info);
    return std::string(buffer);
}

std::string event_time(const comm::Frame& event) {
    std::string created_at = event.get_or("created_at", "");
    if (created_at.size() >= 16) {
        return created_at.substr(11, 5);
    }
    return now_hhmm();
}

std::string sanitize_text(const std::string& value) {
    std::string result;
    result.reserve(value.size());
    for (unsigned char ch : value) {
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            result.push_back(' ');
        } else if (ch >= 32 && ch != 127) {
            result.push_back(static_cast<char>(ch));
        }
    }
    return result;
}

std::string repeat_char(char ch, std::size_t count) {
    return std::string(count, ch);
}

std::string fit_text(const std::string& raw, std::size_t width) {
    std::string value = sanitize_text(raw);
    if (value.size() <= width) {
        return value + repeat_char(' ', width - value.size());
    }
    if (width == 0) {
        return "";
    }
    if (width == 1) {
        return "~";
    }
    return value.substr(0, width - 1) + "~";
}

std::vector<std::string> wrap_text(const std::string& raw, std::size_t width) {
    std::vector<std::string> lines;
    std::string value = sanitize_text(raw);
    if (width == 0) {
        return lines;
    }
    if (value.empty()) {
        lines.push_back("");
        return lines;
    }

    std::size_t pos = 0;
    while (pos < value.size()) {
        std::size_t remaining = value.size() - pos;
        if (remaining <= width) {
            lines.push_back(value.substr(pos));
            break;
        }

        std::size_t take = width;
        std::size_t space = value.rfind(' ', pos + width);
        if (space != std::string::npos && space > pos && space - pos >= width / 2) {
            take = space - pos;
        }
        lines.push_back(value.substr(pos, take));
        pos += take;
        while (pos < value.size() && value[pos] == ' ') {
            ++pos;
        }
    }
    return lines;
}

void append_wrapped(std::vector<std::string>& target, const std::string& text, std::size_t width) {
    std::vector<std::string> wrapped = wrap_text(text, width);
    target.insert(target.end(), wrapped.begin(), wrapped.end());
}

void terminal_size(int& rows, int& cols) {
    rows = 28;
    cols = 100;
#if !defined(_WIN32)
    struct winsize size;
    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0) {
        if (size.ws_row > 0) {
            rows = static_cast<int>(size.ws_row);
        }
        if (size.ws_col > 0) {
            cols = static_cast<int>(size.ws_col);
        }
    }
#endif
}

}  // namespace

ChatClient::ChatClient()
    : running_(false),
      next_request_(1),
      ui_enabled_(false),
      terminal_raw_(false),
      port_(0),
      current_room_("general") {
    joined_rooms_.insert("general");
}

ChatClient::~ChatClient() {
    stop();
}

bool ChatClient::connect_to(const std::string& host, std::uint16_t port, std::string& error) {
    socket_ = comm::Socket::connect_to(host, port, error);
    if (!socket_.is_valid()) {
        return false;
    }
    host_ = host;
    port_ = port;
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
    ui_enabled_.store(true);

    if (enable_raw_mode()) {
        add_status_line("connected. type /help for commands, /quit to exit");
        render_ui();
        std::string line;
        while (running_.load() && read_interactive_line(line)) {
            if (!process_line(line)) {
                break;
            }
        }
        disable_raw_mode();
    } else {
        ui_enabled_.store(false);
        print_help();
        std::string line;
        while (running_.load() && std::getline(std::cin, line)) {
            if (!process_line(line)) {
                break;
            }
        }
    }
    stop();
    ui_enabled_.store(false);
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
    if (line.empty() || (!ui_enabled_.load() && line[0] == '#')) {
        return true;
    }
    if (line == "/quit" || line == "/exit") {
        return false;
    }
    if (line == "/help") {
        print_help();
        return true;
    }

    if (ui_enabled_.load() && line[0] != '/') {
        comm::Fields fields;
        fields["room"] = current_room_snapshot();
        fields["text"] = line;
        comm::Frame response = request("SEND", fields, 3000);
        apply_response_state("SEND", fields, response);
        print_response(response);
        return true;
    }

    std::vector<std::string> command_parts = split_limit(line, 2);
    if (command_parts.empty()) {
        return true;
    }

    std::vector<std::string> parts = split_limit(line, command_max_parts(command_parts[0]));
    if (parts.empty()) {
        return true;
    }

    if (ui_enabled_.load() && parts[0] == "/room" && parts.size() == 2) {
        if (known_room(parts[1])) {
            {
                std::lock_guard<std::mutex> lock(ui_mutex_);
                current_room_ = parts[1];
            }
            add_status_line("switched to #" + parts[1]);
        } else {
            add_status_line("room is not joined locally: " + parts[1]);
        }
        render_ui();
        return true;
    }

    if (ui_enabled_.load() && parts[0] == "/rooms" && parts.size() == 1) {
        std::ostringstream line_buffer;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            line_buffer << "joined rooms:";
            for (const auto& room : joined_rooms_) {
                line_buffer << " #" << room;
            }
        }
        add_status_line(line_buffer.str());
        render_ui();
        return true;
    }

    comm::Fields fields;
    comm::Frame response;
    if (parts[0] == "/register" && parts.size() == 3) {
        fields["user"] = parts[1];
        fields["password"] = parts[2];
        response = request("REGISTER", fields, 3000);
        apply_response_state("REGISTER", fields, response);
        print_response(response);
    } else if (parts[0] == "/login" && parts.size() == 3) {
        fields["user"] = parts[1];
        fields["password"] = parts[2];
        response = request("LOGIN", fields, 3000);
        apply_response_state("LOGIN", fields, response);
        print_response(response);
    } else if (parts[0] == "/logout" && parts.size() == 1) {
        response = request("LOGOUT", fields, 3000);
        apply_response_state("LOGOUT", fields, response);
        print_response(response);
    } else if (parts[0] == "/create" && parts.size() == 2) {
        fields["room"] = parts[1];
        response = request("CREATE", fields, 3000);
        apply_response_state("CREATE", fields, response);
        print_response(response);
    } else if (parts[0] == "/join" && parts.size() == 2) {
        fields["room"] = parts[1];
        response = request("JOIN", fields, 3000);
        apply_response_state("JOIN", fields, response);
        print_response(response);
    } else if (parts[0] == "/leave" && parts.size() == 2) {
        fields["room"] = parts[1];
        response = request("LEAVE", fields, 3000);
        apply_response_state("LEAVE", fields, response);
        print_response(response);
    } else if (ui_enabled_.load() && parts[0] == "/send" &&
               (parts.size() == 2 || (parts.size() == 3 && !known_room(parts[1])))) {
        fields["room"] = current_room_snapshot();
        fields["text"] = command_parts.size() >= 2 ? command_parts[1] : "";
        response = request("SEND", fields, 3000);
        apply_response_state("SEND", fields, response);
        print_response(response);
    } else if (parts[0] == "/send" && parts.size() == 3) {
        fields["room"] = parts[1];
        fields["text"] = parts[2];
        response = request("SEND", fields, 3000);
        apply_response_state("SEND", fields, response);
        print_response(response);
    } else if (ui_enabled_.load() && parts[0] == "/at" && parts.size() >= 3 && !known_room(parts[1])) {
        std::vector<std::string> contextual = split_limit(line, 3);
        if (contextual.size() == 3) {
            fields["room"] = current_room_snapshot();
            fields["mentions"] = contextual[1];
            fields["text"] = contextual[2];
            response = request("SEND", fields, 3000);
            apply_response_state("SEND", fields, response);
            print_response(response);
        } else {
            add_status_line("usage: /at USER1,USER2 TEXT");
            render_ui();
        }
    } else if (parts[0] == "/at" && parts.size() == 4) {
        fields["room"] = parts[1];
        fields["mentions"] = parts[2];
        fields["text"] = parts[3];
        response = request("SEND", fields, 3000);
        apply_response_state("SEND", fields, response);
        print_response(response);
    } else if (ui_enabled_.load() && parts[0] == "/quote" && parts.size() >= 3 && !known_room(parts[1])) {
        std::vector<std::string> contextual = split_limit(line, 3);
        if (contextual.size() == 3) {
            fields["room"] = current_room_snapshot();
            fields["quote_id"] = contextual[1];
            fields["text"] = contextual[2];
            response = request("SEND", fields, 3000);
            apply_response_state("SEND", fields, response);
            print_response(response);
        } else {
            add_status_line("usage: /quote MESSAGE_ID TEXT");
            render_ui();
        }
    } else if (parts[0] == "/quote" && parts.size() == 4) {
        fields["room"] = parts[1];
        fields["quote_id"] = parts[2];
        fields["text"] = parts[3];
        response = request("SEND", fields, 3000);
        apply_response_state("SEND", fields, response);
        print_response(response);
    } else if (ui_enabled_.load() && parts[0] == "/recall" && parts.size() == 2) {
        fields["message_id"] = parts[1];
        response = request("RECALL", fields, 3000);
        apply_response_state("RECALL", fields, response);
        print_response(response);
    } else if (parts[0] == "/recall" && parts.size() == 3) {
        fields["message_id"] = parts[2];
        response = request("RECALL", fields, 3000);
        apply_response_state("RECALL", fields, response);
        print_response(response);
    } else if (ui_enabled_.load() && parts[0] == "/forward" && parts.size() == 3) {
        fields["message_id"] = parts[1];
        fields["target_room"] = parts[2];
        response = request("FORWARD", fields, 3000);
        apply_response_state("FORWARD", fields, response);
        print_response(response);
    } else if (parts[0] == "/forward" && parts.size() == 4) {
        fields["message_id"] = parts[2];
        fields["target_room"] = parts[3];
        response = request("FORWARD", fields, 3000);
        apply_response_state("FORWARD", fields, response);
        print_response(response);
    } else if (ui_enabled_.load() && parts[0] == "/file" && parts.size() == 2) {
        send_file(current_room_snapshot(), parts[1]);
    } else if (parts[0] == "/file" && parts.size() == 3) {
        send_file(parts[1], parts[2]);
    } else if (parts[0] == "/fileinfo" && parts.size() == 2) {
        show_file_info(parts[1]);
    } else if (parts[0] == "/save" && parts.size() == 3) {
        save_file(parts[1], parts[2]);
    } else if (parts[0] == "/custom" && parts.size() >= 2) {
        fields["name"] = parts[1];
        fields["data"] = parts.size() >= 3 ? parts[2] : "";
        response = request("CUSTOM", fields, 3000);
        apply_response_state("CUSTOM", fields, response);
        print_response(response);
    } else {
        if (ui_enabled_.load()) {
            add_status_line("unknown command or invalid arguments. type /help");
            render_ui();
        } else {
            std::cerr << "unknown command or invalid arguments. type /help" << std::endl;
        }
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
        if (ui_enabled_.load()) {
            add_status_line(std::string("encode failed: ") + ex.what());
            render_ui();
        } else {
            std::cerr << "encode failed: " << ex.what() << std::endl;
        }
        return false;
    }

    std::lock_guard<std::mutex> lock(send_mutex_);
    bool sent = socket_.send_frame(payload);
    if (!sent && ui_enabled_.load()) {
        add_status_line("send failed");
        render_ui();
    }
    return sent;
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
    if (ui_enabled_.load()) {
        UiMessage message;
        message.type = name;
        message.room = event.get_or("room", "?");
        message.sender = event.get_or("sender", "?");
        message.text = event.get_or("text", "");
        message.message_id = event.get_or("message_id", "");
        message.mentions = event.get_or("mentions", "");
        message.quote_id = event.get_or("quote_id", "");
        message.forward_from = event.get_or("forward_from", "");
        message.filename = event.get_or("filename", "");
        message.size = event.get_or("size", "");
        message.checksum = event.get_or("checksum", "");
        message.time = event_time(event);

        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            if (!message.room.empty() && message.room != "?") {
                joined_rooms_.insert(message.room);
            }
            messages_.push_back(message);
            while (messages_.size() > kMaxUiMessages) {
                messages_.pop_front();
            }
            render_ui_locked();
        }
        return;
    }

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
                  << event.get_or("filename", "");
        if (!event.get_or("message_id", "").empty()) {
            std::cout << " #" << event.get_or("message_id", "");
        }
        std::cout << " checksum=" << event.get_or("checksum", "") << std::endl;
    } else {
        std::cout << "event " << name << std::endl;
    }
}

void ChatClient::print_response(const comm::Frame& response) {
    if (ui_enabled_.load()) {
        std::ostringstream line;
        line << response.get_or("code", "0") << " " << response.get_or("message", "");
        if (response.has("message_id")) {
            line << " message_id=" << response.get_or("message_id", "");
        }
        if (response.has("transfer_id")) {
            line << " transfer_id=" << response.get_or("transfer_id", "");
        }
        add_status_line(line.str());
        render_ui();
        return;
    }

    std::cout << response.get_or("code", "0") << " " << response.get_or("message", "") << std::endl;
    if (response.has("message_id")) {
        std::cout << "message_id=" << response.get_or("message_id", "") << std::endl;
    }
    if (response.has("transfer_id")) {
        std::cout << "transfer_id=" << response.get_or("transfer_id", "") << std::endl;
    }
}

void ChatClient::print_help() {
    if (ui_enabled_.load()) {
        add_status_line("shortcuts: text sends to current room; /room ROOM switches locally");
        add_status_line("commands are listed in the right panel; old ROOM-based forms still work");
        render_ui();
        return;
    }

    std::cout << "commands:\n"
              << "  /register USER PASSWORD\n"
              << "  /login USER PASSWORD\n"
              << "  /logout\n"
              << "  /create ROOM\n"
              << "  /join ROOM\n"
              << "  /leave ROOM\n"
              << "  /room ROOM\n"
              << "  /rooms\n"
              << "  /send ROOM TEXT\n"
              << "  /at ROOM USER1,USER2 TEXT\n"
              << "  /quote ROOM MESSAGE_ID TEXT\n"
              << "  /recall ROOM MESSAGE_ID\n"
              << "  /forward ROOM MESSAGE_ID TARGET_ROOM\n"
              << "  /file ROOM PATH\n"
              << "  /fileinfo FILE\n"
              << "  /save FILE PATH\n"
              << "  /custom NAME DATA\n"
              << "  /quit\n";
}

bool ChatClient::send_file(const std::string& room, const std::string& path) {
    std::string data;
    if (!read_file(path, data)) {
        if (ui_enabled_.load()) {
            add_status_line("cannot read file: " + path);
            render_ui();
        } else {
            std::cerr << "cannot read file: " << path << std::endl;
        }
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

bool ChatClient::show_file_info(const std::string& file_id) {
    comm::Fields fields;
    fields["file_id"] = file_id;
    comm::Frame response = request("FILE_INFO", fields, 5000);
    if (!success_response(response)) {
        print_response(response);
        return false;
    }

    std::string filename = response.get_or("filename", "");
    std::string size = response.get_or("size", "0");
    std::string format = response.get_or("format", "");
    if (ui_enabled_.load()) {
        add_status_line("file " + file_id + ": " + filename + " (" + size + " bytes)");
        if (format == "text") {
            std::string preview = response.get_or("preview", "");
            if (preview.empty()) {
                add_status_line("preview: <empty>");
            } else {
                std::istringstream input(preview);
                std::string line;
                while (std::getline(input, line)) {
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    add_status_line("preview: " + line);
                }
            }
        } else {
            add_status_line("unsupported binary format");
        }
        render_ui();
        return true;
    }

    std::cout << "filename=" << filename << std::endl;
    std::cout << "size=" << size << std::endl;
    if (format == "text") {
        std::cout << "first_lines:" << std::endl;
        std::cout << response.get_or("preview", "") << std::endl;
    } else {
        std::cout << "unsupported binary format" << std::endl;
    }
    return true;
}

bool ChatClient::save_file(const std::string& file_id, const std::string& path) {
    comm::Fields fields;
    fields["file_id"] = file_id;
    comm::Frame response = request("FILE_GET", fields, 10000);
    if (!success_response(response)) {
        print_response(response);
        return false;
    }

    std::string data;
    if (!decode_file_data(response.get_or("data", ""), response.get_or("data_encoding", "base64"), data)) {
        if (ui_enabled_.load()) {
            add_status_line("save failed: invalid file data");
            render_ui();
        } else {
            std::cerr << "save failed: invalid file data" << std::endl;
        }
        return false;
    }

    std::string checksum = response.get_or("checksum", "");
    if (!checksum.empty() && comm::sha256_hex(data) != checksum) {
        if (ui_enabled_.load()) {
            add_status_line("save failed: checksum mismatch");
            render_ui();
        } else {
            std::cerr << "save failed: checksum mismatch" << std::endl;
        }
        return false;
    }

    if (!write_file(path, data)) {
        if (ui_enabled_.load()) {
            add_status_line("cannot write file: " + path);
            render_ui();
        } else {
            std::cerr << "cannot write file: " << path << std::endl;
        }
        return false;
    }

    std::ostringstream line;
    line << "saved " << file_id << " to " << path << " (" << data.size() << " bytes)";
    if (ui_enabled_.load()) {
        add_status_line(line.str());
        render_ui();
    } else {
        std::cout << line.str() << std::endl;
    }
    return true;
}

bool ChatClient::enable_raw_mode() {
#if defined(_WIN32)
    return false;
#else
    if (!::isatty(STDIN_FILENO) || !::isatty(STDOUT_FILENO)) {
        return false;
    }
    if (::tcgetattr(STDIN_FILENO, &original_termios_) != 0) {
        return false;
    }

    struct termios raw = original_termios_;
    raw.c_iflag &= static_cast<tcflag_t>(~(ICRNL | IXON));
    raw.c_lflag &= static_cast<tcflag_t>(~(ECHO | ICANON | IEXTEN | ISIG));
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 1;

    if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0) {
        return false;
    }
    terminal_raw_ = true;
    return true;
#endif
}

void ChatClient::disable_raw_mode() {
#if !defined(_WIN32)
    if (terminal_raw_) {
        ::tcsetattr(STDIN_FILENO, TCSAFLUSH, &original_termios_);
        terminal_raw_ = false;
        std::cout << std::endl;
    }
#endif
}

bool ChatClient::read_interactive_line(std::string& line) {
#if defined(_WIN32)
    return static_cast<bool>(std::getline(std::cin, line));
#else
    while (running_.load()) {
        char ch = 0;
        ssize_t count = ::read(STDIN_FILENO, &ch, 1);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (count == 0) {
            continue;
        }

        unsigned char value = static_cast<unsigned char>(ch);
        if (value == '\r' || value == '\n') {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            line = input_buffer_;
            input_buffer_.clear();
            render_ui_locked();
            return true;
        }
        if (value == 3 || value == 4) {
            return false;
        }
        if (value == 12) {
            render_ui();
            continue;
        }
        if (value == 21) {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            input_buffer_.clear();
            render_ui_locked();
            continue;
        }
        if (value == 127 || value == 8) {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            if (!input_buffer_.empty()) {
                input_buffer_.pop_back();
            }
            render_ui_locked();
            continue;
        }
        if (value == 27) {
            for (int i = 0; i < 8; ++i) {
                char ignored = 0;
                ssize_t extra = ::read(STDIN_FILENO, &ignored, 1);
                if (extra <= 0) {
                    break;
                }
                if ((ignored >= 'A' && ignored <= 'Z') || (ignored >= 'a' && ignored <= 'z') ||
                    ignored == '~') {
                    break;
                }
            }
            continue;
        }
        if (std::isprint(value)) {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            input_buffer_.push_back(static_cast<char>(value));
            render_ui_locked();
        }
    }
    return false;
#endif
}

void ChatClient::apply_response_state(const std::string& command, const comm::Fields& fields, const comm::Frame& response) {
    if (!ui_enabled_.load() || !success_response(response)) {
        return;
    }

    std::lock_guard<std::mutex> lock(ui_mutex_);
    if (command == "LOGIN") {
        auto user = fields.find("user");
        current_user_ = user == fields.end() ? "" : user->second;
        std::string room = response.get_or("default_room", "general");
        joined_rooms_.clear();
        joined_rooms_.insert(room);
        current_room_ = room;
    } else if (command == "LOGOUT") {
        current_user_.clear();
        joined_rooms_.clear();
        joined_rooms_.insert("general");
        current_room_ = "general";
    } else if (command == "CREATE" || command == "JOIN") {
        std::string room = response.get_or("room", "");
        if (room.empty()) {
            auto item = fields.find("room");
            room = item == fields.end() ? "" : item->second;
        }
        if (!room.empty()) {
            joined_rooms_.insert(room);
            current_room_ = room;
        }
    } else if (command == "LEAVE") {
        auto item = fields.find("room");
        std::string room = item == fields.end() ? "" : item->second;
        if (!room.empty()) {
            joined_rooms_.erase(room);
            if (current_room_ == room) {
                current_room_ = joined_rooms_.empty() ? "general" : *joined_rooms_.begin();
            }
        }
    } else if (command == "SEND") {
        auto item = fields.find("room");
        if (item != fields.end() && !item->second.empty()) {
            joined_rooms_.insert(item->second);
            current_room_ = item->second;
        }
    } else if (command == "FORWARD") {
        auto item = fields.find("target_room");
        if (item != fields.end() && !item->second.empty()) {
            joined_rooms_.insert(item->second);
        }
    }
}

void ChatClient::add_status_line(const std::string& line) {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    status_lines_.push_back(now_hhmm() + " " + sanitize_text(line));
    while (status_lines_.size() > kMaxStatusLines) {
        status_lines_.pop_front();
    }
}

void ChatClient::render_ui() {
    if (!ui_enabled_.load()) {
        return;
    }
    std::lock_guard<std::mutex> lock(ui_mutex_);
    render_ui_locked();
}

void ChatClient::render_ui_locked() {
    if (!ui_enabled_.load()) {
        return;
    }

    int terminal_rows = 28;
    int terminal_cols = 100;
    terminal_size(terminal_rows, terminal_cols);
    int width = std::max(50, terminal_cols);
    int left_width = 0;
    int right_width = 0;
    int center_width = width - 2;
    if (width >= 96) {
        left_width = 18;
        right_width = 28;
        center_width = width - left_width - right_width - 4;
    } else if (width >= 72) {
        left_width = 18;
        center_width = width - left_width - 3;
    }

    int content_height = std::max(8, terminal_rows - 6);
    std::string user = current_user_.empty() ? "guest" : current_user_;
    std::ostringstream title;
    title << "Chatroom CLI  connected " << (host_.empty() ? "127.0.0.1" : host_) << ":" << port_
          << "  user: " << user << "  room: #" << current_room_;

    std::vector<std::string> left_lines;
    if (left_width > 0) {
        left_lines.push_back("Rooms");
        left_lines.push_back("");
        for (const auto& room : joined_rooms_) {
            left_lines.push_back((room == current_room_ ? "> # " : "  # ") + room);
        }
        left_lines.push_back("");
        left_lines.push_back("Actions");
        left_lines.push_back("+ /create ROOM");
        left_lines.push_back("+ /join ROOM");
        left_lines.push_back("- /leave ROOM");
        left_lines.push_back("> /room ROOM");
    }

    std::vector<std::string> message_lines;
    for (const auto& message : messages_) {
        if (message.room != current_room_) {
            continue;
        }
        std::ostringstream line;
        if (message.type == "MESSAGE") {
            line << message.time << " " << message.sender << ": " << message.text;
            if (!message.mentions.empty()) {
                line << " @" << message.mentions;
            }
            if (!message.message_id.empty()) {
                line << " #" << message.message_id;
            }
            if (!message.quote_id.empty()) {
                line << " quote=" << message.quote_id;
            }
            if (!message.forward_from.empty()) {
                line << " forward=" << message.forward_from;
            }
        } else if (message.type == "RECALL") {
            line << message.time << " " << message.sender << " recalled " << message.message_id;
        } else if (message.type == "FILE_OFFER") {
            line << message.time << " " << message.sender << " offered file " << message.filename
                 << " (" << (message.size.empty() ? "0" : message.size) << " bytes)";
        } else if (message.type == "FILE_DONE") {
            line << message.time << " file complete: " << message.filename;
            if (!message.message_id.empty()) {
                line << " #" << message.message_id;
            }
            if (!message.checksum.empty()) {
                line << " checksum=" << message.checksum;
            }
        } else {
            line << message.time << " event " << message.type;
        }
        append_wrapped(message_lines, line.str(), static_cast<std::size_t>(center_width));
    }

    std::vector<std::string> center_lines;
    center_lines.push_back("#" + current_room_);
    center_lines.push_back("");
    std::size_t message_capacity = static_cast<std::size_t>(std::max(0, content_height - 2));
    if (message_lines.empty()) {
        center_lines.push_back("No messages in this room yet.");
        center_lines.push_back("Type text and press Enter to send.");
    } else {
        std::size_t start = message_lines.size() > message_capacity ? message_lines.size() - message_capacity : 0;
        center_lines.insert(center_lines.end(), message_lines.begin() + static_cast<std::ptrdiff_t>(start), message_lines.end());
    }

    std::vector<std::string> right_lines;
    if (right_width > 0) {
        right_lines.push_back("Commands");
        right_lines.push_back("text -> send");
        right_lines.push_back("/send ROOM TEXT");
        right_lines.push_back("/at USER TEXT");
        right_lines.push_back("/quote ID TEXT");
        right_lines.push_back("/recall ID");
        right_lines.push_back("/forward ID ROOM");
        right_lines.push_back("/file PATH");
        right_lines.push_back("/fileinfo FILE");
        right_lines.push_back("/save FILE PATH");
        right_lines.push_back("");
        right_lines.push_back("Account");
        right_lines.push_back("/register USER PW");
        right_lines.push_back("/login USER PW");
        right_lines.push_back("/logout");
        right_lines.push_back("");
        right_lines.push_back("Status");
        for (const auto& status : status_lines_) {
            append_wrapped(right_lines, status, static_cast<std::size_t>(right_width));
        }
    } else if (!status_lines_.empty()) {
        center_lines.push_back("");
        center_lines.push_back("Status");
        for (const auto& status : status_lines_) {
            append_wrapped(center_lines, status, static_cast<std::size_t>(center_width));
        }
    }

    auto border = [&]() {
        std::string line = "+";
        if (left_width > 0) {
            line += repeat_char('-', static_cast<std::size_t>(left_width));
            line += "+";
        }
        line += repeat_char('-', static_cast<std::size_t>(center_width));
        line += "+";
        if (right_width > 0) {
            line += repeat_char('-', static_cast<std::size_t>(right_width));
            line += "+";
        }
        return line;
    };

    std::ostringstream output;
    output << "\033[2J\033[H";
    output << "+" << repeat_char('-', static_cast<std::size_t>(width - 2)) << "+\n";
    output << "|" << fit_text(title.str(), static_cast<std::size_t>(width - 2)) << "|\n";
    output << border() << "\n";
    for (int row = 0; row < content_height; ++row) {
        output << "|";
        if (left_width > 0) {
            std::string value = row < static_cast<int>(left_lines.size()) ? left_lines[static_cast<std::size_t>(row)] : "";
            output << fit_text(value, static_cast<std::size_t>(left_width)) << "|";
        }
        std::string center = row < static_cast<int>(center_lines.size()) ? center_lines[static_cast<std::size_t>(row)] : "";
        output << fit_text(center, static_cast<std::size_t>(center_width)) << "|";
        if (right_width > 0) {
            std::string value = row < static_cast<int>(right_lines.size()) ? right_lines[static_cast<std::size_t>(row)] : "";
            output << fit_text(value, static_cast<std::size_t>(right_width)) << "|";
        }
        output << "\n";
    }
    output << border() << "\n";
    output << "|" << fit_text("#" + current_room_ + " > " + input_buffer_, static_cast<std::size_t>(width - 2)) << "|\n";
    output << "+" << repeat_char('-', static_cast<std::size_t>(width - 2)) << "+\n";

    std::cout << output.str() << std::flush;
}

std::string ChatClient::current_room_snapshot() const {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    return current_room_.empty() ? "general" : current_room_;
}

bool ChatClient::known_room(const std::string& room) const {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    return joined_rooms_.find(room) != joined_rooms_.end();
}

std::string ChatClient::next_request_id() {
    return "c" + std::to_string(next_request_.fetch_add(1));
}

}  // namespace client
}  // namespace chat
