# 多人聊天室实现报告

## 1. 当前实现范围

本项目已实现一个 C++14 的 server-client 聊天室 MVP，包含：

- 多客户端同时在线：服务端每个连接一个线程，支持多个客户端并发收发。
- 注册与登录：服务端保存内存用户表，密码使用 `salt + SHA-256` 哈希保存。
- 房间聊天：登录后默认加入 `general`，也可以通过 `JOIN` 加入其它房间。
- 普通消息：支持发送文本消息并广播到同房间在线用户。
- `@` 功能：消息帧携带 `mentions` 字段，客户端和服务端均保留该语义。
- quote 功能：消息帧携带 `quote_id`，服务端校验被引用消息存在、同房间且未撤回。
- 撤回功能：发送者可以撤回自己的消息，服务端广播 `RECALL` 事件。
- 转发功能：可以把未撤回消息转发到当前用户已加入的目标房间。
- 文件传输：实现 `FILE_OFFER`、`FILE_CHUNK`、`FILE_DONE`，分片内容用 base64 传输，服务端校验大小和 SHA-256。
- 自定义命令：实现 `CUSTOM`，服务端回显 `name` 和 `data`，作为扩展命令入口。
- Python 集成测试：覆盖注册、登录、发消息、@、quote、转发、撤回、文件传输和自定义命令。

构建产物：

```text
build/chat_server
build/chat_client
```

## 2. 目录结构

```text
src/
  comm/
    socket.*      RAII socket 封装和长度前缀帧收发
    protocol.*    应用层协议编解码、响应码、字段校验
    sha256.*      SHA-256 与 salt 生成
    base64.*      文件分片编码
  server/
    chat_server.* 服务端会话、用户、消息、文件传输逻辑
  client/
    chat_client.* 命令行客户端、接收线程、请求/响应等待
  server_main.cpp
  client_main.cpp
test/
  integration/
    test_chatroom.py
```

## 3. 通信协议

底层帧格式为：

```text
4 字节网络序 payload 长度 + payload
```

payload 是可转义 key/value 文本：

```text
CHAT/1
command=SEND
request_id=c1
room=general
text=hello%20bob
type=REQUEST
version=1
```

选择该格式的原因：

- C++14 下无需引入 JSON 依赖，构建更简单。
- 字段是显式 key/value，协议仍然可读、可扩展。
- 所有 value 使用 percent-encoding，可以安全携带空格、换行和特殊字符。
- 第一行固定为 `CHAT/1`，同时每帧有 `version=1`，方便未来升级。

帧类型：

```text
REQUEST   客户端请求
RESPONSE  服务端响应
EVENT     服务端广播事件
```

响应码采用接近 RFC 959 的三位码风格：

```text
200 OK
201 Created
331 Need Auth
400 Bad Request
401 Unauthorized
403 Forbidden
404 Not Found
409 Conflict
421 Server Busy
426 Connection Lost
451 Transfer Failed
500 Server Error
```

## 4. 服务端实现思路

服务端入口在 `src/server_main.cpp`，核心逻辑在 `src/server/chat_server.cpp`。

并发模型：

- 主线程负责 `accept()`。
- 每个客户端连接创建一个 detached thread。
- 连接读循环负责接收帧、解码、分发命令。
- 广播时先从连接表快照出目标房间连接，再逐个发送。

共享状态：

- `users_`：内存用户表，存 `salt` 和 `password_hash`。
- `active_users_`：在线用户表，限制同一账号同时只能绑定一个客户端连接，`LOGOUT` 或连接断开时释放。
- `rooms_`：内存房间注册表，默认包含 `general`，`CREATE` 负责新增房间，`JOIN` 只加入已存在房间。
- `messages_`：消息表，供 quote、recall、forward 校验。
- `transfers_`：文件传输表，保存分片数据和校验信息。
- `connections_`：弱引用连接表，避免连接对象生命周期循环持有。

线程安全：

- 服务端共享表由 `mutex_` 保护。
- 每个连接有独立 `send_mutex`，保证同一 socket 上多个线程广播不会交叉写帧。
- 每个连接的登录状态和房间集合由 `state_mutex` 保护。

消息发送流程：

```text
客户端 SEND
服务端校验登录、房间、文本长度、quote_id
生成 message_id
写入 messages_
返回 201 + message_id
向房间广播 MESSAGE event
```

撤回流程：

```text
客户端 RECALL message_id
服务端检查消息存在、发送者匹配、未撤回
标记 recalled=true
返回 200
向房间广播 RECALL event
```

文件流程：

```text
FILE_OFFER  声明 filename、size、checksum，服务端返回 transfer_id
FILE_CHUNK  携带 transfer_id、seq、base64(data)，服务端追加数据
FILE_DONE   服务端校验总大小和 SHA-256，广播 FILE_DONE
```

