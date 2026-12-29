#include "pixelzero/serialization/serialization.hpp"

#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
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
    if (auto* d = std::get_if<double>(&data); d && *d >= -0x1p63 && *d < 0x1p63)
        return static_cast<int64_t>(*d);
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
        while (pos_ < s_.size() && std::string_view(" \t\r\n").find(s_[pos_]) != std::string_view::npos) ++pos_;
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

    bool read_hex_unit(uint32_t& unit) {
        if (s_.size() - pos_ < 4) return false;
        const char* first = s_.data() + pos_;
        const auto parsed = std::from_chars(first, first + 4, unit, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != first + 4) return false;
        pos_ += 4;
        return true;
    }

    bool append_unicode(std::string& out) {
        uint32_t cp;
        if (!read_hex_unit(cp)) return false;
        if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (s_.substr(pos_, 2) != "\\u") return false;
            pos_ += 2;
            uint32_t low;
            if (!read_hex_unit(low) || low < 0xDC00 || low > 0xDFFF) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
            return false;
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else {
            if (cp < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            } else {
                if (cp < 0x10000) {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                } else {
                    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 63)));
                }
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 63)));
            }
            out.push_back(static_cast<char>(0x80 | (cp & 63)));
        }
        return true;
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
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'u':
                        if (!append_unicode(out))
                            return Err<std::string>(ErrorDomain::Serialization, 20, "Invalid Unicode escape");
                        break;
                    default: return Err<std::string>(ErrorDomain::Serialization, 21, "Unknown escape");
                }
            } else {
                if (static_cast<unsigned char>(c) < 32)
                    return Err<std::string>(ErrorDomain::Serialization, 22, "Unescaped control character");
                out.push_back(c);
            }
        }
        return Err<std::string>(Status::Error(ErrorDomain::Serialization, 15, "Unterminated JSON string"));
    }

    Result<Value> parse_number() {
        const size_t start = pos_;
        auto take = [&](char c) {
            if (pos_ >= s_.size() || s_[pos_] != c) return false;
            ++pos_;
            return true;
        };
        auto digits = [&] {
            const size_t begin = pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
            return pos_ != begin;
        };
        auto invalid = [] { return Err<Value>(ErrorDomain::Serialization, 23, "Invalid or out-of-range number"); };
        take('-');
        if (!take('0') && !digits()) return invalid();
        bool fractional = take('.');
        if (fractional && !digits()) return invalid();
        if (take('e') || take('E')) {
            fractional = true;
            if (!take('-')) take('+');
            if (!digits()) return invalid();
        }
        const auto token = s_.substr(start, pos_ - start);
        if (!fractional) {
            int64_t value;
            const auto result = std::from_chars(token.data(), token.data() + token.size(), value);
            if (result.ec != std::errc{} || result.ptr != token.data() + token.size()) return invalid();
            return Value(value);
        }
        // Floating point from_chars is unavailable on some supported libc++ versions.
        std::istringstream input{std::string(token)};
        input.imbue(std::locale::classic());
        double value;
        if (!(input >> value) || !std::isfinite(value)) return invalid();
        return Value(value);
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
    else if (v.is_double()) {
        const auto d = std::get<double>(v.data);
        if (!std::isfinite(d)) { out << "null"; return; }
        std::ostringstream number;
        number.imbue(std::locale::classic());
        number << std::setprecision(std::numeric_limits<double>::max_digits10) << d;
        const auto text = number.str();
        out << text;
        if (text.find_first_of(".eE") == std::string::npos) out << ".0";
    }
    else if (v.is_string()) {
        out << '"';
        for (char c : std::get<std::string>(v.data)) {
            if (c == '"') out << "\\\"";
            else if (c == '\\') out << "\\\\";
            else if (c == '\n') out << "\\n";
            else if (static_cast<unsigned char>(c) < 32) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[c >> 4] << hex[c & 15];
            } else out << c;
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
    auto need = [&](size_t n) -> bool { return n <= bytes.size() - pos; };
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
            if (!need(n)) return Err<Value>(ErrorDomain::Serialization, 35, "Truncated array");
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
    oss.imbue(std::locale::classic());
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
    auto value = decode_bin_rec(bytes, pos);
    if (value && pos != bytes.size())
        return Err<Value>(ErrorDomain::Serialization, 40, "Trailing bytes after binary value");
    return value;
}

} // namespace pixelzero::serialization
