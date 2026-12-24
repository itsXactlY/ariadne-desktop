// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Accessibility layer — the text/structured observation path that the
// screenshot path supplements (PLAN.md §12).
//
// MVP scope (no heavyweight AT-SPI stack in the pod):
//  - focused window title + geometry + workspace (from i3)
//  - window tree listing (title, class, geometry, state)
//  - clipboard content
//  - application catalog listing
// Later: optional AT-SPI/SPI callability hooks — keep the interface
// forward-compatible so a future at-spi provider can slot in without
// changing DesktopCore.

#include <string>

#include "desktop/errors.hpp"
#include "desktop/state.hpp"
#include "desktop/types.hpp"

namespace desktop {

class ClipboardService;

class Accessibility {
public:
    explicit Accessibility(const DesktopState& state) : state_(state) {}

    // JSON payloads for desktop_observe's accessibility section.
    Json focusedWindowJson() const;
    Json windowTreeJson() const;
    // Requires the clipboard service to be open; returns NotReady otherwise.
    DesktopResult<Json> clipboardJson(ClipboardService& clipboard);

private:
    const DesktopState& state_;
};

}  // namespace desktop
