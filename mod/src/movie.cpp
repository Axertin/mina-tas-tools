#include "movie.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#endif
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "MinaModEnums.h"
#include "text.hpp"

namespace tas
{
namespace
{

struct NamedBit
{
    const char *name;
    int bit;
};

// The game's name for each button, from its YC_INPUT_* macros.
#define TAS_BTN(n) {#n, YC_INPUT_##n}

const NamedBit kButtons[] = {
    TAS_BTN(DPAD_UP),      TAS_BTN(DPAD_DOWN), TAS_BTN(DPAD_LEFT),   TAS_BTN(DPAD_RIGHT),  TAS_BTN(BPAD_UP),      TAS_BTN(BPAD_DOWN),   TAS_BTN(BPAD_LEFT),
    TAS_BTN(BPAD_RIGHT),   TAS_BTN(L1),        TAS_BTN(L2),          TAS_BTN(L3),          TAS_BTN(R1),           TAS_BTN(R2),          TAS_BTN(R3),
    TAS_BTN(START),        TAS_BTN(SELECT),    TAS_BTN(LSTICK),      TAS_BTN(RSTICK),      TAS_BTN(LSTICK_UP),    TAS_BTN(LSTICK_DOWN), TAS_BTN(LSTICK_LEFT),
    TAS_BTN(LSTICK_RIGHT), TAS_BTN(RSTICK_UP), TAS_BTN(RSTICK_DOWN), TAS_BTN(RSTICK_LEFT), TAS_BTN(RSTICK_RIGHT),
};

#undef TAS_BTN

// One-letter forms for the dpad and face buttons, in the Xbox layout the game's prompts use.
const NamedBit kAliases[] = {
    {"U", YC_INPUT_DPAD_UP},   {"D", YC_INPUT_DPAD_DOWN},  {"L", YC_INPUT_DPAD_LEFT}, {"R", YC_INPUT_DPAD_RIGHT},
    {"A", YC_INPUT_BPAD_DOWN}, {"B", YC_INPUT_BPAD_RIGHT}, {"X", YC_INPUT_BPAD_LEFT}, {"Y", YC_INPUT_BPAD_UP},
};

struct CmdName
{
    const char *name;
    Cmd cmd;
};

// `assert` is listed once for each of its kinds, so cmd_name finds all three.
const CmdName kCommands[] = {
    {"loadsave", Cmd::LoadSave},       {"writesave", Cmd::WriteSave}, {"gotostate", Cmd::GotoState}, {"wait", Cmd::Wait}, {"waitroom", Cmd::WaitRoom},
    {"waitcontrol", Cmd::WaitControl}, {"seed", Cmd::Seed},           {"***", Cmd::Breakpoint},      {"stop", Cmd::Stop}, {"waitstate", Cmd::WaitState},
    {"assert", Cmd::AssertRoom},       {"assert", Cmd::AssertPos},    {"assert", Cmd::AssertHash},
};

struct StateName
{
    std::int32_t state;
    const char *name;
};

const StateName kStates[] = {
    {250, "ready"}, {251, "spin ready"},    {252, "charging"}, {253, "roll"},  {254, "smack"},
    {255, "swing"}, {256, "charged swing"}, {257, "spin"},     {258, "swing"},
};

// Per-axis tolerance of `assert pos` when the line gives none.
constexpr float kPosTolerance = 0.001f;
constexpr std::size_t kMaxSteps = 1000000;

// The pieces between separators, each trimmed.
std::vector<std::string> split(const std::string &s, char sep)
{
    std::vector<std::string> out;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= s.size(); ++i)
    {
        if (i == s.size() || s[i] == sep)
        {
            out.push_back(trim(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    return out;
}

// Decimal, or hex after 0x.
bool parse_u32(const std::string &s, std::uint32_t &out)
{
    if (s.empty())
        return false;
    char *end = nullptr;
    const int base = (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10;
    const unsigned long long v = std::strtoull(s.c_str(), &end, base);
    if (*end != '\0' || v > 0xFFFFFFFFull)
        return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}

bool parse_i16(const std::string &s, std::int16_t &out)
{
    if (s.empty())
        return false;
    char *end = nullptr;
    const long v = std::strtol(s.c_str(), &end, 10);
    if (*end != '\0' || v < -32768 || v > 32767)
        return false;
    out = static_cast<std::int16_t>(v);
    return true;
}

bool parse_float(const std::string &s, float &out)
{
    if (s.empty())
        return false;
    char *end = nullptr;
    out = std::strtof(s.c_str(), &end);
    return *end == '\0';
}

// The words from `first` on, joined by single spaces.
std::string join_from(const std::vector<std::string> &words, std::size_t first)
{
    std::string out;
    for (std::size_t i = first; i < words.size(); ++i)
        out += (out.empty() ? "" : " ") + words[i];
    return out;
}

} // namespace

int button_bit(const std::string &token)
{
    const std::string t = upper(trim(token));
    for (const NamedBit &a : kAliases)
        if (t == a.name)
            return a.bit;
    for (const NamedBit &b : kButtons)
        if (t == b.name)
            return b.bit;
    return -1;
}

void button_names(std::uint64_t buttons, char *out, std::size_t n)
{
    if (n == 0)
        return;
    std::size_t len = 0;
    out[0] = '\0';
    const auto add = [&](const char *name)
    {
        const std::size_t want = strlen(name) + (len > 0 ? 1 : 0);
        if (len + want + 1 > n)
            return;
        if (len > 0)
            out[len++] = ' ';
        memcpy(out + len, name, strlen(name));
        len += strlen(name);
        out[len] = '\0';
    };
    // Buttons with a one-letter form use it. The rest use their full names.
    std::uint64_t seen = 0;
    for (const NamedBit &b : kAliases)
        if ((buttons & (1ull << b.bit)) != 0)
        {
            add(b.name);
            seen |= 1ull << b.bit;
        }
    for (const NamedBit &b : kButtons)
        if ((buttons & (1ull << b.bit)) != 0 && (seen & (1ull << b.bit)) == 0)
            add(b.name);
}

const char *state_name(std::int32_t state)
{
    for (const StateName &n : kStates)
        if (n.state == state)
            return n.name;
    return "";
}

std::int32_t state_number(const std::string &text)
{
    std::uint32_t n = 0;
    if (parse_u32(text, n))
        return (n <= 0x7FFFFFFFu) ? static_cast<std::int32_t>(n) : -1;
    std::int32_t found = -1;
    for (const StateName &s : kStates)
        if (upper(text) == upper(s.name))
            found = (found == -1) ? s.state : -2;
    return found;
}

const char *cmd_name(Cmd cmd)
{
    for (const CmdName &c : kCommands)
        if (c.cmd == cmd)
            return c.name;
    return "";
}

bool same_step(const Step &a, const Step &b)
{
    return a.cmd == b.cmd && a.frames == b.frames && a.buttons == b.buttons && a.lx == b.lx && a.ly == b.ly && a.rx == b.rx && a.ry == b.ry && a.arg == b.arg &&
           a.text == b.text && a.x == b.x && a.y == b.y && a.tolerance == b.tolerance && a.hash == b.hash;
}

std::size_t first_difference(const Movie &a, const Movie &b)
{
    if (a.seed != b.seed || a.revision != b.revision || a.tick_rate != b.tick_rate)
        return 0;
    std::size_t i = 0;
    while (i < a.steps.size() && i < b.steps.size() && same_step(a.steps[i], b.steps[i]))
        ++i;
    return i;
}

std::string step_text(const Step &s)
{
    char buf[96];
    switch (s.cmd)
    {
    case Cmd::Input:
        button_names(s.buttons, buf, sizeof(buf));
        for (char *c = buf; *c != '\0'; ++c)
            if (*c == ' ')
                *c = ',';
        return std::to_string(s.frames) + ((buf[0] != '\0') ? "," + std::string(buf) : std::string()) +
               ((s.lx != 0 || s.ly != 0) ? ",S:" + std::to_string(s.lx) + ":" + std::to_string(s.ly) : std::string()) +
               ((s.rx != 0 || s.ry != 0) ? ",S2:" + std::to_string(s.rx) + ":" + std::to_string(s.ry) : std::string());
    case Cmd::Wait:
        return "wait " + std::to_string(s.frames);
    case Cmd::Seed:
        return "seed " + std::to_string(s.arg);
    case Cmd::WaitState:
        return "waitstate " + s.text;
    case Cmd::AssertRoom:
        return "assert room " + std::to_string(s.arg);
    case Cmd::AssertPos:
        return fmt("assert pos %.4f %.4f %g", static_cast<double>(s.x), static_cast<double>(s.y), static_cast<double>(s.tolerance));
    case Cmd::AssertHash:
        return fmt("assert hash %016llX", static_cast<unsigned long long>(s.hash));
    case Cmd::LoadSave:
    case Cmd::WriteSave:
    case Cmd::GotoState:
        return std::string(cmd_name(s.cmd)) + " " + std::filesystem::path(s.text).filename().string();
    default:
        return cmd_name(s.cmd);
    }
}

std::string path_key(const std::string &path, bool fold_case)
{
    std::filesystem::path p(path);
    std::error_code ec;
    if (p.has_root_directory())
        if (const std::filesystem::path abs = std::filesystem::absolute(p, ec); !ec)
            p = abs;
    std::string key = p.lexically_normal().generic_string();
    // ponytail: ASCII only, so two spellings of a name that differ in the case of an accented
    // letter are two files here. Fold through the Unicode tables if that ever comes up.
    if (fold_case)
        for (char &c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char>(c - 'A' + 'a');
    return key;
}

bool same_path(const std::string &a, const std::string &b)
{
    return path_key(a) == path_key(b);
}

int Movie::find_file(const std::string &path, bool fold_case) const
{
    const std::string want = path_key(path, fold_case);
    std::vector<std::string> keys;
    for (const std::string &f : files)
        keys.push_back(path_key(f, fold_case));
    for (std::size_t i = 0; i < keys.size(); ++i)
        if (keys[i] == want)
            return static_cast<int>(i);
    for (std::size_t i = 0; i < keys.size(); ++i)
    {
        const std::string &f = keys[i];
        if (f.size() > want.size() && f.compare(f.size() - want.size(), want.size(), want) == 0 && f[f.size() - want.size() - 1] == '/')
            return static_cast<int>(i);
    }
    return -1;
}

std::size_t Movie::step_at(int file_index, std::uint32_t line) const
{
    for (std::size_t i = 0; i < steps.size(); ++i)
        if (steps[i].file == file_index && steps[i].line >= line)
            return i;
    return steps.size();
}

std::size_t Movie::label(const std::string &name) const
{
    for (const Label &l : labels)
        if (l.name == name)
            return l.step;
    return kNoStep;
}

std::uint64_t Movie::total_ticks() const
{
    std::uint64_t n = 0;
    for (const Step &s : steps)
        if (s.cmd == Cmd::Input || s.cmd == Cmd::Wait)
            n += s.frames;
    return n;
}

// 0 means the file cannot be read, so a file time of 0 is returned as 1.
#ifdef _WIN32
// msvcrt's stat gives whole seconds. The Windows call gives 100 ns.
std::uint64_t file_stamp(const std::string &path)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &d))
        return 0;
    const std::uint64_t t = (static_cast<std::uint64_t>(d.ftLastWriteTime.dwHighDateTime) << 32) | d.ftLastWriteTime.dwLowDateTime;
    return t == 0 ? 1 : t;
}
#else
std::uint64_t file_stamp(const std::string &path)
{
    struct stat st{};
    if (stat(path.c_str(), &st) != 0)
        return 0;
    const std::uint64_t t = static_cast<std::uint64_t>(st.st_mtim.tv_sec) * 1000000000ull + static_cast<std::uint64_t>(st.st_mtim.tv_nsec);
    return t == 0 ? 1 : t;
}
#endif

namespace
{

bool read_from_disk(const std::string &path, std::string &out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

// A file to read as the given text instead of from disk.
struct Swap
{
    const std::string &path;
    const std::string &text;
};

bool read_file_or_swap(const std::string &path, const Swap &swap, std::string &out)
{
    if (!swap.path.empty() && same_path(path, swap.path))
    {
        out = swap.text;
        return true;
    }
    return read_from_disk(path, out);
}

// A path from a movie line: relative to the file the line is in unless absolute.
// Normalised, so "./" and ".." spellings of one path give one string.
std::string resolve_against(const std::string &base_file, const std::string &path)
{
    return (std::filesystem::path(base_file).parent_path() / path).lexically_normal().generic_string();
}

void err(Movie &m, const std::string &file, std::uint32_t line, const std::string &what)
{
    m.errors.push_back(file + ":" + std::to_string(line) + ": " + what);
}

// Fills an assert step from its words. False with `why` set if they do not make one.
bool parse_assert(const std::vector<std::string> &w, Step &s, std::string &why)
{
    const std::string kind = (w.size() > 1) ? upper(w[1]) : std::string();
    if (kind == "ROOM")
    {
        s.cmd = Cmd::AssertRoom;
        if (w.size() == 3 && parse_u32(w[2], s.arg))
            return true;
        why = "assert room wants a room number";
    }
    else if (kind == "POS")
    {
        s.cmd = Cmd::AssertPos;
        s.tolerance = kPosTolerance;
        if ((w.size() == 4 || w.size() == 5) && parse_float(w[2], s.x) && parse_float(w[3], s.y) &&
            (w.size() == 4 || (parse_float(w[4], s.tolerance) && s.tolerance >= 0.0f)))
            return true;
        why = "assert pos wants <x> <y> and an optional tolerance";
    }
    else if (kind == "HASH")
    {
        s.cmd = Cmd::AssertHash;
        bool hex = w.size() == 3 && w[2].size() == 16;
        for (std::size_t i = 0; hex && i < 16; ++i)
            hex = std::isxdigit(static_cast<unsigned char>(w[2][i])) != 0;
        if (hex)
        {
            s.hash = std::strtoull(w[2].c_str(), nullptr, 16);
            return true;
        }
        why = "assert hash wants the sixteen hex digits a stop prints";
    }
    else
        why = "assert wants room, pos or hash";
    return false;
}

// A `Key: value` line of the root file.
void parse_header(Movie &m, const std::string &name, std::uint32_t lineno, const std::string &key, const std::string &val)
{
    if (key == "SEED")
    {
        if (!parse_u32(val, m.seed))
            err(m, name, lineno, "Seed wants a number, got '" + val + "'");
    }
    else if (key == "TICKRATE")
    {
        if (!parse_u32(val, m.tick_rate) || (m.tick_rate != 60 && m.tick_rate != 120))
            err(m, name, lineno, "TickRate wants 60 or 120, got '" + val + "'");
    }
    else if (key == "REVISION")
    {
        if (!parse_u32(val, m.revision))
            err(m, name, lineno, "Revision wants a number, got '" + val + "'");
    }
    else
        err(m, name, lineno, "unknown header '" + key + "'");
}

// The command named by a line's first word (already upper case), or null.
const CmdName *find_command(const std::string &head)
{
    for (const CmdName &c : kCommands)
        if (head == upper(c.name))
            return &c;
    return nullptr;
}

// A label's name: letters, digits, `_` and `-`, starting with a letter or `_`. A header's
// name is not a label's, so `Seed:` stays a header with no value.
bool is_label_name(const std::string &s)
{
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_'))
        return false;
    for (const char ch : s)
        if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '_' && ch != '-')
            return false;
    const std::string up = upper(s);
    return up != "SEED" && up != "TICKRATE" && up != "REVISION";
}

// A word (already upper case) that starts a command or a block.
bool is_reserved(const std::string &head)
{
    return find_command(head) || head == "REPEAT" || head == "END" || head == "READ";
}

// Fills a command step from the words of its line. A bad line is reported and still makes
// a step.
void parse_arguments(Movie &m, const std::string &name, const std::vector<std::string> &words, Step &s)
{
    const bool has_arg = words.size() > 1;
    const auto need = [&](bool ok, const char *what)
    {
        if (!ok)
            err(m, name, s.line, what);
    };
    switch (s.cmd)
    {
    case Cmd::Wait:
        need(has_arg && parse_u32(words[1], s.frames), "wait needs a tick count");
        break;
    case Cmd::Seed:
        need(has_arg && parse_u32(words[1], s.arg), "seed needs a value");
        break;
    case Cmd::WaitState:
    {
        s.text = join_from(words, 1);
        const std::int32_t state = state_number(s.text);
        if (state == -2)
            err(m, name, s.line, "'" + s.text + "' names more than one state, write its number");
        else if (state < 0)
            err(m, name, s.line, "waitstate needs a state name or number");
        else
            s.arg = static_cast<std::uint32_t>(state);
        break;
    }
    case Cmd::AssertRoom:
    {
        std::string why;
        if (!parse_assert(words, s, why))
            err(m, name, s.line, why);
        break;
    }
    case Cmd::GotoState:
        need(has_arg, "gotostate needs a gamestate name");
        if (has_arg)
            s.text = words[1];
        break;
    case Cmd::WriteSave:
        need(has_arg, "writesave needs a path");
        if (has_arg)
            s.text = resolve_against(name, words[1]);
        break;
    case Cmd::LoadSave:
        need(has_arg, "loadsave needs 'new' or a path to a .ycsave");
        if (has_arg)
            s.text = (upper(words[1]) == "NEW") ? "new" : resolve_against(name, words[1]);
        break;
    default:
        break;
    }
}

// Fills an input step from `<ticks>,<button or stick>,...`. Reports and returns false when
// the line does not begin with a tick count.
bool parse_input(Movie &m, const std::string &name, const std::string &line, Step &s)
{
    const std::vector<std::string> parts = split(line, ',');
    if (!parse_u32(parts[0], s.frames))
    {
        err(m, name, s.line, "'" + parts[0] + "' is neither a command nor a frame count");
        return false;
    }
    if (s.frames == 0)
        err(m, name, s.line, "a zero-length input line does nothing");

    for (std::size_t i = 1; i < parts.size(); ++i)
    {
        const std::string &tok = parts[i];
        if (tok.empty())
            continue;
        const std::string up = upper(tok);
        const bool right = up.rfind("S2:", 0) == 0;
        if (right || up.rfind("S:", 0) == 0)
        {
            const std::vector<std::string> ax = split(tok.substr(right ? 3 : 2), ':');
            std::int16_t x = 0, y = 0;
            if (ax.size() != 2 || !parse_i16(ax[0], x) || !parse_i16(ax[1], y))
            {
                err(m, name, s.line, "stick wants two values in -32768..32767, got '" + tok + "'");
                continue;
            }
            (right ? s.rx : s.lx) = x;
            (right ? s.ry : s.ly) = y;
            continue;
        }
        const int bit = button_bit(tok);
        if (bit < 0)
        {
            err(m, name, s.line, "unknown button '" + tok + "'");
            continue;
        }
        s.buttons |= (1ull << bit);
    }
    return true;
}

void parse_into(Movie &m, const std::string &text, const std::string &name, std::vector<std::string> &stack, bool is_root, const Swap &swap);

// `read <path>`: parses another file in at this point.
void parse_read(Movie &m, const std::string &name, std::uint32_t lineno, const std::vector<std::string> &words, std::vector<std::string> &stack,
                const Swap &swap)
{
    if (words.size() < 2)
    {
        err(m, name, lineno, "read needs a path");
        return;
    }
    const std::string target = resolve_against(name, words[1]);
    for (const std::string &open : stack)
        if (same_path(open, target))
        {
            err(m, name, lineno, "read '" + target + "' is already open, that is a cycle");
            return;
        }
    // A symlinked directory gives one file a new spelling at every level, which the cycle
    // check cannot see. So depth is bounded too.
    if (stack.size() >= 16)
    {
        err(m, name, lineno, "include nesting deeper than 16");
        return;
    }
    std::string sub;
    if (!read_file_or_swap(target, swap, sub))
    {
        err(m, name, lineno, "cannot read '" + target + "'");
        return;
    }
    parse_into(m, sub, target, stack, false, swap);
}

// An open repeat block: where its steps begin and how many times they run.
struct Repeat
{
    std::size_t first;
    std::uint32_t count;
    std::uint32_t line;
};

// `end`: appends count - 1 more copies of the block's steps.
void close_repeat(Movie &m, const std::string &name, const Repeat &r)
{
    const std::size_t body = m.steps.size() - r.first;
    if (m.steps.size() + body * (r.count - 1) > kMaxSteps)
    {
        err(m, name, r.line, "repeat expands past " + std::to_string(kMaxSteps) + " steps");
        return;
    }
    m.steps.reserve(m.steps.size() + body * (r.count - 1));
    for (std::uint32_t n = 1; n < r.count; ++n)
        for (std::size_t i = 0; i < body; ++i)
            m.steps.push_back(m.steps[r.first + i]);
}

// Parses one file's text onto the end of the movie. `stack` holds the open files, to catch
// a file reading itself.
void parse_into(Movie &m, const std::string &text, const std::string &name, std::vector<std::string> &stack, bool is_root, const Swap &swap)
{
    const std::uint16_t file_idx = static_cast<std::uint16_t>(m.files.size());
    m.files.push_back(name);
    stack.push_back(name);
    std::vector<Repeat> repeats;

    std::uint32_t lineno = 0;
    for (const std::string &raw : split(text, '\n'))
    {
        ++lineno;
        // A hash starts a comment.
        const std::string line = trim(raw.substr(0, raw.find('#')));
        if (line.empty())
            continue;

        if (line.back() == ':' && is_label_name(line.substr(0, line.size() - 1)))
        {
            const std::string label = line.substr(0, line.size() - 1);
            if (is_reserved(upper(label)))
                err(m, name, lineno, "'" + label + "' is a command, so it cannot be a label");
            else if (m.label(label) != kNoStep)
                err(m, name, lineno, "label '" + label + "' is already defined");
            else
                m.labels.push_back(Label{label, m.steps.size(), lineno, file_idx});
            continue;
        }

        // A header line is `Key: value` with a one-word key. A colon further in belongs to a
        // command's argument, such as a drive letter.
        const std::size_t colon = line.find(':');
        const std::string before = (colon == std::string::npos) ? std::string() : trim(line.substr(0, colon));
        if (!before.empty() && before.find_first_of(" \t,") == std::string::npos && !std::isdigit(static_cast<unsigned char>(before[0])))
        {
            // Headers apply to the whole run, so only the root file may have them.
            if (is_root)
                parse_header(m, name, lineno, upper(before), trim(line.substr(colon + 1)));
            else
                err(m, name, lineno, "'" + upper(before) + "' header is only allowed in the root movie");
            continue;
        }

        std::vector<std::string> words = split(line, ' ');
        std::erase_if(words, [](const std::string &w) { return w.empty(); });
        const std::string head = upper(words[0]);

        if (head == "REPEAT")
        {
            std::uint32_t count = 0;
            if (words.size() < 2 || !parse_u32(words[1], count) || count == 0)
            {
                err(m, name, lineno, "repeat needs a count of at least 1");
                count = 1; // still opened, so its `end` is not reported too
            }
            repeats.push_back(Repeat{m.steps.size(), count, lineno});
            continue;
        }
        if (head == "END")
        {
            if (repeats.empty())
                err(m, name, lineno, "end without a repeat");
            else
            {
                close_repeat(m, name, repeats.back());
                repeats.pop_back();
            }
            continue;
        }
        if (head == "READ")
        {
            parse_read(m, name, lineno, words, stack, swap);
            continue;
        }

        Step s;
        s.line = lineno;
        s.file = file_idx;
        if (const CmdName *c = find_command(head))
        {
            s.cmd = c->cmd;
            parse_arguments(m, name, words, s);
            m.steps.push_back(s);
        }
        else if (parse_input(m, name, line, s))
            m.steps.push_back(s);
    }

    for (const Repeat &r : repeats)
        err(m, name, r.line, "repeat has no end");
    stack.pop_back();
}

} // namespace

Movie parse(const std::string &text, const std::string &name)
{
    Movie m;
    std::vector<std::string> stack;
    const std::string none;
    parse_into(m, text, name, stack, true, Swap{none, none});
    return m;
}

std::string read_file(const std::string &path)
{
    std::string out;
    (void)read_from_disk(path, out);
    return out;
}

Movie parse_file(const std::string &path, const std::string &swap_path, const std::string &swap_text)
{
    const Swap swap{swap_path, swap_text};
    Movie m;
    std::string text;
    errno = 0;
    if (!read_file_or_swap(path, swap, text))
    {
        m.files.push_back(path);
        m.errors.push_back(path + ": cannot open" + ((errno != 0) ? " (system error " + std::to_string(errno) + ")" : ""));
        return m;
    }
    // The root is spelled the way `read` spells a file, so a root that reads itself is caught.
    std::vector<std::string> stack;
    parse_into(m, text, std::filesystem::path(path).lexically_normal().generic_string(), stack, true, swap);
    return m;
}

} // namespace tas
