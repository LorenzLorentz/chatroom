#include "server/chat_server.h"

#include "comm/base64.h"
#include "comm/sha256.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <iostream>
#include <sstream>
#include <thread>

namespace chat {
namespace server {

namespace {

const std::size_t kMaxPasswordLength = 128;
const std::size_t kMaxTextLength = 4096;
const std::size_t kMaxFileSize = 8 * 1024 * 1024;

std::string now_string() {
    std::time_t raw = std::time(nullptr);
    char buffer[32];
    struct tm time_info;
#if defined(_WIN32)
    localtime_s(&time_info, &raw);
#else
    localtime_r(&raw, &time_info);
#endif
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%S%z", &time_info);
    return std::string(buffer);
}

bool valid_password(const std::string& password) {
    return !password.empty() && password.size() <= kMaxPasswordLength;
}

std::string password_hash(const std::string& salt, const std::string& password) {
    return comm::sha256_hex(salt + ":" + password);
}

std::string request_id_or_zero(const comm::Frame& request) {
    return request.get_or("request_id", "0");
}

bool is_text_data(const std::string& data) {
    for (unsigned char ch : data) {
        if (ch == '\0') {
            return false;
        }
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            continue;
        }
        if (ch < 32 || ch == 127) {
            return false;
        }
    }
    return true;
}

std::string first_lines(const std::string& data, std::size_t max_lines) {
    std::istringstream input(data);
    std::string line;
    std::string result;
    std::size_t count = 0;
    while (count < max_lines && std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (count != 0) {
            result.push_back('\n');
        }
        result += line;
        ++count;
    }
    return result;
}

std::string base64url_encode(const std::string& data) {
    std::string encoded = comm::base64_encode(data);
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    return encoded;
}

}  // namespace

ChatServer::Connection::Connection(std::uint64_t connection_id, comm::Socket accepted_socket)
    : id(connection_id),
      socket(std::move(accepted_socket)),
      authenticated(false) {}

bool ChatServer::Connection::is_authenticated() const {
    std::lock_guard<std::mutex> lock(state_mutex);
    return authenticated;
}

bool ChatServer::Connection::in_room(const std::string& room) const {
    std::lock_guard<std::mutex> lock(state_mutex);
    return rooms.find(room) != rooms.end();
}

std::string ChatServer::Connection::user() const {
    std::lock_guard<std::mutex> lock(state_mutex);
    return username;
}

void ChatServer::Connection::authenticate(const std::string& user) {
    std::lock_guard<std::mutex> lock(state_mutex);
    authenticated = true;
    username = user;
    rooms.clear();
    rooms.insert("general");
}

bool ChatServer::Connection::deauthenticate(std::string& user) {
    std::lock_guard<std::mutex> lock(state_mutex);
    if (!authenticated) {
        return false;
    }
    user = username;
    authenticated = false;
    username.clear();
    rooms.clear();
    return true;
}

void ChatServer::Connection::join_room(const std::string& room) {
    std::lock_guard<std::mutex> lock(state_mutex);
    rooms.insert(room);
}

bool ChatServer::Connection::leave_room(const std::string& room) {
    std::lock_guard<std::mutex> lock(state_mutex);
    return rooms.erase(room) > 0;
}

ChatServer::ChatServer(std::string host, std::uint16_t port)
    : host_(std::move(host)),
      port_(port),
      rooms_({"general"}),
      next_connection_id_(1),
      next_message_id_(1),
      next_transfer_id_(1) {}

int ChatServer::run_forever() {
    std::string error;
    comm::Socket listener = comm::Socket::listen_on(host_, port_, 64, error);
    if (!listener.is_valid()) {
        std::cerr << "server listen failed: " << error << std::endl;
        return 1;
    }

    std::cout << "chat server listening on " << (host_.empty() ? "0.0.0.0" : host_) << ":" << port_ << std::endl;

    for (;;) {
        comm::Socket accepted = listener.accept_one(error);
        if (!accepted.is_valid()) {
            std::cerr << "accept failed: " << error << std::endl;
            continue;
        }
        auto connection = std::make_shared<Connection>(next_connection_id_.fetch_add(1), std::move(accepted));
        {
            std::lock_guard<std::mutex> lock(mutex_);
            cleanup_connections_locked();
            connections_.push_back(connection);
        }

        std::thread(&ChatServer::handle_connection, this, connection).detach();
    }
}

void ChatServer::handle_connection(std::shared_ptr<Connection> connection) {
    std::string payload;
    while (connection->socket.receive_frame(payload)) {
        try {
            comm::Frame request = comm::decode_payload(payload);
            handle_request(connection, request);
        } catch (const std::exception& ex) {
            send_response(connection, "0", comm::ResponseCode::BadRequest, ex.what());
        }
    }
    remove_connection(connection->id);
}

void ChatServer::handle_request(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (request.get_or("type", "") != "REQUEST") {
        send_response(connection, request_id_or_zero(request), comm::ResponseCode::BadRequest, "expected REQUEST frame");
        return;
    }
    if (request.get_or("version", "") != "1") {
        send_response(connection, request_id_or_zero(request), comm::ResponseCode::BadRequest, "unsupported protocol version");
        return;
    }

    std::string command = request.get_or("command", "");
    if (command == "REGISTER") {
        handle_register(connection, request);
    } else if (command == "LOGIN") {
        handle_login(connection, request);
    } else if (command == "LOGOUT") {
        handle_logout(connection, request);
    } else if (command == "CREATE") {
        handle_create(connection, request);
    } else if (command == "JOIN") {
        handle_join(connection, request);
    } else if (command == "LEAVE") {
        handle_leave(connection, request);
    } else if (command == "SEND") {
        handle_send(connection, request);
    } else if (command == "RECALL") {
        handle_recall(connection, request);
    } else if (command == "FORWARD") {
        handle_forward(connection, request);
    } else if (command == "FILE_OFFER") {
        handle_file_offer(connection, request);
    } else if (command == "FILE_CHUNK") {
        handle_file_chunk(connection, request);
    } else if (command == "FILE_DONE") {
        handle_file_done(connection, request);
    } else if (command == "FILE_INFO") {
        handle_file_info(connection, request);
    } else if (command == "FILE_GET") {
        handle_file_get(connection, request);
    } else if (command == "CUSTOM") {
        handle_custom(connection, request);
    } else {
        send_response(connection, request_id_or_zero(request), comm::ResponseCode::BadRequest, "unknown command");
    }
}

void ChatServer::handle_register(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    std::string request_id = request_id_or_zero(request);
    std::string user = request.get_or("user", "");
    std::string password = request.get_or("password", "");
    if (!comm::is_valid_name(user, 32) || !valid_password(password)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid user or password");
        return;
    }

    UserRecord record;
    record.salt = comm::random_hex(16);
    record.password_hash = password_hash(record.salt, password);

    bool created = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (users_.find(user) == users_.end()) {
            users_[user] = record;
            created = true;
        }
    }

