// tas-lint <movie>: parses a movie the way the mod does and reports what it found.

#include <cstdio>

#include "movie.hpp"

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::fputs("usage: tas-lint <movie.tas>\n", stderr);
        return 2;
    }
    const tas::Movie m = tas::parse_file(argv[1]);
    for (const std::string &e : m.errors)
        std::printf("%s\n", e.c_str());
    if (!m.ok())
        return 1;
    std::printf("%s: %llu steps, %llu ticks, %llu labels, %llu files\n", argv[1], static_cast<unsigned long long>(m.steps.size()),
                static_cast<unsigned long long>(m.total_ticks()), static_cast<unsigned long long>(m.labels.size()),
                static_cast<unsigned long long>(m.files.size()));
    return 0;
}
