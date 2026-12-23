// src/json_mini.h — Header-only RFC 8259 UTF-8 JSON DOM, parser, serializer & file helpers.
#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ostim {

struct JsonValue {
    enum class Type : uint8_t {
        Null = 0,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    using Array  = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;

    Type        type   = Type::Null;
    bool        bVal   = false;
    double      nVal   = 0.0;
    std::string sVal;
    Array       aVal;
    Object      oVal;

    JsonValue() = default;
    JsonValue(std::nullptr_t) : type(Type::Null) {}
    JsonValue(bool b) : type(Type::Bool), bVal(b) {}
    JsonValue(int v) : type(Type::Number), nVal(static_cast<double>(v)) {}
    JsonValue(unsigned int v) : type(Type::Number), nVal(static_cast<double>(v)) {}
    JsonValue(int64_t v) : type(Type::Number), nVal(static_cast<double>(v)) {}
    JsonValue(uint64_t v) : type(Type::Number), nVal(static_cast<double>(v)) {}
    JsonValue(float v) : type(Type::Number), nVal(static_cast<double>(v)) {}
    JsonValue(double v) : type(Type::Number), nVal(v) {}
    JsonValue(const char* s) : type(Type::String), sVal(s ? s : "") {}
    JsonValue(std::string s) : type(Type::String), sVal(std::move(s)) {}
    JsonValue(Array a) : type(Type::Array), aVal(std::move(a)) {}
    JsonValue(Object o) : type(Type::Object), oVal(std::move(o)) {}

    static JsonValue array()  { JsonValue v; v.type = Type::Array;  return v; }
    static JsonValue object() { JsonValue v; v.type = Type::Object; return v; }

