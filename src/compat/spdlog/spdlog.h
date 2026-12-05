// Minimal stand-in for the spdlog calls the ported ST25R3916 driver makes.
//
// The driver uses fmt-style placeholders (`{}`, `{:02X}`), so this shim parses them instead of
// dropping the arguments: the NFC diagnostics are the only way to see what the chip is doing.
#pragma once

#include <cstdint>
#include <cstdio>
#include <sstream>
#include <string>
#include <type_traits>

namespace spdlog {
namespace detail {

template <typename T>
inline std::string render(const T& value, bool hex, int width)
{
    if constexpr (std::is_same_v<T, std::string>) {
        (void)hex;
        (void)width;
        return value;
    } else if constexpr (std::is_same_v<std::decay_t<T>, const char*> || std::is_same_v<std::decay_t<T>, char*>) {
        (void)hex;
        (void)width;
        return value ? std::string(value) : std::string();
    } else if constexpr (std::is_same_v<std::decay_t<T>, bool>) {
        (void)hex;
        (void)width;
        return value ? "true" : "false";
    } else if constexpr (std::is_integral_v<std::decay_t<T>>) {
        std::ostringstream out;
        if (hex) {
            out << std::hex << std::uppercase;
            if (width > 0) {
                out.width(width);
                out.fill('0');
            }
            out << static_cast<unsigned long long>(value);
        } else {
            out << value;
        }
        return out.str();
    } else {
        (void)hex;
        (void)width;
        std::ostringstream out;
        out << value;
        return out.str();
    }
}

inline void append(std::string& out) {}

template <typename T, typename... Rest>
void append(std::string& out, const T& value, Rest&&... rest);

inline std::string format(const char* fmt)
{
    return fmt ? std::string(fmt) : std::string();
}

template <typename T, typename... Rest>
std::string format(const char* fmt, const T& value, Rest&&... rest)
{
    if (!fmt) return {};
    std::string out;
    const char* cursor = fmt;
    (void)value;
    (void)sizeof...(rest);
    while (*cursor) {
        if (*cursor == '{') {
            const char* close = cursor + 1;
            while (*close && *close != '}') ++close;
            if (*close == '}') {
                bool hex = false;
                int width = 0;
                for (const char* p = cursor + 1; p < close; ++p) {
                    if (*p == 'X' || *p == 'x') hex = true;
                    if (*p >= '0' && *p <= '9') width = width * 10 + (*p - '0');
                }
                out += render(value, hex, width);
                std::string tail = format(close + 1, std::forward<Rest>(rest)...);
                out += tail;
                return out;
            }
        }
        out.push_back(*cursor++);
    }
    return out;
}

template <typename T, typename... Rest>
void append(std::string& out, const T& value, Rest&&... rest)
{
    out += format("{}", value);
    append(out, std::forward<Rest>(rest)...);
}

inline void emit(const char* level, const std::string& text)
{
    std::fprintf(stderr, "[nfc%s] %s\n", level, text.c_str());
}

}  // namespace detail

template <typename... Args>
inline void debug(const char* fmt, Args&&... args)
{
    detail::emit(" debug", detail::format(fmt, std::forward<Args>(args)...));
}

template <typename... Args>
inline void info(const char* fmt, Args&&... args)
{
    detail::emit("", detail::format(fmt, std::forward<Args>(args)...));
}

template <typename... Args>
inline void warn(const char* fmt, Args&&... args)
{
    detail::emit(" warn", detail::format(fmt, std::forward<Args>(args)...));
}

template <typename... Args>
inline void error(const char* fmt, Args&&... args)
{
    detail::emit(" error", detail::format(fmt, std::forward<Args>(args)...));
}

}  // namespace spdlog
