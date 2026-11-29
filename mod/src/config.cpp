#include "config.hpp"

#include <cstring>
#include <fstream>
#include <utility>
#include <vector>

#include "log.hpp"
#include "text.hpp"

namespace tas::config
{
namespace
{

std::vector<std::pair<std::string, std::string>> g_entries;
std::string g_dir;

} // namespace

void load(const std::string &mod_path)
{
    g_entries.clear();
    g_dir = mod_path;
    const std::string path = mod_path + "/mina-tas.cfg";
    std::ifstream f(path);
    if (!f)
        return;

    std::string s;
    bool first = true;
    while (std::getline(f, s))
    {
        // Notepad writes a byte order mark in front of the first key.
        if (std::exchange(first, false) && s.rfind("\xEF\xBB\xBF", 0) == 0)
            s.erase(0, 3);
        const std::size_t hash = s.find('#');
        if (hash != std::string::npos)
            s.erase(hash);
        const std::size_t eq = s.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = trim(s.substr(0, eq));
        std::string value = trim(s.substr(eq + 1));
        // Quotes around a value are dropped.
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
            value = value.substr(1, value.size() - 2);
        if (!key.empty())
            g_entries.emplace_back(key, std::move(value));
    }
    tas::logf(tas::Level::Info, "read %llu setting(s) from %s", static_cast<unsigned long long>(g_entries.size()), path.c_str());
}

const std::string &dir()
{
    return g_dir;
}

const std::vector<std::pair<std::string, std::string>> &entries()
{
    return g_entries;
}

const char *get(const char *key)
{
    for (const auto &e : g_entries)
        if (e.first == key)
            return e.second.c_str();
    return nullptr;
}

bool on(const char *key)
{
    const char *v = get(key);
    if (v == nullptr)
        return false;
    return !(v[0] == '\0' || std::strcmp(v, "0") == 0 || std::strcmp(v, "no") == 0 || std::strcmp(v, "off") == 0 || std::strcmp(v, "false") == 0);
}

} // namespace tas::config
