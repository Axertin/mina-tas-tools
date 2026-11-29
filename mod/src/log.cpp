#include "log.hpp"

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>

#include "MinaModAPI.h"

namespace
{

std::FILE *g_fp = nullptr;
std::mutex g_mu;
MinaModAPI *g_mm = nullptr;

void stamp(const char *fmt, char *out, std::size_t n)
{
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    std::strftime(out, n, fmt, &tm);
}

} // namespace

namespace tas
{

void log_init(const std::string &mod_path)
{
    char when[32];
    stamp("%Y-%m-%d_%H-%M-%S", when, sizeof(when));

    // An empty path would put the file at the filesystem root. A failed open leaves this log
    // silent.
    const std::string dir = mod_path.empty() ? "." : mod_path;
    g_fp = std::fopen((dir + "/mina-tas_" + when + ".log").c_str(), "w");
}

void logf(Level level, const char *fmt, ...)
{
    if (g_fp == nullptr)
        return;

    const char *tag = level == Level::Error ? "ERROR" : (level == Level::Warn ? "WARN" : "INFO");

    // Stamp before taking the lock.
    char when[16];
    stamp("%H:%M:%S", when, sizeof(when));

    char msg[1024];
    std::va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    const std::lock_guard<std::mutex> lock(g_mu);
    std::fprintf(g_fp, "[%s] [%s] %s\n", when, tag, msg);
    std::fflush(g_fp);
}

void plog_init(MinaModAPI *mm)
{
    g_mm = mm;
}

void plog(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    logf(Level::Info, "%s", buf);
    if (g_mm != nullptr && g_mm->Log != nullptr)
        g_mm->Log("[tas] %s\n", buf);
}

} // namespace tas
