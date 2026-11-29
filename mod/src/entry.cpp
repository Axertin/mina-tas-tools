// Entry point and wiring.

#include <cstdint>
#include <string>

#include "MinaModAPI.h"
#include "MinaModHooks.h"
#include "gameaddr.hpp"
#include "log.hpp"
#include "overlay.hpp"
#include "probes.hpp"
#include "session.hpp"
#include "takeover.hpp"
#include "transport.hpp"
#include "vclock.hpp"
#include "verify.hpp"

namespace
{

// Once per loop iteration. Redraws the overlay on iterations with no tick.
tas::vclock::Next frame()
{
    const tas::vclock::Next next = tas::transport::frame();
    if (tas::vclock::drawing() && !tas::vclock::stepped())
        tas::overlay::redraw(tas::transport::status());
    return next;
}

void on_fixed_update(void *ctx)
{
    // Called by the loader, so the return address is inside Game::FixedUpdate.
    tas::session::on_fixed_update(ctx, TAS_RETURN_ADDRESS());
    // A loop that was not taken over never calls frame(), so the transport runs from here.
    if (tas::vclock::refusal() != nullptr)
        tas::transport::frame();
}
void on_controller_update(void *ctx)
{
    tas::session::on_controller_update(ctx);
}
void on_keyboard_update(void *ctx)
{
    if (const auto *keys = static_cast<const ycKeyboardUpdateCtx *>(ctx))
        tas::probes::on_keyboard_update(keys->keysDown, keys->keysDownFirstFrame, TAS_RETURN_ADDRESS());
    tas::session::on_keyboard_update(ctx);
}
void on_mouse_update(void *)
{
    tas::session::on_mouse_update();
}
// Drawn here: FixedUpdate is too early in the tick for DebugDraw.
void on_world_update_end(void *ctx)
{
    tas::session::on_world_update_end(ctx);
    if (tas::vclock::drawing())
        tas::overlay::draw(tas::transport::status());
}

} // namespace

MM_INIT(mm)
{
    if (mm == nullptr)
        return;

    std::string mod_path;
    if (mm->GetCurrentModPath != nullptr)
        if (const char *p = mm->GetCurrentModPath()) // only valid during init
            mod_path = p;
    tas::log_init(mod_path);

    // Save writing goes off before anything can reach the disk, and is read back.
    if (mm->SetSaveWriteEnabled != nullptr)
        mm->SetSaveWriteEnabled(false);
    if (mm->IsSaveWriteEnabled != nullptr && mm->IsSaveWriteEnabled())
        tas::logf(tas::Level::Error, "save writing is still enabled after asking for it to be off. Do not run a movie: it "
                                     "borrows a save slot in memory, and with writing on that reaches the disk and Steam Cloud.");

    const std::uint32_t rev = (mm->GetGameRevision != nullptr) ? mm->GetGameRevision() : 0;
    if (rev == 0)
        tas::logf(tas::Level::Error, "game revision reports 0, so named hooks will not fire. Check Steam is running and "
                                     "the game is the experimental-modding build launched with -mod -mod-allow-code");
    else
        tas::logf(tas::Level::Info, "attached to game revision %u, save writes disabled", rev);

    tas::verify::init(mm);
    tas::overlay::init(mm);
    tas::takeover::init(mm);
    tas::session::init(mm, mod_path);
    tas::vclock::init(&frame);

    mm->InstallHook("FixedUpdate", 0, &on_fixed_update);
    mm->InstallHook("ycKeyboardUpdate", 0, &on_keyboard_update);
    mm->InstallHook("ycMouseUpdate", 0, &on_mouse_update);
    mm->InstallHook("ycControllerUpdate", 0, &on_controller_update);
    mm->InstallHook("WorldUpdateEnd", 0, &on_world_update_end);
}
