// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// AppCatalog — the launch allowlist (PLAN.md §8, §11, §17.9).
//
// Contract:
//  - The ONLY source of launchable programs. The model never provides
//    executable paths; it provides an app id.
//  - Parsed from the fixed-schema YAML subset used by
//    deployment/applications/applications.yaml:
//        applications:
//          <id>:
//            executable: /abs/path      (required, must be absolute)
//            enabled: true|false        (required)
//            args: ["..."]              (optional, fixed argv, no shell)
//  - Unknown keys, relative paths, empty ids, duplicate ids -> reject the
//    whole file (InvalidRequest). No partial acceptance.
//  - Launch executes argv[0]=executable with the listed args via posix_spawn;
//    never /bin/sh -c, never PATH lookup, never shell metacharacters.

#include <string>
#include <vector>

#include "desktop/errors.hpp"

namespace desktop {

struct AppEntry {
    std::string id;                    // manifest key
    std::string executable;            // absolute path
    std::vector<std::string> args;     // fixed argv tail (may be empty)
    bool enabled = false;
};

class AppCatalog {
public:
    // Strict parse of the manifest subset. Returns NotFound/InvalidRequest
    // with err set on any violation.
    static DesktopResult<AppCatalog> loadFile(const std::string& path,
                                              std::string& err);
    static DesktopResult<AppCatalog> loadFromString(const std::string& yaml,
                                                    std::string& err);

    const std::vector<AppEntry>& entries() const { return entries_; }
    const AppEntry* find(const std::string& id) const;
    // True only when the entry exists AND enabled.
    bool canLaunch(const std::string& id) const;
    // Human-readable summary for desktop_status (ids + enabled flags).
    std::string describe() const;

private:
    std::vector<AppEntry> entries_;
};

}  // namespace desktop
