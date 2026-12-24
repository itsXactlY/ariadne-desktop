// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

// Minimal JSON parse/serialize for the desktopd envelope (see json.hpp).

#include "desktop/json.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>

namespace desktop {

namespace {

void writeEscaped(std::string& out, const std::string& s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void writeNumber(std::string& out, const Json& j) {
    if (j.isInteger()) {
        out += std::to_string(static_cast<long long>(j.asInteger()));
        return;
    }
    double d = j.asNumber();
    if (std::isfinite(d)) {
        char buf[40];
        int n = std::snprintf(buf, sizeof(buf), "%.17g", d);
        out.append(buf, static_cast<std::size_t>(n));
    } else {
        out += "null";
    }
}

struct Parser {
    const std::string& s;
    std::size_t i = 0;
    std::string err;

    explicit Parser(const std::string& text) : s(text) {}

    bool fail(const std::string& m) {
        if (err.empty()) err = m;
        return false;
    }
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r')) ++i;
    }
    bool consume(char c) {
        ws();
        if (i < s.size() && s[i] == c) { ++i; return true; }
        return fail(std::string("expected '") + c + "'");
    }
    bool literal(const char* lit) {
        std::size_t n = std::strlen(lit);
        if (s.compare(i, n, lit) == 0) { i += n; return true; }
        return fail(std::string("expected '") + lit + "'");
    }

    bool parseValue(Json& out) {
        ws();
        if (i >= s.size()) return fail("unexpected end of input");
        char c = s[i];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') { out = Json::string(parseString()); return err.empty(); }
        if (c == 't') { if (!literal("true")) return false; out = Json::boolean(true); return true; }
        if (c == 'f') { if (!literal("false")) return false; out = Json::boolean(false); return true; }
        if (c == 'n') { if (!literal("null")) return false; out = Json(); return true; }
        return parseNumber(out);
    }

    bool parseNumber(Json& out) {
        std::size_t start = i;
        if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
        bool digits = false, frac = false, exp = false;
        while (i < s.size()) {
            char c = s[i];
            if (c >= '0' && c <= '9') { digits = true; ++i; }
            else if (c == '.' && !frac && !exp) { frac = true; ++i; }
            else if ((c == 'e' || c == 'E') && !exp && digits) { exp = true; ++i;
                if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i; }
            else break;
        }
        if (!digits) return fail("invalid number");
        std::string tok = s.substr(start, i - start);
        if (!frac && !exp) {
            // Preserve integer fidelity when it fits in int64.
            errno = 0;
            long long v = std::strtoll(tok.c_str(), nullptr, 10);
            if (errno == 0) { out = Json::integer(static_cast<std::int64_t>(v)); return true; }
        }
        char* end = nullptr;
        double d = std::strtod(tok.c_str(), &end);
        if (end == tok.c_str()) return fail("invalid number");
        out = Json::number(d);
        return true;
    }

    bool parseStringRaw(std::string& out) {
        if (!consume('"')) return false;
        out.clear();
        for (;;) {
            if (i >= s.size()) return fail("unterminated string");
            char c = s[i++];
            if (c == '"') return true;
            if (c != '\\') { out.push_back(c); continue; }
            if (i >= s.size()) return fail("unterminated escape");
            char e = s[i++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (i + 4 > s.size()) return fail("bad \\u escape");
                    unsigned int cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        char h = s[i + k];
                        unsigned int v;
                        if (h >= '0' && h <= '9') v = static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') v = static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') v = static_cast<unsigned>(h - 'A' + 10);
                        else return fail("bad \\u escape");
                        cp = cp * 16 + v;
                    }
                    i += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() &&
                        s[i] == '\\' && s[i + 1] == 'u') {
                        unsigned int lo = 0;
                        for (int k = 0; k < 4; ++k) {
                            char h = s[i + 2 + k];
                            unsigned int v;
                            if (h >= '0' && h <= '9') v = static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') v = static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') v = static_cast<unsigned>(h - 'A' + 10);
                            else return fail("bad surrogate");
                            lo = lo * 16 + v;
                        }
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            i += 6;
                        }
                    }
                    // Encode code point as UTF-8.
                    if (cp < 0x80) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else if (cp < 0x10000) {
                        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                    break;
                }
                default: return fail("invalid escape");
            }
        }
    }

    std::string parseString() {
        std::string out;
        parseStringRaw(out);
        return out;
    }

    bool parseObject(Json& out) {
        if (!consume('{')) return false;
        Json::Object obj;
        ws();
        if (i < s.size() && s[i] == '}') { ++i; out = Json::object(std::move(obj)); return true; }
        for (;;) {
            std::string key = parseString();
            if (!err.empty()) return false;
            if (!consume(':')) return false;
            Json v;
            if (!parseValue(v)) return false;
            obj[std::move(key)] = std::move(v);
            ws();
            if (i < s.size() && s[i] == ',') { ++i; continue; }
            if (!consume('}')) return false;
            out = Json::object(std::move(obj));
            return true;
        }
    }

    bool parseArray(Json& out) {
        if (!consume('[')) return false;
        Json::Array arr;
        ws();
        if (i < s.size() && s[i] == ']') { ++i; out = Json::array(std::move(arr)); return true; }
        for (;;) {
            Json v;
            if (!parseValue(v)) return false;
            arr.push_back(std::move(v));
            ws();
            if (i < s.size() && s[i] == ',') { ++i; continue; }
            if (!consume(']')) return false;
            out = Json::array(std::move(arr));
            return true;
        }
    }
};

}  // namespace

