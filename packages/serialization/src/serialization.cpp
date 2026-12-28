#include "pixelzero/serialization/serialization.hpp"

#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace pixelzero::serialization {

Result<bool> Value::as_bool() const {
    if (auto* p = std::get_if<bool>(&data)) return *p;
    return Err<bool>(Status::Error(ErrorDomain::Serialization, 1, "Expected bool"));
}
Result<int64_t> Value::as_int() const {
    if (auto* p = std::get_if<int64_t>(&data)) return *p;
    if (auto* d = std::get_if<double>(&data)) return static_cast<int64_t>(*d);
    return Err<int64_t>(Status::Error(ErrorDomain::Serialization, 2, "Expected int"));
}
Result<double> Value::as_double() const {
    if (auto* p = std::get_if<double>(&data)) return *p;
    if (auto* i = std::get_if<int64_t>(&data)) return static_cast<double>(*i);
    return Err<double>(Status::Error(ErrorDomain::Serialization, 3, "Expected double"));
}
Result<std::string_view> Value::as_string() const {
    if (auto* p = std::get_if<std::string>(&data)) return std::string_view(*p);
    return Err<std::string_view>(Status::Error(ErrorDomain::Serialization, 4, "Expected string"));
}
Result<const Array*> Value::as_array() const {
    if (auto* p = std::get_if<Array>(&data)) return p;
    return Err<const Array*>(Status::Error(ErrorDomain::Serialization, 5, "Expected array"));
}
Result<const Object*> Value::as_object() const {
    if (auto* p = std::get_if<Object>(&data)) return p;
    return Err<const Object*>(Status::Error(ErrorDomain::Serialization, 6, "Expected object"));
}

namespace {

class JsonParser {
public:
    explicit JsonParser(std::string_view s) : s_(s) {}

    Result<Value> parse() {
        skip_ws();
        auto v = parse_value();
        if (!v.has_value()) return v;
        skip_ws();
        if (pos_ != s_.size()) {
            return Err<Value>(Status::Error(ErrorDomain::Serialization, 10, "Trailing characters in JSON"));
        }
        return v;
    }

private:
    void skip_ws() {
        while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }

    Result<Value> parse_value() {
        skip_ws();
        if (pos_ >= s_.size()) return Err<Value>(Status::Error(ErrorDomain::Serialization, 11, "Unexpected EOF"));
        char c = s_[pos_];
        if (c == 'n') return parse_null();
        if (c == 't' || c == 'f') return parse_bool();
        if (c == '"') {
            auto str = parse_string();
            if (!str.has_value()) return Err<Value>(str.error());
            return Value(std::move(*str));
        }
        if (c == '[') return parse_array();
        if (c == '{') return parse_object();
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number();
        return Err<Value>(Status::Error(ErrorDomain::Serialization, 12, "Invalid JSON token"));
    }

    Result<Value> parse_null() {
        if (s_.substr(pos_, 4) == "null") { pos_ += 4; return Value(nullptr); }
        return Err<Value>(Status::Error(ErrorDomain::Serialization, 13, "Invalid null literal"));
    }

    Result<Value> parse_bool() {
        if (s_.substr(pos_, 4) == "true") { pos_ += 4; return Value(true); }
        if (s_.substr(pos_, 5) == "false") { pos_ += 5; return Value(false); }
        return Err<Value>(Status::Error(ErrorDomain::Serialization, 14, "Invalid bool literal"));
    }

    Result<std::string> parse_string() {
        ++pos_; // skip '"'
        std::string out;
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (pos_ >= s_.size()) break;
                char esc = s_[pos_++];
                switch (esc) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(esc); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return Err<std::string>(Status::Error(ErrorDomain::Serialization, 15, "Unterminated JSON string"));
    }