    if (!created) {
        send_response(connection, request_id, comm::ResponseCode::Conflict, "user already exists");
        return;
    }

    send_response(connection, request_id, comm::ResponseCode::Created, "registered");
}

void ChatServer::handle_login(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    std::string request_id = request_id_or_zero(request);
    std::string user = request.get_or("user", "");
    std::string password = request.get_or("password", "");
    if (!comm::is_valid_name(user, 32) || !valid_password(password)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid user or password");
        return;
    }

    comm::ResponseCode error_code = comm::ResponseCode::Ok;
    std::string error_message;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = users_.find(user);
        if (connection->is_authenticated()) {
            error_code = comm::ResponseCode::Conflict;
            error_message = "already logged in";
        } else if (it == users_.end() || it->second.password_hash != password_hash(it->second.salt, password)) {
            error_code = comm::ResponseCode::Unauthorized;
            error_message = "invalid credentials";
        } else if (active_users_.find(user) != active_users_.end()) {
            error_code = comm::ResponseCode::Conflict;
            error_message = "user already logged in";
        } else {
            active_users_[user] = connection->id;
            connection->authenticate(user);
        }
    }
    if (error_code != comm::ResponseCode::Ok) {
        send_response(connection, request_id, error_code, error_message);
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "logged in");
    response.fields["user"] = user;
    response.fields["default_room"] = "general";
    send_response(response, connection);
}

void ChatServer::handle_logout(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    std::string request_id = request_id_or_zero(request);
    std::string user;
    bool logged_out = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        logged_out = connection->deauthenticate(user);
        if (logged_out) {
            auto it = active_users_.find(user);
            if (it != active_users_.end() && it->second == connection->id) {
                active_users_.erase(it);
            }
        }
    }
    if (!logged_out) {
        send_response(connection, request_id, comm::ResponseCode::Unauthorized, "login required");
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "logged out");
    response.fields["user"] = user;
    send_response(response, connection);
}

