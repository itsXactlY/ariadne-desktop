// Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial

#pragma once
// Minimal JSON value type for the desktopd wire envelope (PLAN.md §9.1).
//
// Ownership/contract: value semantics, no third-party dependencies. Supports
// exactly what the fixed envelope shape needs: null, bool, number (integer-
// preserving), string, array, object. Parse is strict and bounded; serialize
// is compact. Object key order is insertion-sorted (std::map). Not intended
// for general-purpose JSON work beyond this subsystem.

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace desktop {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;

    Json() = default;  // null

    static Json boolean(bool b) { Json j; j.type_ = Type::Bool; j.b_ = b; return j; }
    static Json number(double d) { Json j; j.type_ = Type::Number; j.d_ = d; j.int_ = 0; j.is_int_ = false; return j; }
    static Json integer(std::int64_t i) { Json j; j.type_ = Type::Number; j.d_ = static_cast<double>(i); j.int_ = i; j.is_int_ = true; return j; }
    static Json string(std::string s) { Json j; j.type_ = Type::String; j.s_ = std::move(s); return j; }
    static Json array(Array a) { Json j; j.type_ = Type::Array; j.a_ = std::make_shared<Array>(std::move(a)); return j; }
    static Json object(Object o) { Json j; j.type_ = Type::Object; j.o_ = std::make_shared<Object>(std::move(o)); return j; }

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBool() const { return type_ == Type::Bool; }
    bool isNumber() const { return type_ == Type::Number; }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    bool asBool() const { return b_; }
    double asNumber() const { return d_; }
    bool isInteger() const;  // integral value representable as int64
    std::int64_t asInteger() const;
    const std::string& asString() const { return s_; }
    const Array& asArray() const { return *a_; }
    const Object& asObject() const { return *o_; }

    // Mutable construction helpers (object/array must already be the right
    // type; caller checked with isObject/isArray).
    Json& operator[](const std::string& key) {
        if (type_ != Type::Object) { type_ = Type::Object; o_ = std::make_shared<Object>(); }
        return (*o_)[key];
    }
    Json& operator[](std::size_t idx) {
        if (type_ != Type::Array) { type_ = Type::Array; a_ = std::make_shared<Array>(); }
        if (idx >= a_->size()) a_->resize(idx + 1);
        return (*a_)[idx];
    }
    // Read-only access: missing key yields a stable null Json (never mutates).
    const Json& operator[](const std::string& key) const {
        static const Json kNull;
        if (type_ != Type::Object || !o_) return kNull;
        const auto it = o_->find(key);
        return it == o_->end() ? kNull : it->second;
    }
    void pushBack(Json v) {
        if (type_ != Type::Array) { type_ = Type::Array; a_ = std::make_shared<Array>(); }
        a_->push_back(std::move(v));
    }
    bool contains(const std::string& key) const {
        return type_ == Type::Object && o_->count(key) != 0;
    }
    void erase(const std::string& key) {
        if (type_ == Type::Object && o_) o_->erase(key);
    }

    // Parse strict JSON. On failure returns false and sets err.
    static bool parse(const std::string& text, Json& out, std::string& err);

    // Compact serialization; escapes per RFC 8259.
    std::string serialize() const;

    bool operator==(const Json& other) const;
    bool operator!=(const Json& other) const { return !(*this == other); }

private:
    void serializeInto(std::string& out) const;

    Type type_ = Type::Null;
    bool b_ = false;
    double d_ = 0.0;
    std::int64_t int_ = 0;
    bool is_int_ = false;
    std::string s_;
    std::shared_ptr<Array> a_;
    std::shared_ptr<Object> o_;
};

}  // namespace desktop