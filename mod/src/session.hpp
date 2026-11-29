#pragma once

#include <string>

struct MinaModAPI;

// The mod's side of the named hooks: the per-tick work, and the game effects the interpreter
// asks for. The transport decides which ticks run and what they are given.
namespace tas::session
{

void init(MinaModAPI *mm, const std::string &mod_path);

// `caller` is the hook callback's return address. It lands inside Game::FixedUpdate because
// the hook dispatch is inlined there.
void on_fixed_update(void *ctx, void *caller);
// Writes the pad the transport chose for this tick.
void on_controller_update(void *ctx);
void on_keyboard_update(void *ctx);
// Puts held keys back into the game's key array after a recorded tick's latch.
void on_mouse_update();
void on_world_update_end(void *ctx);

} // namespace tas::session
