#pragma once

#include <cstdint>

class World;
struct MinaModAPI;

// Reads game state through addresses derived from the mod ABI. Each reader is checked
// against an ABI call before it is used.
namespace tas::probes
{

void init(MinaModAPI *mm);

// Revisions the ProfileSelectMenu and ycDrawUtil layouts are known for. loadsave and the
// overlay redraw are refused on any other.
constexpr std::uint32_t kKnownRevisions[] = {149150};
bool layouts_known();
// Game build number, 0 if the ABI does not say.
std::uint32_t revision();

World *world();

// Finds the game's tick rate and checks it against the tick length. Call from the
// FixedUpdate hook with its return address, before anything sets the rate.
void on_fixed_update(const void *caller, float dt);
// Sets the game to 60 or 120 ticks a second from its next tick. False if the rate was not
// found.
bool set_tick_rate(std::uint32_t fps);

// RoomManager's room clock. Null if it disagrees with the ABI's GetRoomTime.
float *room_clock();

// True while a world on the game's world stack waits on paks or regions. False if the
// stack was not found.
bool load_outstanding();

// The 16 bytes of random stream state, null if not proved. Searched once.
std::uint32_t *find_rand_state();

// True if the slot holding the live Player was found.
bool reads_player();

// Seconds the player has been in control without a break. Null while there is no player
// (loads, menus).
const float *player_control_time();

// Checks the in-control timer until it is proved or refused. Call once per movie tick.
void prove_control_timer(float tick_seconds);

// 1 in control, 0 not, -1 while the timer is unproved.
int control();

// Player state machine and charge gates. `proved` is false when weapon type and charge
// threshold disagree, and the rest is then meaningless.
struct Gates
{
    bool proved = false;
    std::int32_t state = -1;
    std::int32_t next_state = -1;
    std::int32_t ticks_in_state = 0;
    std::int32_t weapon = -1;
    std::int32_t grace = 0;
    float charge = 0.0f;      // the value the game reads, one tick behind charge_live
    float charge_live = 0.0f; // this tick's accumulator
    float threshold = 0.0f;
    float max_charge = 0.0f;
    bool charged = false;
    bool latch = false;
    bool can_charge = false;
    bool can_continue = false;
    float control_time = -1.0f;
    bool control_known = false;
};

Gates gates();

// Call from the ycKeyboardUpdate hook before the mask is edited. `down` is keysDown,
// `first_frame` the hook's other bitmap, `caller` the hook's return address.
void on_keyboard_update(const std::uint32_t *down, const void *first_frame, const void *caller);

// The game's raw key array: one float per YC_KEY, 1.0 when down. Null until the keyboard
// hook finds it, and again if it stops matching the hook's mask.
const float *keys();

} // namespace tas::probes
