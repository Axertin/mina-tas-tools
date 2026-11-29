#include "probes.hpp"

#include <cstddef>
#include <cstring>

#include "MinaModAPI.h"
#include "gameaddr.hpp"
#include "log.hpp"

namespace tas::probes
{
namespace
{

using gameaddr::in_image;
using gameaddr::Part;
using gameaddr::rip_target;

MinaModAPI *g_mm = nullptr;

// RoomManager's room clock, reached from World.
constexpr std::ptrdiff_t kWorldRoomManager = 0x16F8;
constexpr std::ptrdiff_t kRoomManagerClock = 0x1AC;

// 8-byte aligned and in the canonical lower half. Rejects most wrong-offset reads.
bool plausible_pointer(const void *p)
{
    const std::uintptr_t v = reinterpret_cast<std::uintptr_t>(p);
    return (v & 7u) == 0 && v > 0x10000u && v < 0x0000800000000000ull;
}

template <typename T> T peek(const void *base, std::ptrdiff_t off)
{
    T v;
    memcpy(&v, static_cast<const char *>(base) + off, sizeof(v));
    return v;
}

} // namespace

World *world()
{
    return (g_mm->PlayerGetWorld != nullptr) ? g_mm->PlayerGetWorld() : nullptr;
}

float *room_clock()
{
    World *w = world();
    if (w == nullptr || g_mm->GetRoomTime == nullptr)
        return nullptr;
    // World is larger than this offset on both builds.
    void *rm = peek<void *>(w, kWorldRoomManager);
    if (!plausible_pointer(rm))
        return nullptr;
    // Must equal GetRoomTime, or this is not the clock.
    float *clock = reinterpret_cast<float *>(static_cast<char *>(rm) + kRoomManagerClock);
    const float diff = *clock - g_mm->GetRoomTime();
    return (diff > -0.0005f && diff < 0.0005f) ? clock : nullptr;
}

namespace
{

// World::LoadCheck without side effects. A world is loading while its started byte is
// clear and either a pak is not in state 2 (unless the world skips paks) or its root region
// or a region in the root's list is not in state 4.
constexpr std::ptrdiff_t kWorldSkipPaks = 0x1861;
constexpr std::ptrdiff_t kWorldStarted = 0x1862;
constexpr std::ptrdiff_t kWorldRootRegion = 0xA8;
constexpr std::ptrdiff_t kRegionState = 0x370;
constexpr std::ptrdiff_t kRegionList = 0x420;
constexpr std::ptrdiff_t kNodeRegion = 0x08;
constexpr std::ptrdiff_t kNodeNext = 0x18;
constexpr std::ptrdiff_t kPakState = 0x5A;
constexpr std::int32_t kRegionLoaded = 4;
constexpr std::uint8_t kPakLoaded = 2;

bool world_loading(const void *w, bool paks_loaded)
{
    if (peek<std::uint8_t>(w, kWorldStarted) != 0)
        return false;
    if (peek<std::uint8_t>(w, kWorldSkipPaks) == 0 && !paks_loaded)
        return true;
    const void *root = peek<void *>(w, kWorldRootRegion);
    if (root == nullptr)
        return false;
    if (!plausible_pointer(root) || peek<std::int32_t>(root, kRegionState) != kRegionLoaded)
        return true;
    int guard = 0;
    for (const void *n = peek<void *>(root, kRegionList); n != nullptr && guard < 256; n = peek<void *>(n, kNodeNext), ++guard)
    {
        const void *region = plausible_pointer(n) ? peek<void *>(n, kNodeRegion) : nullptr;
        if (!plausible_pointer(region) || peek<std::int32_t>(region, kRegionState) != kRegionLoaded)
            return true;
    }
    return false;
}

// s_gameWorldStack (World ** and count) and g_assetManager (two pak pointers). Found from
// the ABI's TransitionToGameState, a tail jump into Game::Transition:
//
// Game::Transition stores the loader's function pointers next to the flag it sets last.
// The pointer one word past the first is the wait function.
// The wait function loads the stack's count and data, then tail-jumps to World::LoadCheck.
// World::LoadCheck loads each pak pointer and reads its state byte at +0x5A.
const void *g_world_stack = nullptr;
const void *g_paks = nullptr;
bool g_stack_proved = false;

// Target of the first `jmp rel32` in [p, p + n) that lands on a function entry.
const std::uint8_t *tail_jump(const std::uint8_t *p, std::size_t n, const std::uint8_t **at = nullptr)
{
    for (std::size_t i = 0; i < n; ++i)
    {
        if (p[i] != 0xE9)
            continue;
        const std::uint8_t *t = rip_target(p + i + 1);
        if (gameaddr::function_containing(t) != t)
            continue;
        if (at != nullptr)
            *at = p + i;
        return t;
    }
    return nullptr;
}

const std::uint8_t *find_wait_function(const std::uint8_t *lo, const std::uint8_t *hi)
{
    // lea rax, [rip + fn] and the next mov [rip + slot], rax after it.
    struct Stored
    {
        const std::uint8_t *fn, *slot;
    } stored[16];
    std::size_t count = 0;
    for (const std::uint8_t *p = lo; p + 7 <= hi && count < 16; ++p)
    {
        if (p[0] != 0x48 || p[1] != 0x8D || p[2] != 0x05 || !in_image(rip_target(p + 3), 0x40, Part::Code))
            continue;
        for (const std::uint8_t *q = p + 7; q + 7 <= hi && q < p + 0x20; ++q)
        {
            if (q[0] != 0x48 || q[1] != 0x89 || q[2] != 0x05)
                continue;
            stored[count++] = {rip_target(p + 3), rip_target(q + 3)};
            break;
        }
    }
    // mov byte [rip + queued], 1
    for (const std::uint8_t *p = lo; p + 7 <= hi; ++p)
    {
        if (p[0] != 0xC6 || p[1] != 0x05 || p[6] != 0x01)
            continue;
        const std::uint8_t *queued = rip_target(p + 2, 1), *wait = nullptr;
        bool first = false;
        for (std::size_t i = 0; i < count; ++i)
        {
            first = first || stored[i].slot == queued + 8;
            if (stored[i].slot == queued + 0x10)
                wait = stored[i].fn;
        }
        if (first && wait != nullptr)
            return wait;
    }
    return nullptr;
}

// The wait function loads the stack's count and data, a word apart, then jumps to
// World::LoadCheck. Returns the lower address (the data pointer). `check` gets the jump target.
const std::uint8_t *find_world_stack(const std::uint8_t *wait, const std::uint8_t **check)
{
    const std::uint8_t *jump = nullptr;
    *check = tail_jump(wait, 0x40, &jump);
    const std::uint8_t *a = nullptr, *b = nullptr;
    for (const std::uint8_t *p = wait; *check != nullptr && p + 7 <= jump; ++p)
    {
        if (p[0] != 0x48 || p[1] != 0x8B || (p[2] & 0xC7) != 0x05)
            continue;
        a = b;
        b = rip_target(p + 3);
    }
    if (a == nullptr || (a - b != 8 && b - a != 8))
        return nullptr;
    const std::uint8_t *lower = (a < b) ? a : b;
    return in_image(lower, 16, Part::Writable) ? lower : nullptr;
}

// First of two pak pointers a word apart. Each is loaded by mov rax, [rip + pak], then
// cmp byte [rax + 0x5A], 2 or movzx eax, byte [rax + 0x5A].
const std::uint8_t *find_paks(const std::uint8_t *check)
{
    const std::uint8_t *pak0 = nullptr, *pak1 = nullptr;
    for (const std::uint8_t *p = check; p < check + 0x180 && in_image(p, 16, Part::Code); ++p)
    {
        if (p[0] != 0x48 || p[1] != 0x8B || p[2] != 0x05)
            continue;
        const bool cmp = p[7] == 0x80 && p[8] == 0x78 && p[9] == 0x5A;
        const bool movzx = p[7] == 0x0F && p[8] == 0xB6 && p[9] == 0x40 && p[10] == 0x5A;
        if (!cmp && !movzx)
            continue;
        pak0 = pak1;
        pak1 = rip_target(p + 3);
    }
    return (pak0 != nullptr && pak1 - pak0 == 8 && in_image(pak0, 16, Part::Writable)) ? pak0 : nullptr;
}

void find_loader()
{
    const auto fail = [](const char *what)
    { tas::plog("loader: %s, so a load in flight cannot be told from a finished one and fast playback may spend ticks inside one", what); };
    if (g_mm->TransitionToGameState == nullptr)
        return fail("the ABI has no TransitionToGameState");
    const std::uint8_t *lo = nullptr, *hi = nullptr;
    const std::uint8_t *transition = tail_jump(reinterpret_cast<const std::uint8_t *>(g_mm->TransitionToGameState), 16);
    if (transition == nullptr || !gameaddr::extent(transition, &lo, &hi))
        return fail("TransitionToGameState is not a tail jump into a function");
    const std::uint8_t *wait = find_wait_function(lo, hi);
    if (wait == nullptr)
        return fail("Game::Transition does not store a wait function beside its queue flag");
    const std::uint8_t *check = nullptr;
    const std::uint8_t *stack = find_world_stack(wait, &check);
    if (stack == nullptr)
        return fail("the loader's wait function does not load a pointer and a count before jumping to World::LoadCheck");
    const std::uint8_t *paks = find_paks(check);
    if (paks == nullptr)
        return fail("World::LoadCheck does not read the state of two paks a word apart");

    g_world_stack = stack;
    g_paks = paks;
    tas::plog("loader: world stack at %p and asset paks at %p, by way of TransitionToGameState", g_world_stack, g_paks);
}

// Every world's vtable is in the executable, and the player's world is on the stack
// whenever there is a player. Anything else is not the stack.
bool stack_holds(const void *worlds, std::uint64_t count)
{
    const void *player = world();
    bool consistent = player == nullptr;
    for (std::uint64_t i = 0; i < count; ++i)
    {
        const void *w = peek<void *>(worlds, static_cast<std::ptrdiff_t>(i * 8));
        if (!plausible_pointer(w) || !in_image(peek<void *>(w, 0), 8, Part::Any))
            return false;
        consistent = consistent || w == player;
    }
    if (consistent && player != nullptr && !g_stack_proved)
    {
        g_stack_proved = true;
        tas::plog("loader: the player's world is on the world stack, so the stack is the one it is meant to be");
    }
    return consistent;
}

} // namespace

bool load_outstanding()
{
    if (g_world_stack == nullptr)
        return false;
    const void *worlds = peek<void *>(g_world_stack, 0);
    const std::uint64_t count = peek<std::uint64_t>(g_world_stack, 8);
    if (count == 0)
        return false;
    if (count > 64 || !plausible_pointer(worlds) || !stack_holds(worlds, count))
    {
        g_world_stack = nullptr;
        tas::plog("loader: the world stack stopped reading as one (%llu entries at %p), so loads are no longer watched", static_cast<unsigned long long>(count),
                  worlds);
        return false;
    }
    const void *pak0 = peek<void *>(g_paks, 0);
    const void *pak1 = peek<void *>(g_paks, 8);
    const bool paks_loaded = plausible_pointer(pak0) && plausible_pointer(pak1) && peek<std::uint8_t>(pak0, kPakState) == kPakLoaded &&
                             peek<std::uint8_t>(pak1, kPakState) == kPakLoaded;
    for (std::uint64_t i = 0; i < count; ++i)
        if (world_loading(peek<void *>(worlds, static_cast<std::ptrdiff_t>(i * 8)), paks_loaded))
            return true;
    return false;
}

namespace
{

// SeedGameRand loads the state's address into the first argument register and tail-jumps
// to ycRand::Seed, so the address is a rip-relative lea near its start. Proof: the 16 bytes
// change with the seed and repeat for a repeated seed.
bool rand_state_proves_out(std::uint32_t *p)
{
    std::uint32_t saved[4], a[4], b[4], c[4];
    memcpy(saved, p, sizeof(saved));
    g_mm->SeedGameRand(0xA5A5A5A5u);
    memcpy(a, p, sizeof(a));
    g_mm->SeedGameRand(0x5A5A5A5Au);
    memcpy(b, p, sizeof(b));
    g_mm->SeedGameRand(0xA5A5A5A5u);
    memcpy(c, p, sizeof(c));
    memcpy(p, saved, sizeof(saved));
    return memcmp(a, b, sizeof(a)) != 0 && memcmp(a, c, sizeof(a)) == 0;
}

std::uint32_t *look_for_rand_state()
{
    if (g_mm->SeedGameRand == nullptr)
        return nullptr;
    const auto *code = reinterpret_cast<const std::uint8_t *>(g_mm->SeedGameRand);
    for (std::size_t i = 0; i + 7 <= 32; ++i)
    {
        // lea rdi, [rip+disp32] (SysV) or lea rcx, [rip+disp32] (Windows): the first argument
        // register.
        if (code[i] != 0x48 || code[i + 1] != 0x8D || (code[i + 2] != 0x3D && code[i + 2] != 0x0D))
            continue;
        auto *cand = reinterpret_cast<std::uint32_t *>(const_cast<std::uint8_t *>(rip_target(code + i + 3)));
        if (in_image(cand, 16, Part::Writable) && rand_state_proves_out(cand))
            return cand;
    }
    return nullptr;
}

} // namespace

std::uint32_t *find_rand_state()
{
    static std::uint32_t *state = look_for_rand_state();
    return state;
}

namespace
{

// MinaModAPI_Impl::PlayerGetPos loads the live Player's slot with `mov rax, [rip+disp32]`.
// Player + 0x2740 is a float: seconds in control, zeroed when control is lost, capped at 1000.
constexpr std::ptrdiff_t kPlayerControlTime = 0x2740;

void **find_player_slot()
{
    if (g_mm->PlayerGetPos == nullptr)
        return nullptr;
    const auto *code = reinterpret_cast<const std::uint8_t *>(g_mm->PlayerGetPos);
    for (std::size_t i = 0; i + 7 <= 32; ++i)
    {
        // mov rax, [rip+disp32]. First instruction on Linux, after a `sub rsp` on Windows.
        if (code[i] != 0x48 || code[i + 1] != 0x8B || code[i + 2] != 0x05)
            continue;
        auto *slot = reinterpret_cast<void **>(const_cast<std::uint8_t *>(rip_target(code + i + 3)));
        if (in_image(slot, sizeof(*slot), Part::Writable))
            return slot;
    }
    return nullptr;
}

void **player_slot()
{
    static void **slot = find_player_slot();
    return slot;
}

} // namespace

const float *player_control_time()
{
    void **slot = player_slot();
    if (slot == nullptr || !plausible_pointer(*slot))
        return nullptr;
    const auto *t = reinterpret_cast<const float *>(static_cast<const char *>(*slot) + kPlayerControlTime);
    // The game clamps it to [0, 1000].
    if (*t < 0.0f || *t > 1000.0f)
        return nullptr;
    return t;
}

namespace
{

// The range check alone does not prove the offset. In control the field rises by one tick
// length per tick. Thirty such steps in a row prove it. A positive step of any other size
// refuses it. A reset to zero or a saturated value proves nothing.
enum class Proof : std::uint8_t
{
    Unknown,
    Proved,
    Refused
};
Proof g_control_proof = Proof::Unknown;
float g_control_prev = -1.0f;
std::uint32_t g_control_good = 0;
constexpr std::uint32_t kControlProofTicks = 30;

} // namespace

void prove_control_timer(float tick_seconds)
{
    if (g_control_proof != Proof::Unknown)
        return;
    const float *t = player_control_time();
    if (t == nullptr)
    {
        g_control_prev = -1.0f;
        return;
    }
    if (g_control_prev >= 0.0f)
    {
        const float d = *t - g_control_prev;
        if (d > 0.0f)
        {
            if (d > tick_seconds * 0.5f && d < tick_seconds * 1.5f)
            {
                if (++g_control_good >= kControlProofTicks)
                {
                    g_control_proof = Proof::Proved;
                    tas::plog("player: the in-control timer counted up by one tick a tick %u times running, so waitcontrol reads it", kControlProofTicks);
                }
            }
            else
            {
                g_control_proof = Proof::Refused;
                tas::plog("player: the value at the in-control offset moved by %.6f in one tick, which a timer does not do, so waitcontrol is "
                          "refused on this build",
                          static_cast<double>(d));
            }
        }
    }
    g_control_prev = *t;
}

namespace
{

// Charge and attack gates. Read only while charge_fields_agree() holds.
constexpr std::ptrdiff_t kPlayerSmState = 0x254; // state machine at 0x240, state at +0x14
constexpr std::ptrdiff_t kPlayerSmNext = 0x25C;
constexpr std::ptrdiff_t kPlayerSmTicks = 0x270;
constexpr std::ptrdiff_t kPlayerCaps = 0x2B0; // bit 48 allows charging, bit 49 continues it
constexpr std::ptrdiff_t kWeaponItemType = 0x1168;
constexpr std::ptrdiff_t kChargeThreshold = 0xDE8;
constexpr std::ptrdiff_t kChargeMax = 0xDEC;
constexpr std::ptrdiff_t kChargeGrace = 0xDF0;
constexpr std::ptrdiff_t kChargeLive = 0xDF4;
constexpr std::ptrdiff_t kChargeHeld = 0xDF8; // latched before the add, so one tick behind the live value
#if defined(_WIN32)
// Linux offset plus 0x10: the object's tail sits further out under MSVC. Not verified
// against the Windows binary.
constexpr std::ptrdiff_t kChargedLatch = 0x2AA9;
#else
constexpr std::ptrdiff_t kChargedLatch = 0x2A99;
#endif

// Each weapon type implies a charge threshold and maximum, so the three check each other.
// Weapon 0 is nothing equipped, with the values the constructor writes.
bool charge_fields_agree(std::int32_t weapon, float t, float m)
{
    // `near` is a macro in the Windows SDK.
    const auto close_to = [](float a, float b) { return ((a > b) ? (a - b) : (b - a)) < 0.0005f; };
    switch (weapon)
    {
    case 0:  // nothing equipped
    case 2:  // whip
    case 14: // shield
        return close_to(t, 1.0f) && close_to(m, 4.0f);
    case 5: // hammer
        return close_to(t, 1.1666666f) && close_to(m, 8.0f);
    case 8: // daggers
        return close_to(t, 0.5f) && close_to(m, 4.0f);
    case 11: // buster bat, values depend on upgrades
        return (close_to(t, 0.1f) || close_to(t, 0.2f) || close_to(t, 0.4f)) && (close_to(m, 4.0f) || m > 1e30f);
    default:
        return false;
    }
}

} // namespace

int control()
{
    if (g_control_proof != Proof::Proved)
        return -1;
    const float *t = player_control_time();
    return (t != nullptr && *t > 0.0f) ? 1 : 0;
}

bool reads_player()
{
    return player_slot() != nullptr;
}

Gates gates()
{
    Gates g;
    void **slot = player_slot();
    if (slot == nullptr || !plausible_pointer(*slot))
        return g;
    const auto *p = static_cast<const char *>(*slot);

    std::int32_t weapon = 0;
    float threshold = 0.0f;
    float max_charge = 0.0f;
    memcpy(&weapon, p + kWeaponItemType, sizeof(weapon));
    memcpy(&threshold, p + kChargeThreshold, sizeof(threshold));
    memcpy(&max_charge, p + kChargeMax, sizeof(max_charge));
    if (!charge_fields_agree(weapon, threshold, max_charge))
    {
        static bool said = false;
        if (!said)
        {
            said = true;
            tas::plog("player: the charge gates do not corroborate each other, weapon type %d with a threshold of %.7f, so nothing is read from them", weapon,
                      static_cast<double>(threshold));
        }
        return g;
    }
    static bool proved_said = false;
    if (!proved_said)
    {
        proved_said = true;
        tas::plog("player: the charge gates agree, weapon type %d with a threshold of %.7f and a maximum of %.7f, so the swing timings are readable", weapon,
                  static_cast<double>(threshold), static_cast<double>(max_charge));
    }

    g.proved = true;
    g.weapon = weapon;
    g.threshold = threshold;
    g.max_charge = max_charge;
    memcpy(&g.state, p + kPlayerSmState, sizeof(g.state));
    memcpy(&g.next_state, p + kPlayerSmNext, sizeof(g.next_state));
    memcpy(&g.ticks_in_state, p + kPlayerSmTicks, sizeof(g.ticks_in_state));
    memcpy(&g.grace, p + kChargeGrace, sizeof(g.grace));
    memcpy(&g.charge, p + kChargeHeld, sizeof(g.charge));
    memcpy(&g.charge_live, p + kChargeLive, sizeof(g.charge_live));
    g.latch = *reinterpret_cast<const std::uint8_t *>(p + kChargedLatch) != 0;
    std::uint64_t caps = 0;
    memcpy(&caps, p + kPlayerCaps, sizeof(caps));
    g.can_charge = (caps & (1ull << 48)) != 0;
    g.can_continue = (caps & (1ull << 49)) != 0;
    // The game compares the latched value, not the live one.
    g.charged = g.charge >= g.threshold;

    const float *t = player_control_time();
    g.control_known = (t != nullptr && g_control_proof == Proof::Proved);
    g.control_time = (t != nullptr) ? *t : -1.0f;
    return g;
}

std::uint32_t revision()
{
    return (g_mm->GetGameRevision != nullptr) ? g_mm->GetGameRevision() : 0;
}

bool layouts_known()
{
    for (const std::uint32_t known : kKnownRevisions)
        if (known == revision())
            return true;
    return false;
}

namespace
{

// s_targetFPS, the ticks a second Game::FixedUpdate divides one by. Null until found, and
// for good once it disagrees with the tick length.
std::uint32_t *g_tick_rate = nullptr;
bool g_tick_rate_refused = false;

// Game::FixedUpdate loads the rate with `mov eax, [rip + rate]` just before its one
// `cvtsi2ss xmm0, rax`, ahead of the hook dispatch. The operand has to be writable and read
// `fps`, and only one may qualify.
std::uint32_t *find_tick_rate(const void *caller, std::uint32_t fps)
{
    static const std::uint8_t kConvert[] = {0xF3, 0x48, 0x0F, 0x2A, 0xC0};
    const auto *hi = static_cast<const std::uint8_t *>(caller);
    const auto *lo = static_cast<const std::uint8_t *>(gameaddr::function_containing(caller));
    if (lo == nullptr)
        return nullptr;
    const std::uint8_t *found = nullptr;
    for (const std::uint8_t *p = lo + 16; p + sizeof(kConvert) <= hi; ++p)
    {
        if (memcmp(p, kConvert, sizeof(kConvert)) != 0)
            continue;
        for (const std::uint8_t *q = p - 16; q + 6 <= p; ++q)
        {
            if (q[0] != 0x8B || q[1] != 0x05)
                continue;
            const std::uint8_t *t = rip_target(q + 2);
            if (!in_image(t, 4, Part::Writable) || peek<std::uint32_t>(t, 0) != fps)
                continue;
            if (found != nullptr && found != t)
                return nullptr;
            found = t;
        }
    }
    return reinterpret_cast<std::uint32_t *>(const_cast<std::uint8_t *>(found));
}

} // namespace

void on_fixed_update(const void *caller, float dt)
{
    if (g_tick_rate_refused || !(dt > 0.0f))
        return;
    const std::uint32_t fps = static_cast<std::uint32_t>(1.0f / dt + 0.5f);
    if (g_tick_rate != nullptr)
    {
        if (*g_tick_rate == fps)
            return;
        plog("tick rate: the value found reads %u on a tick of 1/%u s, so it is not the rate and is not written again", *g_tick_rate, fps);
        g_tick_rate = nullptr;
        g_tick_rate_refused = true;
        return;
    }
    if (fps == 60 || fps == 120)
        g_tick_rate = find_tick_rate(caller, fps);
    g_tick_rate_refused = g_tick_rate == nullptr;
    if (g_tick_rate != nullptr)
        plog("tick rate: found in Game::FixedUpdate, reads %u", fps);
    else
        plog("tick rate: not found at %u ticks a second, so loadsave cannot set it", fps);
}

bool set_tick_rate(std::uint32_t fps)
{
    if (g_tick_rate == nullptr || (fps != 60 && fps != 120))
        return false;
    *g_tick_rate = fps;
    return true;
}

namespace
{

const float *g_keys = nullptr;
bool g_keys_refused = false;
constexpr std::size_t kKeyCount = 137;

// Every key reads 0.0 or 1.0 and is down exactly when its bit in the hook's mask is set.
bool keys_agree(const float *keys, const std::uint32_t *down)
{
    for (std::size_t i = 0; i < kKeyCount; ++i)
    {
        const bool bit = (down[i / 32] >> (i % 32) & 1u) != 0;
        if ((keys[i] != 0.0f && keys[i] != 1.0f) || (keys[i] != 0.0f) != bit)
            return false;
    }
    return true;
}

} // namespace

void on_keyboard_update(const std::uint32_t *down, const void *first_frame, const void *caller)
{
    if (down == nullptr || g_keys_refused)
        return;
    if (g_keys != nullptr)
    {
        if (keys_agree(g_keys, down))
            return;
        g_keys = nullptr;
        g_keys_refused = true;
        tas::plog("keys: the key array stopped agreeing with the mask the keyboard hook is handed, so the hotkeys are off");
        return;
    }
    // The latch builds the mask from the array just before calling the hook, so the array's
    // address is an operand shortly before the hook's return address. The latch's lock is
    // another operand there. It does not read as keys while held.
    const std::uint8_t *lo = nullptr, *hi = nullptr;
    const auto *ret = static_cast<const std::uint8_t *>(caller);
    if (!gameaddr::extent(ret, &lo, &hi))
        lo = ret;
    if (ret - lo > 0x200)
        lo = ret - 0x200;
    int found = 0;
    for (const std::uint8_t *p = lo; p + 7 <= ret; ++p)
    {
        if (!gameaddr::rip_insn(p, 0x8D))
            continue;
        const auto *keys = reinterpret_cast<const float *>(rip_target(p + 3));
        if (keys == first_frame || keys == g_keys || !in_image(keys, kKeyCount * sizeof(float), Part::Writable) || !keys_agree(keys, down))
            continue;
        g_keys = keys;
        ++found;
    }
    if (found != 1)
    {
        g_keys = nullptr;
        g_keys_refused = true;
        tas::plog("keys: %d addresses near the keyboard latch read as the key array where one has to, so the hotkeys are off", found);
        return;
    }
    tas::plog("keys: key array at %p, agreeing with the keyboard hook's mask", static_cast<const void *>(g_keys));
}

const float *keys()
{
    return g_keys;
}

void init(MinaModAPI *mm)
{
    g_mm = mm;
    find_loader();
}

} // namespace tas::probes
