#pragma once

#include <cstdint>
#include <string>
#include <vector>

// A movie is a flat list of steps in timeline order. An input step holds its buttons for a
// number of ticks. A command step takes effect where it appears. Nothing here touches the
// mod ABI, so a host test drives the parser.

namespace tas
{

enum class Cmd : std::uint8_t
{
    Input, // not a command: hold `buttons` for `frames` ticks
    LoadSave,
    WriteSave,
    GotoState,
    Wait,
    WaitRoom,
    WaitControl,
    WaitState,
    AssertRoom,
    AssertPos,
    AssertHash,
    Seed,
    Breakpoint, // a `***` line
    Stop,
};

struct Step
{
    Cmd cmd = Cmd::Input;
    std::uint32_t frames = 0;  // Input: hold length. Wait: tick count.
    std::uint64_t buttons = 0; // YC_INPUT_* bit indices
    std::int16_t lx = 0, ly = 0, rx = 0, ry = 0;
    std::uint32_t arg = 0;    // Seed: seed. AssertRoom: room. WaitState: state.
    std::string text;         // LoadSave, WriteSave: path. GotoState: gamestate. WaitState: state as written.
    float x = 0.0f, y = 0.0f; // AssertPos: position
    float tolerance = 0.0f;   // AssertPos: distance allowed on each axis
    std::uint64_t hash = 0;   // AssertHash: world hash
    std::uint32_t line = 0;   // source line
    std::uint16_t file = 0;   // index into Movie::files
};

// What the controller hook writes for one tick.
struct Pad
{
    std::uint64_t buttons = 0;
    std::int16_t lx = 0, ly = 0, rx = 0, ry = 0;
};

// A `name:` line. It names the step that follows it.
struct Label
{
    std::string name;
    std::size_t step = 0;
    std::uint32_t line = 0;
    std::uint16_t file = 0;
};

// Bit index for a button name, -1 if unknown. Case is ignored.
int button_bit(const std::string &token);
// Movie names for a button mask, joined by spaces.
void button_names(std::uint64_t buttons, char *out, std::size_t n);

// Name of a player state, empty if it has none.
const char *state_name(std::int32_t state);
// State for a name or number. -1 if none, -2 if a name matches several.
std::int32_t state_number(const std::string &text);

// The keyword for a command. Empty for Input.
const char *cmd_name(Cmd cmd);

// True if paths are compared ignoring case.
#if defined(_WIN32)
inline constexpr bool kPathsFoldCase = true;
#else
inline constexpr bool kPathsFoldCase = false;
#endif

constexpr std::size_t kNoStep = static_cast<std::size_t>(-1);

struct Movie
{
    std::vector<Step> steps;
    std::vector<std::string> errors;
    std::vector<std::string> files; // every file that contributed, root first
    std::vector<Label> labels;

    std::uint32_t seed = 0;
    std::uint32_t tick_rate = 60; // ticks a second the game is set to, 60 or 120
    std::uint32_t revision = 0;   // game revision the movie was written for, 0 means unchecked

    std::uint64_t total_ticks() const;
    bool ok() const
    {
        return errors.empty();
    }
    const std::string &file_of(const Step &s) const
    {
        return files[s.file];
    }
    // Index into `files` for a path, a path tail or a bare name, compared by path_key. -1 if
    // nothing matches.
    int find_file(const std::string &path, bool fold_case = kPathsFoldCase) const;
    // First step from `file` at or after `line`, or steps.size().
    std::size_t step_at(int file, std::uint32_t line) const;
    // The step a label names. steps.size() for a label after the last step, kNoStep for an
    // unknown label.
    std::size_t label(const std::string &name) const;
};

// Parses a movie's text. Each bad line is reported in `errors` as "file:line: what".
// docs/input-file.md and docs/commands.md describe the lines. A step copied by `repeat` keeps its source line
// number. `name` is the file the text is from. `read` lines and save paths resolve against it.
Movie parse(const std::string &text, const std::string &name = "<movie>");

// The form paths are compared in, never shown: "." and ".." resolved, forward slashes, a
// rooted path made absolute (on Windows that adds the current drive if it names none). With
// `fold_case`, ASCII letters are lower case.
std::string path_key(const std::string &path, bool fold_case = kPathsFoldCase);
bool same_path(const std::string &a, const std::string &b);

// Reads from disk and parses. `read` resolves relative to each file's own directory. If
// `swap_path` is named, that file is read as `swap_text` instead of from disk.
Movie parse_file(const std::string &path, const std::string &swap_path = {}, const std::string &swap_text = {});

// The whole file, empty if it cannot be read.
std::string read_file(const std::string &path);

// A file's modification stamp, 0 if it cannot be read. Only comparable with another stamp
// of the same file.
std::uint64_t file_stamp(const std::string &path);

// True if two steps do the same thing. `line` and `file` are ignored.
bool same_step(const Step &a, const Step &b);

// Index of the first step where two movies differ. 0 when their headers differ, the
// shorter length when one is a prefix of the other.
std::size_t first_difference(const Movie &a, const Movie &b);

// The step as a movie writes it: "60,R", "wait 30".
std::string step_text(const Step &s);

} // namespace tas
