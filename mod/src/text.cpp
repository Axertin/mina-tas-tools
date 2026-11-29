#include "text.hpp"

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <filesystem>

namespace tas
{

std::string fmt(const char *format, ...)
{
    va_list ap, again;
    va_start(ap, format);
    va_copy(again, ap);
    const int n = vsnprintf(nullptr, 0, format, ap);
    va_end(ap);
    std::string out((n > 0) ? static_cast<std::size_t>(n) : 0, '\0');
    if (n > 0)
        vsnprintf(out.data(), out.size() + 1, format, again);
    va_end(again);
    return out;
}

std::string upper(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s)
{
    const std::size_t b = s.find_first_not_of(" \t\r\n");
    return (b == std::string::npos) ? std::string() : s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

namespace
{

// Length of the well-formed UTF-8 sequence at s[i], or 0 when there is none.
std::size_t utf8_length(const std::string &s, std::size_t i)
{
    const auto at = [&](std::size_t k) { return (k < s.size()) ? static_cast<unsigned char>(s[k]) : 0u; };
    const auto tail = [&](std::size_t k) { return (at(k) & 0xC0u) == 0x80u; };
    const unsigned b = at(i);
    if (b < 0x80u)
        return 1;
    if (b >= 0xC2u && b <= 0xDFu)
        return tail(i + 1) ? 2 : 0;
    if (b >= 0xE0u && b <= 0xEFu)
    {
        // No overlong forms and no surrogates.
        const unsigned lo = (b == 0xE0u) ? 0xA0u : 0x80u, hi = (b == 0xEDu) ? 0x9Fu : 0xBFu;
        return (at(i + 1) >= lo && at(i + 1) <= hi && tail(i + 2)) ? 3 : 0;
    }
    if (b >= 0xF0u && b <= 0xF4u)
    {
        const unsigned lo = (b == 0xF0u) ? 0x90u : 0x80u, hi = (b == 0xF4u) ? 0x8Fu : 0xBFu;
        return (at(i + 1) >= lo && at(i + 1) <= hi && tail(i + 2) && tail(i + 3)) ? 4 : 0;
    }
    return 0;
}

} // namespace

std::string jstr(const std::string &s)
{
    std::string out = "\"";
    for (std::size_t i = 0; i < s.size();)
    {
        const char ch = s[i];
        const std::size_t n = utf8_length(s, i);
        if (n == 0)
        {
            out += "\\ufffd";
            ++i;
        }
        else if (ch == '"' || ch == '\\')
        {
            out.push_back('\\');
            out.push_back(ch);
            ++i;
        }
        else if (static_cast<unsigned char>(ch) < 0x20)
        {
            out += fmt("\\u%04x", static_cast<unsigned>(ch));
            ++i;
        }
        else
        {
            out.append(s, i, n);
            i += n;
        }
    }
    out.push_back('"');
    return out;
}

std::string under(const std::string &dir, const std::string &path)
{
    const std::filesystem::path p(path);
    // On Windows a rooted path with no drive is not absolute, and it stays on the game's drive.
    if (p.has_root_directory() || p.has_root_name())
        return path;
    return (std::filesystem::path(dir) / p).generic_string();
}

} // namespace tas