    bool isNull()   const { return type == Type::Null; }
    bool isBool()   const { return type == Type::Bool; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray()  const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    bool asBool(bool def = false) const {
        if (type == Type::Bool) return bVal;
        if (type == Type::Number) return nVal != 0.0;
        return def;
    }

    double asNumber(double def = 0.0) const {
        if (type == Type::Number && std::isfinite(nVal)) return nVal;
        if (type == Type::Bool) return bVal ? 1.0 : 0.0;
        return def;
    }

    float asFloat(float def = 0.0f) const {
        return static_cast<float>(asNumber(static_cast<double>(def)));
    }

    int asInt(int def = 0) const {
        if (type == Type::Number && std::isfinite(nVal)) return static_cast<int>(std::llround(nVal));
        if (type == Type::Bool) return bVal ? 1 : 0;
        return def;
    }

    int64_t asInt64(int64_t def = 0) const {
        if (type == Type::Number && std::isfinite(nVal)) return static_cast<int64_t>(std::llround(nVal));
        if (type == Type::Bool) return bVal ? 1 : 0;
        return def;
    }

    uint32_t asUInt32(uint32_t def = 0) const {
        if (type == Type::Number && std::isfinite(nVal) && nVal >= 0.0) {
            return static_cast<uint32_t>(std::llround(nVal));
        }
        return def;
    }

    std::string asString(const std::string& def = "") const {
        if (type == Type::String) return sVal;
        return def;
    }

    const Array& asArray() const {
        static const Array kEmpty;
        return (type == Type::Array) ? aVal : kEmpty;
    }

    const Object& asObject() const {
        static const Object kEmpty;
        return (type == Type::Object) ? oVal : kEmpty;
    }

    size_t size() const {
        if (type == Type::Array) return aVal.size();
        if (type == Type::Object) return oVal.size();
        if (type == Type::String) return sVal.size();
        return 0;
    }

    bool empty() const { return size() == 0; }

    bool has(const std::string& key) const {
        return type == Type::Object && oVal.find(key) != oVal.end();
    }

    const JsonValue* find(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = oVal.find(key);
        return (it != oVal.end()) ? &it->second : nullptr;
    }

    JsonValue* find(const std::string& key) {
        if (type != Type::Object) return nullptr;
        auto it = oVal.find(key);
        return (it != oVal.end()) ? &it->second : nullptr;
    }

    const JsonValue& operator[](const std::string& key) const {
        static const JsonValue kNull;
        const JsonValue* p = find(key);
        return p ? *p : kNull;
    }

    JsonValue& operator[](const std::string& key) {
        if (type != Type::Object) {
            type = Type::Object;
            oVal.clear();
        }
        return oVal[key];
    }

    const JsonValue& operator[](size_t idx) const {
        static const JsonValue kNull;
        return (type == Type::Array && idx < aVal.size()) ? aVal[idx] : kNull;
    }

    void push_back(JsonValue v) {
        if (type != Type::Array) {
            type = Type::Array;
            aVal.clear();
        }
        aVal.push_back(std::move(v));
    }
};

namespace json_detail {

inline void appendUtf8(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

class Parser {
public:
    static constexpr int kMaxDepth = 128;

    explicit Parser(std::string_view src) : src_(src) {
        // Skip UTF-8 BOM if present
        if (src_.size() >= 3 &&
            static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    bool parse(JsonValue& out, std::string* errOut) {
        skipWs();
        if (!parseValue(out, 0)) {
            if (errOut) *errOut = err_;
            return false;
        }
        skipWs();
        if (pos_ != src_.size()) {
            setErr("unexpected trailing characters");
            if (errOut) *errOut = err_;
            return false;
        }
        return true;
    }

private:
    std::string_view src_;
    size_t           pos_ = 0;
    std::string      err_;

    void setErr(const char* msg) {
        if (err_.empty()) {
            err_ = std::string(msg) + " at offset " + std::to_string(pos_);
        }
    }

    bool eof() const { return pos_ >= src_.size(); }
    char peek() const { return eof() ? '\0' : src_[pos_]; }
    char next() { return eof() ? '\0' : src_[pos_++]; }

    void skipWs() {
        while (!eof()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > kMaxDepth) {
            setErr("maximum nesting depth exceeded");
            return false;
        }
        skipWs();
        if (eof()) {
            setErr("unexpected end of input");
            return false;
        }
        const char c = peek();
        switch (c) {
        case 'n': return parseLiteral("null", JsonValue(nullptr), out);
        case 't': return parseLiteral("true", JsonValue(true), out);
        case 'f': return parseLiteral("false", JsonValue(false), out);
        case '"': {
            std::string s;
            if (!parseString(s)) return false;
            out = JsonValue(std::move(s));
            return true;
        }
        case '[': return parseArray(out, depth + 1);
        case '{': return parseObject(out, depth + 1);
        default:
            if (c == '-' || (c >= '0' && c <= '9')) {
                return parseNumber(out);
            }
            setErr("unexpected token");
            return false;
        }
    }

    bool parseLiteral(const char* lit, JsonValue val, JsonValue& out) {
        const size_t n = std::strlen(lit);
        if (pos_ + n > src_.size() || src_.substr(pos_, n) != lit) {
            setErr("invalid literal");
            return false;
        }
        pos_ += n;
        out = std::move(val);
        return true;
    }

    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) {
            setErr("incomplete \\u escape");
            return false;
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = src_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v |= static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= static_cast<uint32_t>(c - 'A' + 10);
            else {
                setErr("invalid hex digit in \\u escape");
                return false;
            }
        }
        out = v;
        return true;
    }

    bool parseString(std::string& out) {
        if (next() != '"') {
            setErr("expected '\"'");
            return false;
        }
        out.clear();
        while (!eof()) {
            const char c = next();
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20u) {
                setErr("unescaped control character in string");
                return false;
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (eof()) {
                setErr("unterminated escape sequence");
                return false;
            }
            const char esc = next();
            switch (esc) {
            case '"':  out.push_back('"');  break;
            case '\\': out.push_back('\\'); break;
            case '/':  out.push_back('/');  break;
            case 'b':  out.push_back('\b'); break;
            case 'f':  out.push_back('\f'); break;
            case 'n':  out.push_back('\n'); break;
            case 'r':  out.push_back('\r'); break;
            case 't':  out.push_back('\t'); break;
            case 'u': {
                uint32_t cp = 0;
                if (!parseHex4(cp)) return false;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        uint32_t low = 0;
                        if (!parseHex4(low)) return false;
                        if (low >= 0xDC00u && low <= 0xDFFFu) {
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        } else {
                            setErr("invalid low surrogate");
                            return false;
                        }
                    } else {
                        setErr("unpaired high surrogate");
                        return false;
                    }
                }
                appendUtf8(out, cp);
                break;
            }
            default:
                setErr("invalid escape sequence");
                return false;
            }
        }
        setErr("unterminated string");
        return false;
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (peek() == '-') ++pos_;
        if (eof()) {
            setErr("incomplete number");
            return false;
        }
        if (peek() == '0') {
            ++pos_;
        } else if (peek() >= '1' && peek() <= '9') {
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos_;
        } else {
            setErr("invalid number");
            return false;
        }
        if (!eof() && peek() == '.') {
            ++pos_;
            if (eof() || peek() < '0' || peek() > '9') {
                setErr("invalid fractional part");
                return false;
            }
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos_;
        }
        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            ++pos_;
            if (!eof() && (peek() == '+' || peek() == '-')) ++pos_;
            if (eof() || peek() < '0' || peek() > '9') {
                setErr("invalid exponent");
                return false;
            }
            while (!eof() && peek() >= '0' && peek() <= '9') ++pos_;
        }
        const char* first = src_.data() + start;
        const char* last  = src_.data() + pos_;
        double val = 0.0;
        const auto res = std::from_chars(first, last, val);
        if (res.ec != std::errc{} || res.ptr != last || !std::isfinite(val)) {
            setErr("number out of range");
            return false;
        }
        out = JsonValue(val);
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
        next();  // '['
        out = JsonValue::array();
        skipWs();
        if (peek() == ']') {
            next();
            return true;
        }
        while (true) {
            JsonValue elem;
            if (!parseValue(elem, depth)) return false;
            out.aVal.push_back(std::move(elem));
            skipWs();
            if (peek() == ',') {
                next();
                skipWs();
                continue;
            }
            if (peek() == ']') {
                next();
                return true;
            }
            setErr("expected ',' or ']' in array");
            return false;
        }
    }

