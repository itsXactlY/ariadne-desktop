BUILD ?= build

# desktopd: native C++ desktop subsystem (PLAN.md §4). Single-invocation
# whole-target links, no per-TU objects, no external libraries.
CXX ?= g++
CXXFLAGS := -std=c++20 -Wall -Wextra -Werror -O2 -pipe -Iinclude
# X11/XTEST client libs: capture (XGetImage/XShm), input (XTEST), clipboard (selection).
LDLIBS := -lX11 -lXext -lXtst -lpng

DESKTOP_SRC := src/desktop/json.cpp \
               src/desktop/protocol.cpp \
               src/desktop/client.cpp \
               src/desktop/coordinator.cpp \
               src/desktop/config.cpp \
               src/desktop/app_catalog.cpp \
               src/desktop/policy.cpp \
               src/desktop/verifier.cpp \
               src/desktop/core.cpp \
               src/desktop/state.cpp \
               src/desktop/i3_ipc.cpp \
               src/desktop/capture.cpp \
               src/desktop/input.cpp \
               src/desktop/clipboard.cpp \
               src/desktop/tool_schema.cpp \
               src/desktop/tool_handler.cpp \
               src/desktop/session.cpp \
               src/desktop/server.cpp
DESKTOP_HDR := include/desktop/types.hpp \
               include/desktop/errors.hpp \
               include/desktop/json.hpp \
               include/desktop/protocol.hpp \
               include/desktop/session.hpp \
               include/desktop/server.hpp \
               include/desktop/action.hpp \
               include/desktop/coordinator.hpp \
               include/desktop/config.hpp \
               include/desktop/app_catalog.hpp \
               include/desktop/policy.hpp \
               include/desktop/verifier.hpp \
               include/desktop/state.hpp \
               include/desktop/i3_ipc.hpp \
               include/desktop/capture.hpp \
               include/desktop/input.hpp \
               include/desktop/clipboard.hpp \
               include/desktop/client.hpp \
               include/desktop/tool_schema.hpp \
               include/desktop/tool_handler.hpp \
               include/desktop/accessibility.hpp \
               include/desktop/core.hpp

TEST_SRC := $(wildcard tests/*_test.cpp)
TEST_BINS := $(patsubst tests/%_test.cpp,$(BUILD)/dd_%_tests,$(TEST_SRC))

.DEFAULT_GOAL := all
.PHONY: all test clean

all: $(BUILD)/desktopd $(TEST_BINS)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/desktopd: $(DESKTOP_SRC) $(DESKTOP_HDR) src/desktopd/desktopd_main.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(DESKTOP_SRC) src/desktopd/desktopd_main.cpp $(LDLIBS) -o $@

# Each test links the same subsystem sources minus the daemon main.
$(BUILD)/dd_%_tests: tests/%_test.cpp $(DESKTOP_SRC) $(DESKTOP_HDR) tests/test_common.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $< $(DESKTOP_SRC) $(LDLIBS) -o $@

test: $(TEST_BINS)
	@mkdir -p $(BUILD)/tmp; fail=0; \
	for t in $(TEST_BINS); do \
		echo "== $$t"; \
		DD_TEST_TMP=$(BUILD)/tmp ./$$t || { echo "FAILED: $$t"; fail=1; }; \
	done; \
	[ $$fail -eq 0 ]

clean:
	rm -rf $(BUILD)