    Result<Value> parse_number() {
        size_t start = pos_;
        bool is_float = false;
        if (s_[pos_] == '-') ++pos_;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            is_float = true; ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            is_float = true; ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
        }
        std::string tok(s_.substr(start, pos_ - start));
        if (is_float) return Value(std::strtod(tok.c_str(), nullptr));
        return Value(static_cast<int64_t>(std::strtoll(tok.c_str(), nullptr, 10)));
    }

    Result<Value> parse_array() {
        ++pos_; // '['
        Array arr;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return Value(std::move(arr)); }
        for (;;) {
            auto elem = parse_value();
            if (!elem.has_value()) return elem;
            arr.push_back(std::move(*elem));
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return Value(std::move(arr)); }
            return Err<Value>(Status::Error(ErrorDomain::Serialization, 16, "Expected ',' or ']' in array"));
        }
    }

    Result<Value> parse_object() {
        ++pos_; // '{'
        Object obj;
        skip_ws();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return Value(std::move(obj)); }
        for (;;) {
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != '"') {
                return Err<Value>(Status::Error(ErrorDomain::Serialization, 17, "Expected string key in object"));
            }
            auto key = parse_string();
            if (!key.has_value()) return Err<Value>(key.error());
            skip_ws();
            if (pos_ >= s_.size() || s_[pos_] != ':') {
                return Err<Value>(Status::Error(ErrorDomain::Serialization, 18, "Expected ':' after object key"));
            }
            ++pos_;
            auto val = parse_value();
            if (!val.has_value()) return val;
            obj[std::move(*key)] = std::move(*val);
            skip_ws();
            if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return Value(std::move(obj)); }
            return Err<Value>(Status::Error(ErrorDomain::Serialization, 19, "Expected ',' or '}' in object"));
        }
    }

    std::string_view s_;
    size_t pos_ = 0;
};

void write_json(const Value& v, std::ostringstream& out) {
    if (v.is_null()) { out << "null"; }
    else if (v.is_bool()) { out << (std::get<bool>(v.data) ? "true" : "false"); }
    else if (v.is_int()) { out << std::get<int64_t>(v.data); }
    else if (v.is_double()) { out << std::get<double>(v.data); }
    else if (v.is_string()) {
        out << '"';
        for (char c : std::get<std::string>(v.data)) {
            if (c == '"') out << "\\\"";
            else if (c == '\\') out << "\\\\";
            else if (c == '\n') out << "\\n";
            else out << c;
        }
        out << '"';
    } else if (v.is_array()) {
        out << '[';
        const auto& a = std::get<Array>(v.data);
        for (size_t i = 0; i < a.size(); ++i) {
            if (i > 0) out << ',';
            write_json(a[i], out);
        }
        out << ']';
    } else if (v.is_object()) {
        out << '{';
        const auto& o = std::get<Object>(v.data);
        bool first = true;
        for (const auto& [k, val] : o) {
            if (!first) out << ',';
            first = false;
            write_json(Value(k), out);
            out << ':';
            write_json(val, out);
        }
        out << '}';
    }
}

enum BinTag : uint8_t {
    TagNull = 0, TagFalse = 1, TagTrue = 2, TagInt64 = 3, TagDouble = 4,
    TagString = 5, TagArray = 6, TagObject = 7
};

