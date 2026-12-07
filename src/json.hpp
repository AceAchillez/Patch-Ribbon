#pragma once

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace patch_ribbon {

inline std::string toUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        out.data(), size, nullptr, nullptr);
    return out;
}

inline std::wstring toWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), size);
    return out;
}

struct Json {
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json>;
    using Value = std::variant<std::nullptr_t, bool, double, std::string, Array, Object>;

    Value data{nullptr};

    Json() = default;
    Json(std::nullptr_t) : data(nullptr) {}
    Json(bool v) : data(v) {}
    Json(int v) : data(static_cast<double>(v)) {}
    Json(unsigned v) : data(static_cast<double>(v)) {}
    Json(DWORD v) : data(static_cast<double>(v)) {}
    Json(float v) : data(static_cast<double>(v)) {}
    Json(double v) : data(v) {}
    Json(const char* v) : data(std::string(v ? v : "")) {}
    Json(std::string v) : data(std::move(v)) {}
    Json(std::wstring_view v) : data(toUtf8(v)) {}
    Json(const std::wstring& v) : data(toUtf8(v)) {}
    Json(Array v) : data(std::move(v)) {}
    Json(Object v) : data(std::move(v)) {}

    static Json array() { return Json(Array{}); }
    static Json object() { return Json(Object{}); }

    bool isNull() const { return std::holds_alternative<std::nullptr_t>(data); }
    bool isBool() const { return std::holds_alternative<bool>(data); }
    bool isNumber() const { return std::holds_alternative<double>(data); }
    bool isString() const { return std::holds_alternative<std::string>(data); }
    bool isArray() const { return std::holds_alternative<Array>(data); }
    bool isObject() const { return std::holds_alternative<Object>(data); }

    bool asBool(bool fallback = false) const { return isBool() ? std::get<bool>(data) : fallback; }
    double asDouble(double fallback = 0.0) const { return isNumber() ? std::get<double>(data) : fallback; }
    int asInt(int fallback = 0) const { return isNumber() ? static_cast<int>(std::llround(std::get<double>(data))) : fallback; }
    unsigned asUint(unsigned fallback = 0) const { return isNumber() ? static_cast<unsigned>(std::max(0.0, std::get<double>(data))) : fallback; }
    std::string asString(std::string fallback = {}) const { return isString() ? std::get<std::string>(data) : fallback; }
    std::wstring asWide(std::wstring fallback = {}) const { return isString() ? toWide(std::get<std::string>(data)) : fallback; }

    Array& arr() { return std::get<Array>(data); }
    const Array& arr() const { return std::get<Array>(data); }
    Object& obj() { return std::get<Object>(data); }
    const Object& obj() const { return std::get<Object>(data); }

    void push(Json v) {
        if (!isArray()) data = Array{};
        std::get<Array>(data).push_back(std::move(v));
    }

    Json& operator[](const std::string& key) {
        if (!isObject()) data = Object{};
        return std::get<Object>(data)[key];
    }

    const Json* find(const std::string& key) const {
        if (!isObject()) return nullptr;
        const auto& m = std::get<Object>(data);
        const auto it = m.find(key);
        return it == m.end() ? nullptr : &it->second;
    }

    std::string dump() const {
        std::string out;
        out.reserve(128);
        writeTo(out);
        return out;
    }

