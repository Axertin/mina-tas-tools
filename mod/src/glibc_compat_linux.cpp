// Keeps the .so loadable on glibc 2.35. Definitions are hidden, so they resolve only this
// module's references.
//
// Only symbols the mod pulls in are defined. check-glibc-max.sh fails the build if another
// appears.
#include <cerrno>
#include <cstdint>
#include <cstdlib> // abort

#include <sys/random.h> // getentropy (GLIBC_2.25)

#include "log.hpp"

extern "C"
{
    // C++23 on glibc 2.38 and later redirects strtoul and its siblings to __isoc23_* symbols
    // (GLIBC_2.38). These forward to the old symbols, named through asm to avoid the redirect.
    unsigned long real_strtoul(const char *, char **, int) __asm__("strtoul");

    __attribute__((visibility("hidden"))) unsigned long __isoc23_strtoul(const char *p, char **e, int b)
    {
        return real_strtoul(p, e, b);
    }

    unsigned long long real_strtoull(const char *, char **, int) __asm__("strtoull");

    __attribute__((visibility("hidden"))) unsigned long long __isoc23_strtoull(const char *p, char **e, int b)
    {
        return real_strtoull(p, e, b);
    }

    long real_strtol(const char *, char **, int) __asm__("strtol");

    __attribute__((visibility("hidden"))) long __isoc23_strtol(const char *p, char **e, int b)
    {
        return real_strtol(p, e, b);
    }

    long long real_strtoll(const char *, char **, int) __asm__("strtoll");

    __attribute__((visibility("hidden"))) long long __isoc23_strtoll(const char *p, char **e, int b)
    {
        return real_strtoll(p, e, b);
    }

    // arc4random is GLIBC_2.36, so getentropy (2.25) backs it. getentropy fails only on
    // kernels before 3.17. Abort then, so libstdc++ never gets bytes that are not random.
    __attribute__((visibility("hidden"))) std::uint32_t arc4random(void) noexcept
    {
        std::uint32_t v = 0;
        if (getentropy(&v, sizeof v) != 0)
        {
            tas::logf(tas::Level::Error, "arc4random: getentropy failed (errno=%d); aborting", errno);
            std::abort();
        }
        return v;
    }
}
