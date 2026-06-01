CXX ?= c++
CXXFLAGS ?= -std=c++14 -Wall -Wextra -pedantic -O2 -pthread -MMD -MP -Isrc -Iinclude
LDFLAGS ?= -pthread

BUILD_DIR := build

COMMON_SRC := \
	src/comm/base64.cpp \
	src/comm/protocol.cpp \
	src/comm/sha256.cpp \
	src/comm/socket.cpp

SERVER_SRC := \
	$(COMMON_SRC) \
	src/server/chat_server.cpp \
	src/server_main.cpp

CLIENT_SRC := \
	$(COMMON_SRC) \
	src/client/chat_client.cpp \
	src/client_main.cpp

SERVER_OBJ := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(SERVER_SRC))
CLIENT_OBJ := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(CLIENT_SRC))
DEPS := $(sort $(SERVER_OBJ:.o=.d) $(CLIENT_OBJ:.o=.d))

.PHONY: all clean test

all: $(BUILD_DIR)/chat_server $(BUILD_DIR)/chat_client

$(BUILD_DIR)/chat_server: $(SERVER_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/chat_client: $(CLIENT_OBJ)
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: src/%.cpp
	@mkdir -p $(@D)
	$(CXX) $(CXXFLAGS) -c $< -o $@

test: all
	python3 -m unittest discover -s test -p 'test_*.py'

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