void ChatServer::handle_create(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string room = request.get_or("room", "");
    if (!comm::is_valid_name(room, 64)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid room");
        return;
    }

    bool created = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        created = rooms_.insert(room).second;
    }
    if (!created) {
        send_response(connection, request_id, comm::ResponseCode::Conflict, "room already exists");
        return;
    }

    connection->join_room(room);
    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Created, "room created");
    response.fields["room"] = room;
    send_response(response, connection);
}

void ChatServer::handle_join(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string room = request.get_or("room", "");
    if (!comm::is_valid_name(room, 64)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid room");
        return;
    }
    if (!require_existing_room(connection, request, room)) {
        return;
    }
    connection->join_room(room);
    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "joined");
    response.fields["room"] = room;
    send_response(response, connection);
}

void ChatServer::handle_leave(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string room = request.get_or("room", "");
    if (!comm::is_valid_name(room, 64)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid room");
        return;
    }
    if (!require_existing_room(connection, request, room)) {
        return;
    }
    if (!connection->leave_room(room)) {
        send_response(connection, request_id, comm::ResponseCode::Conflict, "not in room");
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "left");
    response.fields["room"] = room;
    send_response(response, connection);
}

void ChatServer::handle_send(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string room = request.get_or("room", "");
    std::string text = request.get_or("text", "");
    std::string quote_id = request.get_or("quote_id", "");
    if (!comm::is_valid_name(room, 64) || text.empty() || text.size() > kMaxTextLength) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid room or text");
        return;
    }
    if (!require_existing_room(connection, request, room)) {
        return;
    }
    if (!require_joined_room(connection, request, room)) {
        return;
    }

    std::string id = next_message_id();
    std::string sender = connection->user();
    MessageRecord record;
    record.id = id;
    record.sender = sender;
    record.room = room;
    record.kind = "text";
    record.text = text;
    record.mentions = request.get_or("mentions", "");
    record.quote_id = quote_id;
    record.created_at = now_string();
    record.recalled = false;

    bool quote_ok = true;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!quote_id.empty()) {
            auto quoted = messages_.find(quote_id);
            if (quoted == messages_.end() || quoted->second.room != room || quoted->second.recalled) {
                quote_ok = false;
            } else {
                messages_[id] = record;
            }
        } else {
            messages_[id] = record;
        }
    }
    if (!quote_ok) {
        send_response(connection, request_id, comm::ResponseCode::NotFound, "quote message not found");
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Created, "message accepted");
    response.fields["message_id"] = id;
    send_response(response, connection);

    comm::Frame event = comm::make_event("MESSAGE");
    event.fields["message_id"] = record.id;
    event.fields["kind"] = record.kind;
    event.fields["room"] = record.room;
    event.fields["sender"] = record.sender;
    event.fields["text"] = record.text;
    event.fields["mentions"] = record.mentions;
    event.fields["quote_id"] = record.quote_id;
    event.fields["created_at"] = record.created_at;
    broadcast_to_room(room, event);
}

void ChatServer::handle_recall(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string message_id = request.get_or("message_id", "");
    std::string sender = connection->user();
    std::string room;
    comm::ResponseCode error_code = comm::ResponseCode::Ok;
    std::string error_message;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = messages_.find(message_id);
        if (it == messages_.end()) {
            error_code = comm::ResponseCode::NotFound;
            error_message = "message not found";
        } else if (it->second.sender != sender) {
            error_code = comm::ResponseCode::Forbidden;
            error_message = "only sender can recall message";
        } else if (it->second.recalled) {
            error_code = comm::ResponseCode::Conflict;
            error_message = "message already recalled";
        } else {
            it->second.recalled = true;
            room = it->second.room;
        }
    }
    if (error_code != comm::ResponseCode::Ok) {
        send_response(connection, request_id, error_code, error_message);
        return;
    }

    send_response(connection, request_id, comm::ResponseCode::Ok, "message recalled");
    comm::Frame event = comm::make_event("RECALL");
    event.fields["message_id"] = message_id;
    event.fields["room"] = room;
    event.fields["sender"] = sender;
    broadcast_to_room(room, event);
}

