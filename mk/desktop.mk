# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

# mk/desktop.mk — desktop subsystem build definition (PLAN.md §4, §15).
# Included by the root Makefile. Single-invocation whole-target links:
# no per-TU objects, no external dependencies beyond the X11 client libs.
#
# Add each new test as tests/<name>_test.cpp — TEST_BINS picks it up via the
# wildcard; no other registration needed (PLAN.md §15: "Add each test to
# TEST_BINS through mk/desktop.mk").

# desktopd: native C++ desktop subsystem (PLAN.md §4).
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
               include/desktop/x_alive.hpp \
               include/desktop/core.hpp

TEST_SRC := $(wildcard tests/*_test.cpp)
TEST_BINS := $(patsubst tests/%_test.cpp,$(BUILD)/dd_%_tests,$(TEST_SRC))

.PHONY: manifest-info

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/desktopd: $(DESKTOP_SRC) $(DESKTOP_HDR) src/desktopd/desktopd_main.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(DESKTOP_SRC) src/desktopd/desktopd_main.cpp $(LDLIBS) -o $@

# desktop-cli: the inventory clerk — native UDS client for the daemon's
# verb surface (status/snapshot/launch/focus/type/key/close/wait/clipboard).
# Same subsystem sources as desktopd; only the main differs.
$(BUILD)/desktop-cli: $(DESKTOP_SRC) $(DESKTOP_HDR) src/desktop/cli.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $(DESKTOP_SRC) src/desktop/cli.cpp $(LDLIBS) -o $@

# Each test links the same subsystem sources minus the daemon main.
$(BUILD)/dd_%_tests: tests/%_test.cpp $(DESKTOP_SRC) $(DESKTOP_HDR) tests/test_common.hpp | $(BUILD)
	$(CXX) $(CXXFLAGS) $< $(DESKTOP_SRC) $(LDLIBS) -o $@

# Integration fixture (PLAN.md §16): standalone counter X11 app driven by
# dd_integration_tests; not part of any shipped binary. The test locates it
# next to its own executable (or via $DD_FIXTURE).
$(BUILD)/fixture_xapp: tests/fixture_xapp.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -o $@ $< $(LDLIBS)

$(BUILD)/dd_integration_tests: $(BUILD)/fixture_xapp

# Build provenance for deployment/.build-manifest (PLAN.md §15): the container
# build stage runs this and the result is extracted by scripts/build-image.sh.
manifest-info:
	@echo "compiler=$$($(CXX) --version | head -1)"
	@echo "build_flags=$(CXXFLAGS) $(LDLIBS)"