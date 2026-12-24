// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// ToolHandler — the bridge between the wire protocol (§9.1/§11) and
// DesktopCore. One function, one responsibility: turn a desktop_*
// RequestEnvelope into a DesktopCore call after strict schema validation.
//
// The handler never touches i3/X11 directly; all state flows through the
// core, so policy, freshness and verification gates apply uniformly.

#include "desktop/core.hpp"
#include "desktop/server.hpp"

namespace desktop {

// Build the FrameHandler installed on the DesktopServer. The core must
// outlive the handler. Requests arriving while the core is not open fail
// with NotReady (the daemon only installs the handler once the core is up,
// but the guard keeps the contract honest for tests).
DesktopServer::FrameHandler makeToolHandler(DesktopCore& core);

}  // namespace desktop