void ChatServer::handle_forward(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string message_id = request.get_or("message_id", "");
    std::string target_room = request.get_or("target_room", "");
    if (!comm::is_valid_name(target_room, 64)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid target room");
        return;
    }
    if (!require_existing_room(connection, request, target_room)) {
        return;
    }
    if (!require_joined_room(connection, request, target_room)) {
        return;
    }

    MessageRecord record;
    bool found = true;
    std::string sender = connection->user();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto original = messages_.find(message_id);
        if (original == messages_.end() || original->second.recalled) {
            found = false;
        } else {
            record.id = next_message_id();
            record.sender = sender;
            record.room = target_room;
            record.kind = "forward";
            record.text = original->second.text;
            record.mentions = "";
            record.quote_id = "";
            record.forward_from = original->second.id;
            record.created_at = now_string();
            record.recalled = false;
            messages_[record.id] = record;
        }
    }
    if (!found) {
        send_response(connection, request_id, comm::ResponseCode::NotFound, "source message not found");
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Created, "message forwarded");
    response.fields["message_id"] = record.id;
    send_response(response, connection);

    comm::Frame event = comm::make_event("MESSAGE");
    event.fields["message_id"] = record.id;
    event.fields["kind"] = record.kind;
    event.fields["room"] = record.room;
    event.fields["sender"] = record.sender;
    event.fields["text"] = record.text;
    event.fields["forward_from"] = record.forward_from;
    event.fields["created_at"] = record.created_at;
    broadcast_to_room(target_room, event);
}

void ChatServer::handle_file_offer(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string room = request.get_or("room", "");
    std::string filename = request.get_or("filename", "");
    std::string size_text = request.get_or("size", "");
    std::string checksum = request.get_or("checksum", "");
    unsigned long long parsed_size = 0;
    if (!comm::is_valid_name(room, 64) || filename.empty() || filename.size() > 128 ||
        !comm::parse_u64(size_text, parsed_size) || parsed_size > kMaxFileSize) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid file offer");
        return;
    }
    if (!require_existing_room(connection, request, room)) {
        return;
    }
    if (!require_joined_room(connection, request, room)) {
        return;
    }

    FileTransfer transfer;
    transfer.id = next_transfer_id();
    transfer.sender = connection->user();
    transfer.room = room;
    transfer.filename = filename;
    transfer.expected_size = static_cast<std::size_t>(parsed_size);
    transfer.expected_checksum = checksum;
    transfer.done = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        transfers_[transfer.id] = transfer;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Created, "file offer accepted");
    response.fields["transfer_id"] = transfer.id;
    response.fields["data_mode"] = "inline";
    send_response(response, connection);

    comm::Frame event = comm::make_event("FILE_OFFER");
    event.fields["transfer_id"] = transfer.id;
    event.fields["room"] = room;
    event.fields["sender"] = transfer.sender;
    event.fields["filename"] = filename;
    event.fields["size"] = std::to_string(transfer.expected_size);
    event.fields["checksum"] = checksum;
    broadcast_to_room(room, event);
}

void ChatServer::handle_file_chunk(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string transfer_id = request.get_or("transfer_id", "");
    std::string encoded = request.get_or("data", "");
    std::string decoded;
    if (transfer_id.empty() || !comm::base64_decode(encoded, decoded)) {
        send_response(connection, request_id, comm::ResponseCode::BadRequest, "invalid file chunk");
        return;
    }

    std::size_t received_size = 0;
    comm::ResponseCode error_code = comm::ResponseCode::Ok;
    std::string error_message;
    std::string sender = connection->user();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = transfers_.find(transfer_id);
        if (it == transfers_.end()) {
            error_code = comm::ResponseCode::NotFound;
            error_message = "transfer not found";
        } else if (it->second.sender != sender || it->second.done) {
            error_code = comm::ResponseCode::Forbidden;
            error_message = "transfer is not writable";
        } else if (it->second.data.size() + decoded.size() > it->second.expected_size) {
            error_code = comm::ResponseCode::TransferFailed;
            error_message = "file exceeds offered size";
        } else {
            it->second.data.append(decoded);
            received_size = it->second.data.size();
        }
    }
    if (error_code != comm::ResponseCode::Ok) {
        send_response(connection, request_id, error_code, error_message);
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "chunk accepted");
    response.fields["transfer_id"] = transfer_id;
    response.fields["received_size"] = std::to_string(received_size);
    send_response(response, connection);
}

