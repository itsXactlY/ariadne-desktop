# Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

BUILD ?= build

# Desktop subsystem build definition lives in mk/desktop.mk (PLAN.md §15):
# sources, test registry, link rules, and the manifest-info provenance target.
include mk/desktop.mk

.DEFAULT_GOAL := all
.PHONY: all test clean manifest-info

all: $(BUILD)/desktopd $(BUILD)/desktop-cli $(TEST_BINS)

test: $(TEST_BINS)
	@mkdir -p $(BUILD)/tmp; fail=0; \
	for t in $(TEST_BINS); do \
		echo "== $$t"; \
		DD_TEST_TMP=$(BUILD)/tmp ./$$t || { echo "FAILED: $$t"; fail=1; }; \
	done; \
	[ $$fail -eq 0 ]

clean:
	rm -rf $(BUILD)