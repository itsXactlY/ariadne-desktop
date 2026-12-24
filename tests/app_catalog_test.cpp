// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// AppCatalog strict-parser tests (PLAN.md §8). Pure CPU, no X11.

#include <fstream>
#include <string>

#include "desktop/app_catalog.hpp"
#include "test_common.hpp"

using namespace desktop;

namespace {

// A realistic fixture in the exact style of
// deployment/applications/applications.yaml (comments, inline comments,
// enabled/disabled mix).
const char* kFixture = R"(# Application manifest (PLAN.md §8). The daemon launches only `enabled: true`
# entries, and only what the image actually ships. Browser/editor/files are
# declared but disabled: their binaries are not in the runtime image yet.
applications:
  terminal:
    executable: /usr/bin/xterm
    enabled: true
  browser:
    executable: /usr/bin/firefox
    enabled: false   # not installed in image; enable after adding the package
  editor:
    executable: /usr/bin/gedit
    enabled: false   # not installed in image
  files:
    executable: /usr/bin/nautilus
    enabled: false
)";

void testValidManifest() {
    std::string err;
    auto r = AppCatalog::loadFromString(kFixture, err);
    CHECK(r.isOk());
    CHECK(err.empty());
    if (!r.isOk()) return;

    const AppCatalog& c = r.value();
    CHECK_EQ(c.entries().size(), static_cast<std::size_t>(4));

    const AppEntry* t = c.find("terminal");
    CHECK(t != nullptr);
    if (t) {
        CHECK_EQ(t->executable, std::string("/usr/bin/xterm"));
        CHECK(t->enabled);
        CHECK(t->args.empty());
    }
    CHECK_EQ(c.find("browser")->enabled, false);
    CHECK(c.find("nope") == nullptr);
    CHECK(c.canLaunch("terminal"));
    CHECK(!c.canLaunch("browser"));
    CHECK(!c.canLaunch("missing"));

    std::string desc = c.describe();
    CHECK(desc.find("terminal(enabled)") != std::string::npos);
    CHECK(desc.find("browser(disabled)") != std::string::npos);
}

void testArgsAndComments() {
    std::string err;
    const char* yaml =
        "applications:\n"
        "  # a comment line\n"
        "  editor:\n"
        "    executable: /usr/bin/gedit\n"
        "    enabled: true\n"
        "    args: [\"--new-window\", \"--disable-gpu\"]\n"
        "  calc:\n"
        "    executable: /usr/bin/bc\n"
        "    enabled: true\n"
        "    args: []\n";
    auto r = AppCatalog::loadFromString(yaml, err);
    CHECK(r.isOk());
    if (!r.isOk()) return;
    const AppEntry* e = r.value().find("editor");
    CHECK(e != nullptr);
    if (e) {
        CHECK_EQ(e->args.size(), static_cast<std::size_t>(2));
        if (e->args.size() == 2) {
            CHECK_EQ(e->args[0], std::string("--new-window"));
            CHECK_EQ(e->args[1], std::string("--disable-gpu"));
        }
    }
    const AppEntry* bc = r.value().find("calc");
    CHECK(bc != nullptr && bc->args.empty());
    CHECK(r.value().canLaunch("calc"));
}