    static Json parse(std::string_view input) {
        std::size_t pos = 0;
        Json v = parseValue(input, pos, 0);
        skipWs(input, pos);
        return v;
    }

private:
    static void writeEscaped(std::string& out, std::string_view s) {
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
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
            }
        }
        out.push_back('"');
    }

    void writeTo(std::string& out) const {
        if (isNull()) { out += "null"; return; }
        if (isBool()) { out += std::get<bool>(data) ? "true" : "false"; return; }
        if (isNumber()) {
            const double d = std::get<double>(data);
            if (!std::isfinite(d)) { out += "0"; return; }
            char buf[64];
            if (d == std::trunc(d) && std::abs(d) < 1e15) {
                std::snprintf(buf, sizeof(buf), "%.0f", d);
            } else {
                std::snprintf(buf, sizeof(buf), "%.6g", d);
            }
            out += buf;
            return;
        }
        if (isString()) { writeEscaped(out, std::get<std::string>(data)); return; }
        if (isArray()) {
            out.push_back('[');
            const auto& a = std::get<Array>(data);
            for (std::size_t i = 0; i < a.size(); ++i) {
                if (i) out.push_back(',');
                a[i].writeTo(out);
            }
            out.push_back(']');
            return;
        }
        out.push_back('{');
        const auto& m = std::get<Object>(data);
        bool first = true;
        for (const auto& [k, v] : m) {
            if (!first) out.push_back(',');
            first = false;
            writeEscaped(out, k);
            out.push_back(':');
            v.writeTo(out);
        }
        out.push_back('}');
    }

    static void skipWs(std::string_view s, std::size_t& p) {
        while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
    }

    static std::string parseString(std::string_view s, std::size_t& p) {
        if (p >= s.size() || s[p] != '"') throw std::runtime_error("Expected string");
        ++p;
        std::string out;
        while (p < s.size()) {
            char c = s[p++];
            if (c == '"') return out;
            if (c == '\\') {
                if (p >= s.size()) throw std::runtime_error("Unterminated escape");
                char e = s[p++];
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
                    auto readHex4 = [&]() -> unsigned {
                        if (p + 4 > s.size()) throw std::runtime_error("Bad unicode escape");
                        unsigned v = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = s[p++];
                            v <<= 4;
                            if (h >= '0' && h <= '9') v |= static_cast<unsigned>(h - '0');
                            else if (h >= 'a' && h <= 'f') v |= static_cast<unsigned>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') v |= static_cast<unsigned>(h - 'A' + 10);
                            else throw std::runtime_error("Bad hex digit");
                        }
                        return v;
                    };
                    unsigned cp = readHex4();
                    // Join UTF-16 surrogate pairs
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (p + 2 <= s.size() && s[p] == '\\' && s[p + 1] == 'u') {
                            p += 2;
                            unsigned lo = readHex4();
                            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                            }
                        }
                    }
                    if (cp < 0x80) out.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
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
                default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        throw std::runtime_error("Unterminated string");
    }

    static Json parseValue(std::string_view s, std::size_t& p, int depth) {
        if (depth > 64) throw std::runtime_error("JSON nesting depth exceeded");
        skipWs(s, p);
        if (p >= s.size()) return Json(nullptr);
        char c = s[p];
        if (c == '"') return Json(parseString(s, p));
        if (c == '{') {
            ++p;
            Object obj;
            skipWs(s, p);
            if (p < s.size() && s[p] == '}') { ++p; return Json(std::move(obj)); }
            while (p < s.size()) {
                skipWs(s, p);
                std::string key = parseString(s, p);
                skipWs(s, p);
                if (p >= s.size() || s[p] != ':') throw std::runtime_error("Expected ':'");
                ++p;
                obj[std::move(key)] = parseValue(s, p, depth + 1);
                skipWs(s, p);
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == '}') { ++p; break; }
                throw std::runtime_error("Expected ',' or '}'");
            }
            return Json(std::move(obj));
        }
        if (c == '[') {
            ++p;
            Array arr;
            skipWs(s, p);
            if (p < s.size() && s[p] == ']') { ++p; return Json(std::move(arr)); }
            while (p < s.size()) {
                arr.push_back(parseValue(s, p, depth + 1));
                skipWs(s, p);
                if (p < s.size() && s[p] == ',') { ++p; continue; }
                if (p < s.size() && s[p] == ']') { ++p; break; }
                throw std::runtime_error("Expected ',' or ']'");
            }
            return Json(std::move(arr));
        }
        if (s.substr(p, 4) == "true") { p += 4; return Json(true); }
        if (s.substr(p, 5) == "false") { p += 5; return Json(false); }
        if (s.substr(p, 4) == "null") { p += 4; return Json(nullptr); }
        std::size_t start = p;
        while (p < s.size() && (std::string_view("-+0123456789.eE").find(s[p]) != std::string_view::npos)) ++p;
        if (p == start) throw std::runtime_error("Unexpected token in JSON");
        std::string num(s.substr(start, p - start));
        return Json(std::stod(num));
    }
};

}
