// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// AppCatalog — strict parser for the fixed-schema YAML subset (PLAN.md §8).
//
// Grammar accepted (and NOTHING else):
//   applications:
//     <id>:
//       executable: /abs/path
//       enabled: true|false
//       args: ["...", "..."]        (optional, JSON-style flow array)
//
// Comments (#, outside quotes) and blank lines are ignored. Any violation
// rejects the WHOLE file with InvalidRequest: unknown keys, relative
// executables, empty ids, duplicate ids, wrong types, tabs in indentation,
// missing required keys. No partial acceptance.

#include "desktop/app_catalog.hpp"

#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>

namespace desktop {

namespace {

// One significant line: indentation (spaces only) + content with any
// comment stripped. Returns false on a structural error (tab in indent).
bool scanLine(const std::string& raw, int& indent, std::string& text) {
    bool in_quote = false;
    std::string body;
    for (std::size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (in_quote) {
            body.push_back(c);
            if (c == '\\' && i + 1 < raw.size()) { body.push_back(raw[++i]); continue; }
            if (c == '"') in_quote = false;
            continue;
        }
        if (c == '"') { in_quote = true; body.push_back(c); continue; }
        if (c == '#') break;  // comment to end of line
        body.push_back(c);
    }
    // Trailing whitespace is insignificant.
    while (!body.empty() && (body.back() == ' ' || body.back() == '\t' || body.back() == '\r')) {
        body.pop_back();
    }
    indent = 0;
    while (indent < static_cast<int>(body.size()) && body[static_cast<std::size_t>(indent)] == ' ') {
        ++indent;
    }
    // Tabs may not be used for indentation.
    if (indent < static_cast<int>(body.size()) && body[static_cast<std::size_t>(indent)] == '\t') {
        return false;
    }
    text = body.substr(static_cast<std::size_t>(indent));
    // Blank (or comment-only) lines are simply skipped by the caller.
    return true;
}

bool isTrimmed(const std::string& s) {
    for (char c : s) {
        if (c != ' ' && c != '\t') return false;
    }
    return true;
}

std::string trimCopy(const std::string& s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t')) --e;
    return s.substr(b, e - b);
}

// An id must be a single bare token: non-empty, no whitespace, no ':' or '#'
// or quote characters.
bool isValidAppId(const std::string& id) {
    if (id.empty()) return false;
    for (char c : id) {
        if (c == ' ' || c == '\t' || c == ':' || c == '#' || c == '"' || c == '\'') return false;
    }
    return true;
}

// An executable must be absolute, non-trivial, and free of whitespace and
// shell/quote metacharacters (launch is posix_spawn argv, never a shell).
bool isValidExecutable(const std::string& exe) {
    if (exe.size() < 2 || exe[0] != '/') return false;
    for (char c : exe) {
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') return false;
        switch (c) {
            case '"': case '\'': case '`': case '$': case '\\':
            case ';': case '|': case '&': case '*': case '?':
            case '<': case '>': case '(': case ')':
                return false;
            default:
                break;
        }
    }
    return true;
}

// Parse a JSON-style flow array of double-quoted strings: ["a", "b"] or [].
bool parseFlowArgs(const std::string& v, std::vector<std::string>& args) {
    if (v.size() < 2 || v.front() != '[' || v.back() != ']') return false;
    std::string inner = v.substr(1, v.size() - 2);
    if (isTrimmed(inner)) { args.clear(); return true; }  // []
    std::size_t i = 0;
    for (;;) {
        while (i < inner.size() && (inner[i] == ' ' || inner[i] == '\t')) ++i;
        if (i >= inner.size() || inner[i] != '"') return false;
        ++i;
        std::string item;
        bool closed = false;
        while (i < inner.size()) {
            char c = inner[i++];
            if (c == '\\') {
                if (i >= inner.size()) return false;
                char e = inner[i++];
                switch (e) {
                    case '"': item.push_back('"'); break;
                    case '\\': item.push_back('\\'); break;
                    case 'n': item.push_back('\n'); break;
                    case 't': item.push_back('\t'); break;
                    default: return false;  // no other escapes in this subset
                }
                continue;
            }
            if (c == '"') { closed = true; break; }
            if (c == '\n' || c == '\r') return false;
            item.push_back(c);
        }
        if (!closed) return false;
        args.push_back(std::move(item));
        while (i < inner.size() && (inner[i] == ' ' || inner[i] == '\t')) ++i;
        if (i >= inner.size()) return true;  // last item, closing ']' already stripped
        if (inner[i] == ',') { ++i; continue; }
        return false;
    }
}

struct PartialApp {
    std::string id;
    std::string executable;
    bool has_executable = false;
    bool enabled = false;
    bool has_enabled = false;
    std::vector<std::string> args;
    std::unordered_set<std::string> seen_keys;
};

bool parseKeyedLine(const std::string& text, std::string& key, std::string& value) {
    std::size_t colon = text.find(':');
    if (colon == std::string::npos) return false;
    key = trimCopy(text.substr(0, colon));
    value = trimCopy(text.substr(colon + 1));
    return !key.empty();
}

}  // namespace

DesktopResult<AppCatalog> AppCatalog::loadFromString(const std::string& yaml,
                                                     std::string& err) {
    // Split into lines.
    std::vector<std::string> raw_lines;
    {
        std::istringstream in(yaml);
        std::string line;
        while (std::getline(in, line)) raw_lines.push_back(line);
    }

    struct Scan { int indent; std::string text; };
    std::vector<Scan> lines;
    for (const std::string& raw : raw_lines) {
        int indent = 0;
        std::string text;
        if (!scanLine(raw, indent, text)) {
            err = "tab character used for indentation";
            return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
        }
        if (!text.empty()) lines.push_back({indent, text});
    }

    if (lines.empty()) {
        err = "manifest is empty";
        return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
    }

    // First significant line must be exactly `applications:` at column 0.
    if (lines[0].indent != 0 || lines[0].text != "applications:") {
        err = "manifest must start with a top-level 'applications:' key";
        return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
    }

    AppCatalog catalog;
    bool have_apps_key = false;  // became true once we see the first app id
    int id_indent = -1;
    std::unordered_set<std::string> seen_ids;
    PartialApp current;

    for (std::size_t li = 1; li < lines.size(); ++li) {
        const int indent = lines[li].indent;
        const std::string& text = lines[li].text;

        if (indent > 0) {
            // Decide whether this is an app-id line or a field line.
            if (id_indent < 0) {
                // First nested level establishes the id indentation.
                if (text.back() != ':') {
                    err = "expected '<id>:' mapping under 'applications:'";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                std::string id = text.substr(0, text.size() - 1);
                if (!isValidAppId(id)) {
                    err = "invalid or empty application id at line " + std::to_string(li + 1);
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                if (!seen_ids.insert(id).second) {
                    err = "duplicate application id '" + id + "'";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                id_indent = indent;
                current = PartialApp{};
                current.id = id;
                have_apps_key = true;
                continue;
            }
            if (indent == id_indent) {
                // Another app id at the same level.
                if (text.back() != ':') {
                    err = "expected '<id>:' mapping at line " + std::to_string(li + 1);
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                std::string id = text.substr(0, text.size() - 1);
                if (!isValidAppId(id)) {
                    err = "invalid or empty application id at line " + std::to_string(li + 1);
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                if (!seen_ids.insert(id).second) {
                    err = "duplicate application id '" + id + "'";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                // Finalize the previous entry.
                if (!current.has_executable || !current.has_enabled) {
                    err = "application '" + current.id + "' is missing executable/enabled";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                AppEntry entry;
                entry.id = current.id;
                entry.executable = current.executable;
                entry.args = std::move(current.args);
                entry.enabled = current.enabled;
                catalog.entries_.push_back(std::move(entry));
                current = PartialApp{};
                current.id = id;
                continue;
            }
            if (indent < id_indent) {
                err = "unexpected indentation at line " + std::to_string(li + 1);
                return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
            }
            // Field of the current app (indent > id_indent).
            std::string key, value;
            if (!parseKeyedLine(text, key, value)) {
                err = "malformed line " + std::to_string(li + 1);
                return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
            }
            if (!current.seen_keys.insert(key).second) {
                err = "duplicate key '" + key + "' in application '" + current.id + "'";
                return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
            }
            if (key == "executable") {
                if (value.empty()) {
                    err = "application '" + current.id + "': executable is empty";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                if (!isValidExecutable(value)) {
                    err = "application '" + current.id +
                          "': executable must be an absolute path without shell metacharacters";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
                current.executable = value;
                current.has_executable = true;
            } else if (key == "enabled") {
                if (value == "true") {
                    current.enabled = true;
                    current.has_enabled = true;
                } else if (value == "false") {
                    current.enabled = false;
                    current.has_enabled = true;
                } else {
                    err = "application '" + current.id +
                          "': enabled must be true or false";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
            } else if (key == "args") {
                if (!parseFlowArgs(value, current.args)) {
                    err = "application '" + current.id +
                          "': args must be a flow array of quoted strings";
                    return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
                }
            } else {
                err = "unknown key '" + key + "' in application '" + current.id + "'";
                return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
            }
            continue;
        }

        // indent == 0 below 'applications:' — anything else is rejected.
        err = "unexpected top-level content at line " + std::to_string(li + 1);
        return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
    }

    if (!have_apps_key) {
        err = "'applications:' mapping is empty";
        return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
    }
    if (current.id.empty() || !current.has_executable || !current.has_enabled) {
        err = "last application is missing executable/enabled";
        return DesktopResult<AppCatalog>::makeError(ErrorCode::InvalidRequest, err);
    }
    AppEntry entry;
    entry.id = current.id;
    entry.executable = current.executable;
    entry.args = std::move(current.args);
    entry.enabled = current.enabled;
    catalog.entries_.push_back(std::move(entry));

    err.clear();
    return DesktopResult<AppCatalog>::makeOk(std::move(catalog));
}

DesktopResult<AppCatalog> AppCatalog::loadFile(const std::string& path,
                                               std::string& err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err = "cannot read manifest '" + path + "'";
        return DesktopResult<AppCatalog>::makeError(ErrorCode::NotFound, err);
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    if (in.bad()) {
        err = "read error on manifest '" + path + "'";
        return DesktopResult<AppCatalog>::makeError(ErrorCode::NotFound, err);
    }
    return loadFromString(ss.str(), err);
}

const AppEntry* AppCatalog::find(const std::string& id) const {
    for (const AppEntry& e : entries_) {
        if (e.id == id) return &e;
    }
    return nullptr;
}

bool AppCatalog::canLaunch(const std::string& id) const {
    const AppEntry* e = find(id);
    return e != nullptr && e->enabled;
}

std::string AppCatalog::describe() const {
    std::ostringstream os;
    os << "applications:";
    for (const AppEntry& e : entries_) {
        os << ' ' << e.id << '(' << (e.enabled ? "enabled" : "disabled") << ')';
    }
    if (entries_.empty()) os << " (none)";
    return os.str();
}

}  // namespace desktop