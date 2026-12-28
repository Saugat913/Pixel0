#pragma once

#include "pixelzero/foundation/status.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace pixelzero::serialization {

struct Value;
using Array  = std::vector<Value>;
using Object = std::map<std::string, Value>;

struct Value {
    using Storage = std::variant<std::nullptr_t, bool, int64_t, double, std::string, Array, Object>;
    Storage data{nullptr};

    Value() = default;
    Value(std::nullptr_t) : data(nullptr) {}
    Value(bool b) : data(b) {}
    Value(int i) : data(static_cast<int64_t>(i)) {}
    Value(int64_t i) : data(i) {}
    Value(double d) : data(d) {}
    Value(const char* s) : data(std::string(s)) {}
    Value(std::string s) : data(std::move(s)) {}
    Value(Array a) : data(std::move(a)) {}
    Value(Object o) : data(std::move(o)) {}

    [[nodiscard]] bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    [[nodiscard]] bool is_bool() const noexcept { return std::holds_alternative<bool>(data); }
    [[nodiscard]] bool is_int() const noexcept { return std::holds_alternative<int64_t>(data); }
    [[nodiscard]] bool is_double() const noexcept { return std::holds_alternative<double>(data); }
    [[nodiscard]] bool is_string() const noexcept { return std::holds_alternative<std::string>(data); }
    [[nodiscard]] bool is_array() const noexcept { return std::holds_alternative<Array>(data); }
    [[nodiscard]] bool is_object() const noexcept { return std::holds_alternative<Object>(data); }

    [[nodiscard]] Result<bool> as_bool() const;
    [[nodiscard]] Result<int64_t> as_int() const;
    [[nodiscard]] Result<double> as_double() const;
    [[nodiscard]] Result<std::string_view> as_string() const;
    [[nodiscard]] Result<const Array*> as_array() const;
    [[nodiscard]] Result<const Object*> as_object() const;
};

// RFC 8259 JSON parser & serializer
Result<Value> parse_json(std::string_view text);
std::string to_json(const Value& value);

// Compact tagged binary codec (zero-bloat binary wire format)
std::vector<uint8_t> encode_binary(const Value& value);
Result<Value> decode_binary(std::span<const uint8_t> bytes);

} // namespace pixelzero::serialization
