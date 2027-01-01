// The three helpers that helper_link.h (from Stremio) expects. PadChat addition.
#pragma once
#include <cstdarg>
#include <cstdio>
#include <string>

inline std::string trim(const std::string &s)
{
    const std::size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
inline bool starts_with(const std::string &s, const std::string &prefix)
{
    return s.compare(0, prefix.size(), prefix) == 0;
}
extern "C" void plog(const char *fmt, ...);
#define dlog plog