void ChatServer::handle_file_done(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string transfer_id = request.get_or("transfer_id", "");
    FileTransfer transfer;
    MessageRecord record;
    comm::ResponseCode error_code = comm::ResponseCode::Ok;
    std::string error_message;
    std::string sender = connection->user();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = transfers_.find(transfer_id);
        if (it == transfers_.end()) {
            error_code = comm::ResponseCode::NotFound;
            error_message = "transfer not found";
        } else if (it->second.sender != sender) {
            error_code = comm::ResponseCode::Forbidden;
            error_message = "transfer owner mismatch";
        } else if (it->second.data.size() != it->second.expected_size) {
            error_code = comm::ResponseCode::TransferFailed;
            error_message = "file size mismatch";
        } else {
            std::string checksum = comm::sha256_hex(it->second.data);
            if (!it->second.expected_checksum.empty() && checksum != it->second.expected_checksum) {
                error_code = comm::ResponseCode::TransferFailed;
                error_message = "checksum mismatch";
            } else {
                it->second.done = true;
                transfer = it->second;
                record.id = next_message_id();
                record.sender = transfer.sender;
                record.room = transfer.room;
                record.kind = "file";
                record.created_at = now_string();
                record.filename = transfer.filename;
                record.file_size = transfer.expected_size;
                record.checksum = checksum;
                record.data = transfer.data;
                record.recalled = false;
                messages_[record.id] = record;
                transfers_.erase(it);
            }
        }
    }
    if (error_code != comm::ResponseCode::Ok) {
        send_response(connection, request_id, error_code, error_message);
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "file transfer complete");
    response.fields["transfer_id"] = transfer_id;
    response.fields["message_id"] = record.id;
    response.fields["filename"] = record.filename;
    response.fields["size"] = std::to_string(record.file_size);
    response.fields["checksum"] = record.checksum;
    send_response(response, connection);

    comm::Frame event = comm::make_event("FILE_DONE");
    event.fields["message_id"] = record.id;
    event.fields["transfer_id"] = transfer.id;
    event.fields["room"] = transfer.room;
    event.fields["sender"] = transfer.sender;
    event.fields["filename"] = transfer.filename;
    event.fields["size"] = std::to_string(transfer.expected_size);
    event.fields["checksum"] = record.checksum;
    broadcast_to_room(transfer.room, event);
}

void ChatServer::handle_file_info(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string file_id = request.get_or("file_id", "");
    MessageRecord record;
    comm::ResponseCode error_code = comm::ResponseCode::Ok;
    std::string error_message;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = messages_.find(file_id);
        if (file_id.empty()) {
            error_code = comm::ResponseCode::BadRequest;
            error_message = "invalid file id";
        } else if (it == messages_.end() || it->second.kind != "file" || it->second.recalled) {
            error_code = comm::ResponseCode::NotFound;
            error_message = "file message not found";
        } else {
            record = it->second;
        }
    }
    if (error_code == comm::ResponseCode::Ok && !connection->in_room(record.room)) {
        error_code = comm::ResponseCode::Forbidden;
        error_message = "join room first";
    }
    if (error_code != comm::ResponseCode::Ok) {
        send_response(connection, request_id, error_code, error_message);
        return;
    }

    bool text = is_text_data(record.data);
    comm::Frame response = comm::make_response(
        request_id,
        comm::ResponseCode::Ok,
        text ? "file info" : "unsupported binary format");
    response.fields["file_id"] = record.id;
    response.fields["filename"] = record.filename;
    response.fields["size"] = std::to_string(record.file_size);
    response.fields["checksum"] = record.checksum;
    response.fields["format"] = text ? "text" : "binary";
    if (text) {
        response.fields["preview"] = first_lines(record.data, 3);
    }
    send_response(response, connection);
}

void ChatServer::handle_file_get(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    std::string request_id = request_id_or_zero(request);
    std::string file_id = request.get_or("file_id", "");
    MessageRecord record;
    comm::ResponseCode error_code = comm::ResponseCode::Ok;
    std::string error_message;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = messages_.find(file_id);
        if (file_id.empty()) {
            error_code = comm::ResponseCode::BadRequest;
            error_message = "invalid file id";
        } else if (it == messages_.end() || it->second.kind != "file" || it->second.recalled) {
            error_code = comm::ResponseCode::NotFound;
            error_message = "file message not found";
        } else {
            record = it->second;
        }
    }
    if (error_code == comm::ResponseCode::Ok && !connection->in_room(record.room)) {
        error_code = comm::ResponseCode::Forbidden;
        error_message = "join room first";
    }
    if (error_code != comm::ResponseCode::Ok) {
        send_response(connection, request_id, error_code, error_message);
        return;
    }

    comm::Frame response = comm::make_response(request_id, comm::ResponseCode::Ok, "file data");
    response.fields["file_id"] = record.id;
    response.fields["filename"] = record.filename;
    response.fields["size"] = std::to_string(record.file_size);
    response.fields["checksum"] = record.checksum;
    response.fields["data_encoding"] = "base64url";
    response.fields["data"] = base64url_encode(record.data);
    send_response(response, connection);
}

