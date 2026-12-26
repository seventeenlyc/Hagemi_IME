CXX ?= g++
CXXFLAGS := -std=c++20 -Wall -Wextra -Wpedantic -Isrc
BUILD_DIR := build

TESTS := $(BUILD_DIR)/test_core_pinyin $(BUILD_DIR)/test_ipc_cancellation $(BUILD_DIR)/test_privacy_guard $(BUILD_DIR)/test_ai_shelf

.PHONY: all test clean

all: $(TESTS) $(BUILD_DIR)/hagemi_worker

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/test_core_pinyin: tests/test_core_pinyin.cpp src/core/session_state.hpp src/core/local_mock_dict.hpp src/core/ime_engine.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/test_ipc_cancellation: tests/test_ipc_cancellation.cpp src/ipc/protocol.hpp src/ipc/client_stub.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/test_privacy_guard: tests/test_privacy_guard.cpp src/ai_worker/feature_flags.hpp src/ai_worker/credential_store.hpp src/ai_worker/privacy_guard.hpp src/ai_worker/provider_interface.hpp src/ai_worker/mock_provider.hpp src/platform_win_tsf/tsf_adapter.hpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/test_ai_shelf: tests/test_ai_shelf.cpp $(wildcard src/ai_shelf/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@

$(BUILD_DIR)/hagemi_worker: src/ai_worker/worker_main.cpp $(wildcard src/ai_worker/*.hpp) | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@

test: all
	@echo "=== Running test_core_pinyin ==="
	./$(BUILD_DIR)/test_core_pinyin
	@echo "=== Running test_ipc_cancellation ==="
	./$(BUILD_DIR)/test_ipc_cancellation
	@echo "=== Running test_privacy_guard ==="
	./$(BUILD_DIR)/test_privacy_guard
	./$(BUILD_DIR)/test_ai_shelf
	python3 tests/test_worker_process.py ./$(BUILD_DIR)/hagemi_worker
	@echo "=== ALL LOCAL PROTOTYPE TESTS PASSED ==="

clean:
	rm -rf $(BUILD_DIR)
