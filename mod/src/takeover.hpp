#pragma once

#include <cstdint>
#include <string>

struct MinaModAPI;

// Launches a save the way the game does: stages it into a file slot and asks the profile
// menu to launch it. StartActiveSaveSlot called directly never sets the handoff flag the
// intro cinematic waits on. Only the menu's launch state sets it.
namespace tas::takeover
{

void init(MinaModAPI *mm);

// One launch. A fresh State is idle, so assigning one abandons a launch in flight.
struct State
{
    enum class Step
    {
        Idle,
        Resetting, // staging through a gamestate with nothing in it
        Seeking,   // gamestate requested, watching for the menu it builds
        Launching, // menu asked to launch, waiting for gameplay
        Done,
        Failed,
    };
    Step step = Step::Idle;
    std::string blob;
    std::uint32_t slot = 0;
    std::uint32_t seed = 0;
    std::uint32_t ticks = 0;
    std::int32_t boot_state = 0;
    std::int32_t title_state = 0; // the gamestate the load was issued from
    std::int32_t menu_state = 0;  // the gamestate the profile menu lives in
    bool menu_seen = false;
};

// Seeds the random stream, transitions to the gamestate that builds the profile menu,
// stages `blob` into `slot` once the menu is browsing, and asks it to launch. False if the
// build cannot do this.
bool begin(State &st, const std::string &blob, std::uint32_t slot, std::uint32_t seed);

// True while the launch owns the pad and the movie waits.
bool active(const State &st);
bool failed(const State &st);

// Takes the hook's context: the menu lives in its own world, and at the title screen
// there is no player to get a world pointer from.
void on_world_update_end(State &st, void *ctx);
void on_fixed_update(State &st);

} // namespace tas::takeover