void push_u32(std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}
void push_u64(std::vector<uint8_t>& out, uint64_t v) {
    for (int i = 0; i < 8; ++i) out.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

void encode_bin_rec(const Value& v, std::vector<uint8_t>& out) {
    if (v.is_null()) { out.push_back(TagNull); }
    else if (v.is_bool()) { out.push_back(std::get<bool>(v.data) ? TagTrue : TagFalse); }
    else if (v.is_int()) {
        out.push_back(TagInt64);
        push_u64(out, static_cast<uint64_t>(std::get<int64_t>(v.data)));
    } else if (v.is_double()) {
        out.push_back(TagDouble);
        uint64_t bits = 0;
        double d = std::get<double>(v.data);
        std::memcpy(&bits, &d, 8);
        push_u64(out, bits);
    } else if (v.is_string()) {
        out.push_back(TagString);
        const auto& s = std::get<std::string>(v.data);
        push_u32(out, static_cast<uint32_t>(s.size()));
        out.insert(out.end(), s.begin(), s.end());
    } else if (v.is_array()) {
        out.push_back(TagArray);
        const auto& a = std::get<Array>(v.data);
        push_u32(out, static_cast<uint32_t>(a.size()));
        for (const auto& elem : a) encode_bin_rec(elem, out);
    } else if (v.is_object()) {
        out.push_back(TagObject);
        const auto& o = std::get<Object>(v.data);
        push_u32(out, static_cast<uint32_t>(o.size()));
        for (const auto& [k, val] : o) {
            push_u32(out, static_cast<uint32_t>(k.size()));
            out.insert(out.end(), k.begin(), k.end());
            encode_bin_rec(val, out);
        }
    }
}

Result<Value> decode_bin_rec(std::span<const uint8_t> bytes, size_t& pos) {
    auto need = [&](size_t n) -> bool { return pos + n <= bytes.size(); };
    auto rd32 = [&]() -> uint32_t {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= (static_cast<uint32_t>(bytes[pos++]) << (i * 8));
        return v;
    };
    auto rd64 = [&]() -> uint64_t {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(bytes[pos++]) << (i * 8));
        return v;
    };

    if (!need(1)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 30, "Truncated binary stream"));
    uint8_t tag = bytes[pos++];
    switch (tag) {
        case TagNull:  return Value(nullptr);
        case TagFalse: return Value(false);
        case TagTrue:  return Value(true);
        case TagInt64:
            if (!need(8)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 31, "Truncated int64"));
            return Value(static_cast<int64_t>(rd64()));
        case TagDouble: {
            if (!need(8)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 32, "Truncated double"));
            uint64_t bits = rd64();
            double d = 0.0;
            std::memcpy(&d, &bits, 8);
            return Value(d);
        }
        case TagString: {
            if (!need(4)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 33, "Truncated string len"));
            uint32_t len = rd32();
            if (!need(len)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 34, "Truncated string body"));
            std::string s(reinterpret_cast<const char*>(bytes.data() + pos), len);
            pos += len;
            return Value(std::move(s));
        }
        case TagArray: {
            if (!need(4)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 35, "Truncated array len"));
            uint32_t n = rd32();
            Array a; a.reserve(n);
            for (uint32_t i = 0; i < n; ++i) {
                auto v = decode_bin_rec(bytes, pos);
                if (!v.has_value()) return v;
                a.push_back(std::move(*v));
            }
            return Value(std::move(a));
        }
        case TagObject: {
            if (!need(4)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 36, "Truncated object len"));
            uint32_t n = rd32();
            Object o;
            for (uint32_t i = 0; i < n; ++i) {
                if (!need(4)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 37, "Truncated key len"));
                uint32_t klen = rd32();
                if (!need(klen)) return Err<Value>(Status::Error(ErrorDomain::Serialization, 38, "Truncated key body"));
                std::string k(reinterpret_cast<const char*>(bytes.data() + pos), klen);
                pos += klen;
                auto v = decode_bin_rec(bytes, pos);
                if (!v.has_value()) return v;
                o[std::move(k)] = std::move(*v);
            }
            return Value(std::move(o));
        }
        default:
            return Err<Value>(Status::Error(ErrorDomain::Serialization, 39, "Unknown binary codec tag"));
    }
}

} // namespace

Result<Value> parse_json(std::string_view text) {
    return JsonParser(text).parse();
}

std::string to_json(const Value& value) {
    std::ostringstream oss;
    write_json(value, oss);
    return oss.str();
}

std::vector<uint8_t> encode_binary(const Value& value) {
    std::vector<uint8_t> out;
    encode_bin_rec(value, out);
    return out;
}

Result<Value> decode_binary(std::span<const uint8_t> bytes) {
    size_t pos = 0;
    return decode_bin_rec(bytes, pos);
}

} // namespace pixelzero::serialization
