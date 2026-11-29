#include "takeover.hpp"

#include <cstddef>

#include "MinaModAPI.h"
#include "MinaModHooks.h"
#include "log.hpp"

namespace tas::takeover
{
namespace
{

MinaModAPI *g_mm = nullptr;

using Step = State::Step;

// The launch is staged through a gamestate that neither a cold boot nor a replay is
// already in, so both rebuild it at the same age. An empty one is preferred: nothing in it
// ages.
const char *const kBootStates[] = {"GAMESTATE_BLANKGAMESTATE", "GAMESTATE_TITLE_SCREEN"};
// Each leg moves on at a fixed tick, so every pass is the same length.
constexpr std::uint32_t kResetAt = 24;  // request the profile menu on this tick
constexpr std::uint32_t kLaunchAt = 40; // drive the menu to its launch state on this tick
constexpr std::uint32_t kDoneAt = 56;   // hand the movie back on this tick
MM_Rtti g_menu_rtti{};

constexpr std::uint32_t kTimeout = 3600; // ticks

// The gamestate that builds the profile menu. Transitioning to it runs the title cinematic
// with a shorter pan and constructs the menu with no input.
constexpr const char *kProfileSelectState = "GAMESTATE_PROFILE_SELECT_MENU";

// ProfileSelectMenu fields, as offsets from the component the scene walk returns. Known
// only for the revisions in probes::kKnownRevisions. Nothing checks them at run time.
constexpr std::ptrdiff_t kMenuState = 0x5C;     // int32, current state
constexpr std::ptrdiff_t kMenuNextState = 0x64; // int32, requested state
constexpr std::ptrdiff_t kMenuStateReq = 0x68;  // uint8, set to 1 to make the request land
constexpr std::ptrdiff_t kMenuSlot = 0x3FC;     // int32, the slot the launch reads
constexpr std::int32_t kStateBack = 2;
constexpr std::int32_t kStateBrowse = 3;
constexpr std::int32_t kStateLaunch = 8;
constexpr std::int32_t kStateMin = 1;
constexpr std::int32_t kStateMax = 10;

template <typename T> T *field(void *base, std::ptrdiff_t off)
{
    return reinterpret_cast<T *>(static_cast<char *>(base) + off);
}

void fail(State &st, const char *why)
{
    plog("loadsave: %s, after %u ticks", why, st.ticks);
    st.step = Step::Failed;
}

std::int32_t gamestate()
{
    return (g_mm->GetCurrentGameState != nullptr) ? g_mm->GetCurrentGameState() : 0;
}

// Requesting a pending transition again restarts it, so a request already in flight for
// the same state is left alone.
void request_state(void *menu, std::int32_t want)
{
    std::int32_t *next = field<std::int32_t>(menu, kMenuNextState);
    std::uint8_t *pending = field<std::uint8_t>(menu, kMenuStateReq);
    if (*pending != 0 && *next == want)
        return;
    *next = want;
    *pending = 1;
}

// ProfileSelectMenu is a direct child of the menu world's root entity.
ycComponent *find_menu(ycEntity *root)
{
    ycComponent *kids[128];
    const std::size_t total = g_mm->EntityGetChildren(root, nullptr, 0);
    const std::size_t n = (total < 128) ? total : 128;
    if (n > 0)
        g_mm->EntityGetChildren(root, kids, n);
    for (std::size_t i = 0; i < n; ++i)
        if (kids[i] != nullptr && g_mm->ComponentIsa(kids[i], g_menu_rtti))
            return kids[i];
    return nullptr;
}

void drive(State &st, ycComponent *menu)
{
    // The menu's gamestate. Leaving it means the launch landed.
    st.menu_state = gamestate();

    const std::int32_t state = *field<std::int32_t>(menu, kMenuState);
    // Outside the range its dispatch accepts, the menu is still under construction.
    if (state < kStateMin || state > kStateMax)
        return;

    // A failed launch backs out of the menu, so later input cannot start a save from it.
    if (st.step == Step::Failed)
    {
        request_state(menu, kStateBack);
        return;
    }
    if (st.step != Step::Seeking)
        return;
    if (st.ticks < kLaunchAt)
        return; // found, but the launch waits for its tick so every pass is the same length
    // Browse state only. During the animate-in states the intro cinematic still scrolls its
    // backdrop out of the resident world region. A launch there swaps that region away and
    // crashes.
    if (state != kStateBrowse)
        return;

    *field<std::int32_t>(menu, kMenuSlot) = static_cast<std::int32_t>(st.slot);
    if (!g_mm->SetSaveSlotContents(st.slot, st.blob.c_str()))
    {
        fail(st, "the game rejected the save contents");
        request_state(menu, kStateBack);
        return;
    }
    // Seeded again: the launch so far has drawn from the stream.
    g_mm->SeedGameRand(st.seed);
    request_state(menu, kStateLaunch);
    plog("loadsave: profile menu driven to the launch state on slot %u after %u ticks", st.slot, st.ticks);
    st.step = Step::Launching;
}

} // namespace

void init(MinaModAPI *mm)
{
    g_mm = mm;
    // An rtti id is the engine's hash of the type name.
    g_menu_rtti.typeId = mm->Hash64("ProfileSelectMenu", 17);
}

bool begin(State &st, const std::string &blob, std::uint32_t slot, std::uint32_t seed)
{
    if (g_mm->SetSaveSlotContents == nullptr || g_mm->WorldGetMenuRootEntity == nullptr || g_mm->EntityGetChildren == nullptr ||
        g_mm->ComponentIsa == nullptr || g_mm->TransitionToGameState == nullptr || g_mm->GetEnumInt == nullptr)
    {
        fail(st, "this build's mod API is missing what driving the profile menu needs");
        return false;
    }
    const std::int32_t target = g_mm->GetEnumInt(kProfileSelectState);
    if (target <= 0)
    {
        plog("loadsave: this build has no gamestate named %s", kProfileSelectState);
        st.step = Step::Failed;
        return false;
    }
    st.blob = blob;
    st.slot = slot;
    st.seed = seed;
    g_mm->SeedGameRand(seed);
    st.ticks = 0;
    st.menu_seen = false;
    st.title_state = gamestate();
    st.menu_state = st.title_state;
    st.boot_state = 0;
    const char *boot_name = nullptr;
    for (const char *name : kBootStates)
    {
        const std::int32_t id = g_mm->GetEnumInt(name);
        if (id > 0 && id != st.title_state)
        {
            st.boot_state = id;
            boot_name = name;
            break;
        }
        plog("loadsave: %s is not a gamestate this build will transition to (=%d)", name, id);
    }
    plog("loadsave: %llu bytes held for slot %u, going to %s (=%d) from gamestate %d", static_cast<unsigned long long>(blob.size()), slot, kProfileSelectState,
         target, st.title_state);
    if (st.boot_state > 0)
    {
        st.step = Step::Resetting;
        plog("loadsave: staging through %s (=%d) first, so every pass launches from the same place", boot_name, st.boot_state);
        g_mm->TransitionToGameState(st.boot_state);
        return true;
    }
    st.step = Step::Seeking;
    g_mm->TransitionToGameState(target);
    return true;
}

bool active(const State &st)
{
    return st.step == Step::Resetting || st.step == Step::Seeking || st.step == Step::Launching;
}

bool failed(const State &st)
{
    return st.step == Step::Failed;
}

void on_world_update_end(State &st, void *pctx)
{
    if (pctx == nullptr || (st.step != Step::Seeking && st.step != Step::Failed))
        return;
    auto *ctx = static_cast<WorldUpdateCtx *>(pctx);
    // A launch that failed in begin() may have no way to look for the menu.
    if (ctx->world == nullptr || g_mm->WorldGetMenuRootEntity == nullptr || g_mm->EntityGetChildren == nullptr || g_mm->ComponentIsa == nullptr)
        return;
    ycEntity *root = g_mm->WorldGetMenuRootEntity(ctx->world);
    ycComponent *menu = (root != nullptr) ? find_menu(root) : nullptr;
    if (menu == nullptr)
        return;
    if (!st.menu_seen)
    {
        st.menu_seen = true;
        plog("loadsave: profile menu found at tick %u, gamestate %d, state %d", st.ticks, gamestate(), *field<std::int32_t>(menu, kMenuState));
    }
    drive(st, menu);
}

void on_fixed_update(State &st)
{
    if (!active(st))
        return;
    ++st.ticks;
    if (st.ticks > kTimeout)
    {
        fail(st, (st.step == Step::Seeking) ? "the profile menu never reached its browse state" : "the launch never reached gameplay");
        return;
    }
    const std::int32_t now = gamestate();
    if (st.step == Step::Resetting)
    {
        if (st.ticks >= kResetAt && now == st.boot_state)
        {
            st.title_state = now;
            st.menu_state = now;
            plog("loadsave: settled on gamestate %d after %u ticks, going to the profile menu", now, st.ticks);
            st.step = Step::Seeking;
            g_mm->TransitionToGameState(g_mm->GetEnumInt(kProfileSelectState));
        }
        return;
    }
    if (st.step == Step::Launching && st.ticks >= kDoneAt && now != st.title_state && now != st.menu_state)
    {
        plog("loadsave: gameplay reached, handing the movie back on tick %u, gamestate %d", st.ticks, now);
        st.step = Step::Done;
    }
}

} // namespace tas::takeover
