#pragma once

#include <string>
#include <utility>
#include <vector>

// Settings from `mina-tas.cfg` beside the mod. The mod reads no environment variables:
// nothing can set one for a mod on Windows.
namespace tas::config
{

// Reads `<mod path>/mina-tas.cfg`. A missing file is not an error. Lines are `key = value`,
// `#` starts a comment, unknown keys are ignored.
void load(const std::string &mod_path);

// The directory the settings file is in. A relative `movie` is inside it.
const std::string &dir();

// Every setting in file order.
const std::vector<std::pair<std::string, std::string>> &entries();

// Null when the key is absent.
const char *get(const char *key);

// True when the key is present and its value is not empty, 0, no, off or false.
bool on(const char *key);

} // namespace tas::config