## 5. 客户端实现思路

客户端入口在 `src/client_main.cpp`，核心逻辑在 `src/client/chat_client.cpp`。

客户端启动后：

- 主线程读取命令行或脚本文件。
- 接收线程持续读取服务端帧。
- `RESPONSE` 按 `request_id` 放入 map，唤醒等待中的请求。
- `EVENT` 直接打印到终端。

支持命令：

```text
/register USER PASSWORD
/login USER PASSWORD
/logout
/create ROOM
/join ROOM
/leave ROOM
/send ROOM TEXT
/at ROOM USER1,USER2 TEXT
/quote ROOM MESSAGE_ID TEXT
/recall ROOM MESSAGE_ID
/forward ROOM MESSAGE_ID TARGET_ROOM
/file ROOM PATH
/custom NAME DATA
/quit
```

其中 `/send ROOM TEXT` 的 `TEXT` 是 `ROOM` 后面的整段剩余输入，空格、逗号和引号都会作为消息正文的一部分发送。

运行示例：

```bash
make
./build/chat_server --host 127.0.0.1 --port 5555
./build/chat_client --host 127.0.0.1 --port 5555
```

脚本模式：

```bash
./build/chat_client --host 127.0.0.1 --port 5555 --script commands.txt
```

## 6. 安全与隐私实现

已实现：

- 服务端不保存明文密码。
- 每个用户注册时生成随机 salt。
- 密码哈希为 `SHA256(salt + ":" + password)`。
- 文件传输完成后用 SHA-256 校验完整性。
- 协议预留 `version` 字段，后续可以加入 `crypto_mode`、`key_id` 等字段。

当前取舍：

- 登录请求中的密码仍通过当前 TCP 控制连接传输，未实现 TLS 或真正 E2EE。
- 端到端加密没有自己手写，因为自研加密风险高；后续应引入 OpenSSL 或 libsodium。
- 当前安全目标是“服务端不落明文密码 + 文件完整性校验”，不是完整生产级安全。

## 7. 关键取舍

### 7.1 线程模型

采用“每连接一个线程”，而不是直接使用 `epoll`/事件循环。

原因：

- 功能实现优先级高于极限连接数。
- 线程模型代码更直接，适合当前课程项目规模。
- 后续如果需要高并发，可保留协议层和业务层，替换连接调度层。

代价：

- 大量连接时线程开销更高。
- 广播仍是逐连接同步发送，慢客户端可能影响该次广播耗时。

### 7.2 协议格式

采用 key/value 文本协议，而不是 JSON。

原因：

- 不需要外部依赖。
- 与 FTP/SMTP 一类文本协议风格接近。
- 字段扩展简单。

代价：

- 嵌套结构不如 JSON 自然。
- 复杂对象需要用字段扁平化表示。

### 7.3 文件传输

当前实现为“控制命令 + 内联数据帧”，没有打开第二条真实 TCP 数据连接。

原因：

- 可以先验证文件协商、分片、大小限制、checksum 校验这些核心语义。
- 不需要处理额外端口、防火墙、连接配对、超时回收等复杂边界。
- 协议响应中返回 `data_mode=inline`，后续可以扩展为 `data_mode=tcp`、`data_host`、`data_port`。

代价：

- 大文件会占用控制连接。
- 服务端当前把文件内容放在内存中，不适合生产级大文件。

### 7.4 持久化

用户、消息、文件传输状态都保存在内存中。

原因：

- 当前目标是协议和在线聊天功能跑通。
- 避免引入数据库或文件存储带来的额外复杂度。

代价：

- 服务端重启后用户和消息丢失。
- 文件只完成传输校验和事件广播，不落盘。

## 8. 测试

运行：

```bash
make test
```

测试内容：

- 启动真实 `chat_server`。
- 建立两个真实 TCP 客户端连接。
- 注册 alice/bob。
- 登录并加入 `general`。
- 发送普通消息并验证 bob 收到 `MESSAGE`。
- 验证 `mentions` 字段。
- 发送 quote 消息并验证 `quote_id`。
- 转发消息到 `archive`。
- 撤回原消息并验证 `RECALL`。
- 发送文件 offer/chunk/done 并验证 SHA-256。
- 执行 `CUSTOM` 命令。

当前测试结果：

```text
Ran 1 test
OK
```

## 9. 后续可扩展方向

- 引入 OpenSSL/libsodium，实现真正认证加密和端到端加密。
- 增加真实数据连接：`FILE_OFFER -> data_host/data_port -> DATA_CONNECT`。
- 消息和用户持久化到 SQLite 或 append-only log。
- 为服务端增加连接限流、心跳、空闲超时。
- 将每连接线程替换为 `poll`/`epoll`/kqueue 事件循环，提高高并发能力。
- 增加离线消息、房间权限、管理员命令。