void ChatServer::handle_custom(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!require_auth(connection, request)) {
        return;
    }
    comm::Frame response = comm::make_response(request_id_or_zero(request), comm::ResponseCode::Ok, "custom command handled");
    response.fields["name"] = request.get_or("name", "");
    response.fields["data"] = request.get_or("data", "");
    send_response(response, connection);
}

bool ChatServer::require_auth(const std::shared_ptr<Connection>& connection, const comm::Frame& request) {
    if (!connection->is_authenticated()) {
        send_response(connection, request_id_or_zero(request), comm::ResponseCode::Unauthorized, "login required");
        return false;
    }
    return true;
}

bool ChatServer::require_existing_room(const std::shared_ptr<Connection>& connection, const comm::Frame& request, const std::string& room) {
    bool exists = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        exists = rooms_.find(room) != rooms_.end();
    }
    if (!exists) {
        send_response(connection, request_id_or_zero(request), comm::ResponseCode::NotFound, "room not found");
        return false;
    }
    return true;
}

bool ChatServer::require_joined_room(const std::shared_ptr<Connection>& connection, const comm::Frame& request, const std::string& room) {
    if (!connection->in_room(room)) {
        send_response(connection, request_id_or_zero(request), comm::ResponseCode::Forbidden, "join room first");
        return false;
    }
    return true;
}

bool ChatServer::send_frame(const std::shared_ptr<Connection>& connection, const comm::Frame& frame) {
    try {
        std::string payload = comm::encode_payload(frame);
        std::lock_guard<std::mutex> lock(connection->send_mutex);
        return connection->socket.send_frame(payload);
    } catch (const std::exception&) {
        return false;
    }
}

bool ChatServer::send_response(const std::shared_ptr<Connection>& connection, const std::string& request_id, comm::ResponseCode code, const std::string& message) {
    comm::Frame response = comm::make_response(request_id, code, message);
    return send_frame(connection, response);
}

bool ChatServer::send_response(comm::Frame& response, const std::shared_ptr<Connection>& connection) {
    return send_frame(connection, response);
}

void ChatServer::broadcast_to_room(const std::string& room, const comm::Frame& event) {
    auto recipients = connections_in_room(room);
    for (const auto& connection : recipients) {
        send_frame(connection, event);
    }
}

std::vector<std::shared_ptr<ChatServer::Connection>> ChatServer::connections_in_room(const std::string& room) {
    std::vector<std::shared_ptr<Connection>> result;
    std::lock_guard<std::mutex> lock(mutex_);
    cleanup_connections_locked();
    for (auto& weak : connections_) {
        auto connection = weak.lock();
        if (!connection) {
            continue;
        }
        if (connection->is_authenticated() && connection->in_room(room)) {
            result.push_back(connection);
        }
    }
    return result;
}

void ChatServer::remove_connection(std::uint64_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = active_users_.begin(); it != active_users_.end();) {
        if (it->second == id) {
            it = active_users_.erase(it);
        } else {
            ++it;
        }
    }
    connections_.erase(
        std::remove_if(connections_.begin(), connections_.end(),
                       [id](const std::weak_ptr<Connection>& weak) {
                           auto connection = weak.lock();
                           return !connection || connection->id == id;
                       }),
        connections_.end());
}

void ChatServer::cleanup_connections_locked() {
    connections_.erase(
        std::remove_if(connections_.begin(), connections_.end(),
                       [](const std::weak_ptr<Connection>& weak) {
                           return weak.expired();
                       }),
        connections_.end());
}

std::string ChatServer::next_message_id() {
    return "m" + std::to_string(next_message_id_.fetch_add(1));
}

std::string ChatServer::next_transfer_id() {
    return "f" + std::to_string(next_transfer_id_.fetch_add(1));
}

}  // namespace server
}  // namespace chat
