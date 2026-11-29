#pragma once

#include <string>

#include "log.hpp"

namespace tas
{

// printf into a std::string.
std::string fmt(const char *format, ...) TAS_PRINTF_FORMAT(1, 2);

// ASCII upper case.
std::string upper(std::string s);
// Without leading and trailing whitespace.
std::string trim(const std::string &s);

// A JSON string literal with its quotes. Bytes that are not well-formed UTF-8 become U+FFFD,
// so a strict decoder accepts the line.
std::string jstr(const std::string &s);

// `path` inside `dir` when it is relative. A path with a root or a drive is returned as given.
std::string under(const std::string &dir, const std::string &path);

} // namespace tas
