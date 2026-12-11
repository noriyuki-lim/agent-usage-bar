#pragma once

#include <charconv>
#include <cmath>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace json {

struct Value {
    using Array = std::vector<Value>;
    using Object = std::map<std::string, Value, std::less<>>;
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> data = nullptr;

    const Value& operator[](std::string_view key) const {
        if (const auto* object = std::get_if<Object>(&data)) {
            const auto item = object->find(key);
            if (item != object->end()) return item->second;
        }
        static const Value empty;
        return empty;
    }

    const Array& array() const {
        static const Array empty;
        const auto* result = std::get_if<Array>(&data);
        return result ? *result : empty;
    }

    std::string_view str() const {
        const auto* result = std::get_if<std::string>(&data);
        return result ? std::string_view(*result) : std::string_view{};
    }

    double num(double fallback = -1) const {
        const auto* result = std::get_if<double>(&data);
        return result ? *result : fallback;
    }
};

inline void append_utf8(std::string& output, unsigned code) {
    if (code < 0x80) {
        output += static_cast<char>(code);
        return;
    }
    const int count = code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
    const unsigned prefix = count == 2 ? 0xc0 : count == 3 ? 0xe0 : 0xf0;
    output += static_cast<char>(prefix | (code >> (6 * (count - 1))));
    for (int part = count - 2; part >= 0; --part)
        output += static_cast<char>(0x80 | ((code >> (6 * part)) & 63));
}

class Parser {
    std::string_view input_;

    [[noreturn]] static void invalid() { throw std::runtime_error("invalid JSON"); }

    void space() {
        while (!input_.empty() && std::string_view(" \t\r\n").find(input_.front()) != std::string_view::npos)
            input_.remove_prefix(1);
    }

    char peek() const { return input_.empty() ? '\0' : input_.front(); }

    bool take(char character) {
        if (input_.empty() || peek() != character) return false;
        input_.remove_prefix(1);
        return true;
    }

    void expect(char character) {
        if (!take(character)) invalid();
    }

    unsigned hex() {
        if (input_.size() < 4) invalid();
        unsigned code{};
        auto [end, error] = std::from_chars(input_.data(), input_.data() + 4, code, 16);
        if (error != std::errc{} || end != input_.data() + 4) invalid();
        input_.remove_prefix(4);
        return code;
    }

    std::string string() {
        expect('"');
        std::string result;
        while (!take('"')) {
            const auto character = static_cast<unsigned char>(peek());
            if (character < 32) invalid();
            input_.remove_prefix(1);
            if (character != '\\') {
                result += static_cast<char>(character);
                continue;
            }
            const auto escape = peek();
            if (!escape) invalid();
            input_.remove_prefix(1);
            switch (escape) {
                case '"': case '\\': case '/': result += escape; break;
                case 'b': result += '\b'; break;
                case 'f': result += '\f'; break;
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case 'u': {
                    auto code = hex();
                    if (code >= 0xd800 && code <= 0xdbff) {
                        expect('\\');
                        expect('u');
                        const auto second = hex();
                        if (second < 0xdc00 || second > 0xdfff) invalid();
                        code = 0x10000 + ((code - 0xd800) << 10) + second - 0xdc00;
                    } else if (code >= 0xdc00 && code <= 0xdfff) {
                        invalid();
                    }
                    append_utf8(result, code);
                    break;
                }
                default: invalid();
            }
        }
        return result;
    }

    static bool digit(char c) { return c >= '0' && c <= '9'; }

    void digits() {
        if (!digit(peek())) invalid();
        while (digit(peek())) input_.remove_prefix(1);
    }

    Value number() {
        const auto* start = input_.data();
        take('-');
        if (!take('0')) digits();
        if (take('.')) digits();
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            digits();
        }
        double result{};
        auto [end, error] = std::from_chars(start, input_.data(), result);
        if (error != std::errc{} || end != input_.data() || !std::isfinite(result)) invalid();
        return {result};
    }

    Value value(int depth) {
        if (depth > 48) invalid();
        space();
        if (peek() == '"') return {string()};
        if (take('{')) {
            Value::Object object;
            space();
            if (take('}')) return {std::move(object)};
            do {
                space();
                auto key = string();
                space();
                expect(':');
                object.insert_or_assign(std::move(key), value(depth + 1));
                space();
            } while (take(','));
            expect('}');
            return {std::move(object)};
        }
        if (take('[')) {
            Value::Array array;
            space();
            if (take(']')) return {std::move(array)};
            do {
                array.push_back(value(depth + 1));
                space();
            } while (take(','));
            expect(']');
            return {std::move(array)};
        }
        if (input_.starts_with("true")) { input_.remove_prefix(4); return {true}; }
        if (input_.starts_with("false")) { input_.remove_prefix(5); return {false}; }
        if (input_.starts_with("null")) { input_.remove_prefix(4); return {}; }
        if (peek() == '-' || digit(peek())) return number();
        invalid();
    }

public:
    explicit Parser(std::string_view input) : input_(input) {}

    Value parse() {
        auto result = value(0);
        space();
        if (!input_.empty()) invalid();
        return result;
    }
};

inline Value parse(std::string_view input) {
    if (input.starts_with("\xef\xbb\xbf")) input.remove_prefix(3);
    return Parser(input).parse();
}

inline std::string quote(std::string_view input) {
    std::string result = "\"";
    for (unsigned char c : input) {
        if (c == '"' || c == '\\') result += '\\';
        if (c < 32) {
            constexpr std::string_view hex = "0123456789abcdef";
            result += "\\u00";
            result += hex[c >> 4];
            result += hex[c & 15];
        } else {
            result += static_cast<char>(c);
        }
    }
    return result + '"';
}

}
