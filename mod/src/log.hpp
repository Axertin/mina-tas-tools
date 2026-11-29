#pragma once

#include <string>

struct MinaModAPI;

namespace tas
{

enum class Level
{
    Info,
    Warn,
    Error,
};

// Opens `<mod path>/mina-tas_<stamp>.log`, a new file each run.
void log_init(const std::string &mod_path);

#if defined(__clang__) || defined(__GNUC__)
#define TAS_PRINTF_FORMAT(fmt, va) __attribute__((format(printf, fmt, va)))
#else
#define TAS_PRINTF_FORMAT(fmt, va)
#endif

void logf(Level, const char *fmt, ...) TAS_PRINTF_FORMAT(2, 3);

// Writes to both the tool's log and the game's mod.log.
void plog_init(MinaModAPI *mm);
void plog(const char *fmt, ...) TAS_PRINTF_FORMAT(1, 2);

} // namespace tas