bool Json::isInteger() const {
    if (type_ != Type::Number) return false;
    if (is_int_) return true;
    return std::isfinite(d_) && d_ == std::floor(d_) &&
           d_ >= -9.2233720368547758e18 && d_ <= 9.2233720368547758e18;
}

std::int64_t Json::asInteger() const {
    if (is_int_) return int_;
    return static_cast<std::int64_t>(d_);
}

bool Json::parse(const std::string& text, Json& out, std::string& err) {
    Parser p(text);
    Json v;
    if (!p.parseValue(v)) { err = p.err.empty() ? "parse error" : p.err; return false; }
    p.ws();
    if (p.i != text.size()) { err = "trailing characters"; return false; }
    out = std::move(v);
    err.clear();
    return true;
}

void Json::serializeInto(std::string& out) const {
    switch (type_) {
        case Type::Null: out += "null"; break;
        case Type::Bool: out += b_ ? "true" : "false"; break;
        case Type::Number: writeNumber(out, *this); break;
        case Type::String: writeEscaped(out, s_); break;
        case Type::Array: {
            out.push_back('[');
            for (std::size_t i = 0; i < a_->size(); ++i) {
                if (i) out.push_back(',');
                (*a_)[i].serializeInto(out);
            }
            out.push_back(']');
            break;
        }
        case Type::Object: {
            out.push_back('{');
            bool first = true;
            for (const auto& [k, v] : *o_) {
                if (!first) out.push_back(',');
                first = false;
                writeEscaped(out, k);
                out.push_back(':');
                v.serializeInto(out);
            }
            out.push_back('}');
            break;
        }
    }
}

std::string Json::serialize() const {
    std::string out;
    serializeInto(out);
    return out;
}

bool Json::operator==(const Json& o) const {
    if (type_ != o.type_) return false;
    switch (type_) {
        case Type::Null: return true;
        case Type::Bool: return b_ == o.b_;
        case Type::Number: return d_ == o.d_;
        case Type::String: return s_ == o.s_;
        case Type::Array: return a_->size() == o.a_->size() &&
            std::equal(a_->begin(), a_->end(), o.a_->begin());
        case Type::Object: return *o_ == *o.o_;
    }
    return false;
}

}  // namespace desktop