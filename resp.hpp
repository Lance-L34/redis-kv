#pragma once
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using Args = std::vector<std::string>;
using std::string;
constexpr size_t maxFrame = 2 * 1024 * 1024;

inline bool number(std::string_view s, long long& value)
{
    if (s.empty()) return false;
    auto r = std::from_chars(s.data(), s.data() + s.size(), value);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

struct BadFrame : std::runtime_error
{
    BadFrame() : std::runtime_error("invalid RESP frame") {}
};

inline bool readLength(std::string_view s, size_t& pos, char prefix, long long& n)
{
    if (pos >= s.size()) return false;
    if (s[pos] != prefix) throw BadFrame();
    auto end = s.find("\r\n", pos);
    if (end == s.npos)
    {
        if (s.size() - pos > 24) throw BadFrame();
        return false;
    }
    if (!number(s.substr(pos + 1, end - pos - 1), n) || n < 0) throw BadFrame();
    pos = end + 2;
    return true;
}

// Zero means the next TCP read may complete the command.
inline size_t parse(std::string_view s, Args& args)
{
    size_t pos = 0;
    long long count;
    if (!readLength(s, pos, '*', count)) return 0;
    if (count < 1 || count > 64) throw BadFrame();
    std::vector<std::string_view> parts;
    for (int i = 0; i < count; ++i)
    {
        long long len;
        if (!readLength(s, pos, '$', len)) return 0;
        if (len > 1024 * 1024 || pos + len + 2 > maxFrame) throw BadFrame();
        if (s.size() < pos + len + 2) return 0;
        parts.push_back(s.substr(pos, len));
        pos += len;
        if (s.substr(pos, 2) != "\r\n") throw BadFrame();
        pos += 2;
    }
    args.clear();
    for (auto part : parts) args.emplace_back(part);
    return pos;
}

inline string bulk(const string& value)
{
    return "$" + std::to_string(value.size()) + "\r\n" + value + "\r\n";
}

inline string encode(const Args& args)
{
    string data = "*" + std::to_string(args.size()) + "\r\n";
    for (const auto& arg : args) data += bulk(arg);
    return data;
}