void testInvalidManifests() {
    struct Case { const char* name; std::string yaml; };
    const std::vector<Case> cases = {
        {"empty", ""},
        {"blank lines only", "\n\n   \n"},
        {"missing applications key", "foo:\n  bar:\n"},
        {"wrong root", "application:\n  x:\n    executable: /bin/true\n    enabled: true\n"},
        {"root with inline value", "applications: x\n"},
        {"unknown top-level key",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\nother: 1\n"},
        {"unknown app field",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\n    shell: yes\n"},
        {"relative executable",
         "applications:\n  a:\n    executable: bin/true\n    enabled: true\n"},
        {"executable empty",
         "applications:\n  a:\n    executable:\n    enabled: true\n"},
        {"executable with space",
         "applications:\n  a:\n    executable: /bin/true --flag\n    enabled: true\n"},
        {"missing executable",
         "applications:\n  a:\n    enabled: true\n"},
        {"missing enabled",
         "applications:\n  a:\n    executable: /bin/true\n"},
        {"enabled wrong type (yes)",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: yes\n"},
        {"enabled quoted",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: \"true\"\n"},
        {"duplicate id",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\n"
         "  a:\n    executable: /bin/false\n    enabled: true\n"},
        {"empty id",
         "applications:\n  : \n    executable: /bin/true\n    enabled: true\n"},
        {"duplicate key in entry",
         "applications:\n  a:\n    executable: /bin/true\n    executable: /bin/false\n"
         "    enabled: true\n"},
        {"args not an array",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\n    args: x\n"},
        {"args non-string element",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\n"
         "    args: [1, 2]\n"},
        {"args unterminated",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\n"
         "    args: [\"a\"\n"},
        {"entry with no fields",
         "applications:\n  a:\n"},
        {"trailing garbage",
         "applications:\n  a:\n    executable: /bin/true\n    enabled: true\nnot a mapping\n"},
        {"tab indentation",
         "applications:\n\ta:\n\t  executable: /bin/true\n\t  enabled: true\n"},
    };
    for (const Case& c : cases) {
        std::string err;
        auto r = AppCatalog::loadFromString(c.yaml, err);
        bool bad = !r.isOk();
        bool reported = !err.empty();
        bool right_code = r.code() == ErrorCode::InvalidRequest;
        if (!(bad && reported && right_code)) {
            ::ddtest::reportFailure(__FILE__, __LINE__,
                                    std::string("case '") + c.name +
                                    "' should be rejected with InvalidRequest + message");
        }
        // No partial acceptance: a rejected file yields no usable catalog.
        if (r.isOk()) CHECK_EQ(r.value().entries().size(), static_cast<std::size_t>(0));
    }
}

void testLoadFile() {
    std::string dir = ddtest::scratchDir("app_catalog");
    std::string path = dir + "/applications.yaml";

    // Missing file -> NotFound.
    std::string err;
    auto r = AppCatalog::loadFile(dir + "/does_not_exist.yaml", err);
    CHECK(!r.isOk());
    CHECK(r.code() == ErrorCode::NotFound);
    CHECK(!err.empty());

    // Present file -> parses.
    {
        std::ofstream out(path, std::ios::binary);
        out << kFixture;
    }
    r = AppCatalog::loadFile(path, err);
    CHECK(r.isOk());
    if (r.isOk()) CHECK(r.value().canLaunch("terminal"));
}

// The real deployment manifest must parse as-is; xterm is present+enabled.
void testRealApplicationsYaml() {
    const char* candidates[] = {
        "deployment/applications/applications.yaml",
        "../deployment/applications/applications.yaml",
        "../../deployment/applications/applications.yaml",
    };
    std::string path;
    for (const char* p : candidates) {
        std::ifstream probe(p);
        if (probe.good()) { path = p; break; }
    }
    if (path.empty()) {
        ::ddtest::reportFailure(__FILE__, __LINE__,
                                "deployment/applications/applications.yaml not found");
        return;
    }

    std::string err;
    auto r = AppCatalog::loadFile(path, err);
    CHECK(r.isOk());
    if (!r.isOk()) {
        ::ddtest::reportFailure(__FILE__, __LINE__,
                                "real manifest failed to parse: " + r.message());
        return;
    }
    const AppCatalog& c = r.value();
    const AppEntry* terminal = c.find("terminal");
    CHECK(terminal != nullptr);
    if (terminal != nullptr) {
        CHECK_EQ(terminal->executable, std::string("/usr/bin/urxvt"));
        CHECK(terminal->enabled);
    }
    CHECK(c.canLaunch("terminal"));
    // Disabled entries exist but cannot launch.
    CHECK(!c.canLaunch("browser"));
    CHECK(c.find("browser") != nullptr);
}

}  // namespace

int main() {
    testValidManifest();
    testArgsAndComments();
    testInvalidManifests();
    testLoadFile();
    testRealApplicationsYaml();
    return ddtest::finish("app_catalog");
}