    bool parseObject(JsonValue& out, int depth) {
        next();  // '{'
        out = JsonValue::object();
        skipWs();
        if (peek() == '}') {
            next();
            return true;
        }
        while (true) {
            skipWs();
            if (peek() != '"') {
                setErr("expected string key in object");
                return false;
            }
            std::string key;
            if (!parseString(key)) return false;
            skipWs();
            if (next() != ':') {
                setErr("expected ':' after object key");
                return false;
            }
            JsonValue val;
            if (!parseValue(val, depth)) return false;
            out.oVal[std::move(key)] = std::move(val);
            skipWs();
            if (peek() == ',') {
                next();
                continue;
            }
            if (peek() == '}') {
                next();
                return true;
            }
            setErr("expected ',' or '}' in object");
            return false;
        }
    }
};

inline void dumpString(const std::string& s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b";  break;
        case '\f': out += "\\f";  break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:
            if (c < 0x20u) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned>(c));
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

inline void dumpValue(const JsonValue& v, int indent, int level, std::string& out) {
    auto addIndent = [&](int lvl) {
        if (indent > 0) out.append(static_cast<size_t>(indent * lvl), ' ');
    };

    switch (v.type) {
    case JsonValue::Type::Null:
        out += "null";
        break;
    case JsonValue::Type::Bool:
        out += v.bVal ? "true" : "false";
        break;
    case JsonValue::Type::Number: {
        if (!std::isfinite(v.nVal)) {
            out += "null";
            break;
        }
        double d = (v.nVal == 0.0) ? 0.0 : v.nVal;
        const double r = std::trunc(d);
        if (d == r && std::fabs(d) < 9007199254740992.0) {
            char buf[32];
            const auto res = std::to_chars(buf, buf + sizeof(buf), static_cast<int64_t>(r));
            out.append(buf, static_cast<size_t>(res.ptr - buf));
        } else {
            char buf[64];
            const auto res = std::to_chars(buf, buf + sizeof(buf), d);
            out.append(buf, static_cast<size_t>(res.ptr - buf));
        }
        break;
    }
    case JsonValue::Type::String:
        dumpString(v.sVal, out);
        break;
    case JsonValue::Type::Array: {
        if (v.aVal.empty()) {
            out += "[]";
            break;
        }
        out.push_back('[');
        if (indent >= 0) out.push_back('\n');
        for (size_t i = 0; i < v.aVal.size(); ++i) {
            if (indent >= 0) addIndent(level + 1);
            dumpValue(v.aVal[i], indent, level + 1, out);
            if (i + 1 < v.aVal.size()) out.push_back(',');
            if (indent >= 0) out.push_back('\n');
        }
        if (indent >= 0) addIndent(level);
        out.push_back(']');
        break;
    }
    case JsonValue::Type::Object: {
        if (v.oVal.empty()) {
            out += "{}";
            break;
        }
        out.push_back('{');
        if (indent >= 0) out.push_back('\n');
        size_t i = 0;
        for (const auto& kv : v.oVal) {
            if (indent >= 0) addIndent(level + 1);
            dumpString(kv.first, out);
            out += (indent >= 0) ? ": " : ":";
            dumpValue(kv.second, indent, level + 1, out);
            if (++i < v.oVal.size()) out.push_back(',');
            if (indent >= 0) out.push_back('\n');
        }
        if (indent >= 0) addIndent(level);
        out.push_back('}');
        break;
    }
    }
}

inline std::filesystem::path utf8Path(const std::string& p) {
#ifdef OSTIM_PENGVIN
    std::string norm = p;
    for (char& c : norm) if (c == '\\') c = '/';
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(norm.data()), norm.size()));
#else
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(p.data()), p.size()));
#endif
}

}  // namespace json_detail

inline bool parseJson(const std::string& text, JsonValue& out, std::string* errOut = nullptr) {
    json_detail::Parser parser(text);
    return parser.parse(out, errOut);
}

inline std::string dumpJson(const JsonValue& v, int indent = 2) {
    std::string out;
    out.reserve(256);
    json_detail::dumpValue(v, indent, 0, out);
    return out;
}

inline bool loadJsonFile(const std::string& path, JsonValue& out, std::string* errOut = nullptr) {
    std::ifstream f(json_detail::utf8Path(path), std::ios::binary);
    if (!f.is_open()) {
        if (errOut) *errOut = "failed to open file: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    if (!f.good() && !f.eof()) {
        if (errOut) *errOut = "failed to read file: " + path;
        return false;
    }
    return parseJson(ss.str(), out, errOut);
}

inline bool saveJsonFile(const std::string& path, const JsonValue& v, int indent = 2) {
    const auto fp = json_detail::utf8Path(path);
    std::error_code ec;
    if (fp.has_parent_path()) {
        std::filesystem::create_directories(fp.parent_path(), ec);
    }
    std::ofstream f(fp, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) return false;
    const std::string text = dumpJson(v, indent);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (indent >= 0) f.put('\n');
    f.flush();
    return f.good();
}

}  // namespace ostim
