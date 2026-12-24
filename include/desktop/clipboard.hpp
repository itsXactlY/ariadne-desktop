// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// ClipboardService — minimal X11 selection owner for UTF-8 text (§7.2).
//
// Not a full clipboard daemon: this process owns CLIPBOARD + PRIMARY while a
// text is set, answers SelectionRequest events, and can request the current
// CLIPBOARD text (XConvertSelection + SelectionNotify).
//
// Contract:
//  - Single-threaded; pump() MUST be called from the daemon event loop while
//    a transfer may be in flight (getText polls with its own bounded wait).
//  - setText() replaces any previous ownership (XSetSelectionOwner).
//  - getText() returns NotReady on timeout; the requested data is copied,
//    never referenced (ownership may drop at any time).

#include <string>

#include "desktop/errors.hpp"

namespace desktop {

class ClipboardService {
public:
    ClipboardService() = default;
    ~ClipboardService();
    ClipboardService(const ClipboardService&) = delete;
    ClipboardService& operator=(const ClipboardService&) = delete;

    DesktopResult<void> open(const std::string& display,
                             const std::string& xauthority);
    void close();
    bool isOpen() const { return display_ != nullptr; }

    // Become owner of CLIPBOARD and PRIMARY with this UTF-8 text.
    DesktopResult<void> setText(const std::string& utf8);

    // Request the CLIPBOARD text, pumping the event loop until SelectionNotify
    // arrives or timeout_ms expires. Empty string on timeout (NotReady).
    DesktopResult<std::string> getText(int timeout_ms);

    // Process pending X events (SelectionRequest/SelectionNotify). Call from
    // the daemon loop; cheap when no events pending.
    void pump();

private:
    struct Display;  // Xlib handles + selection atoms
    Display* display_ = nullptr;
};

}  // namespace desktop
