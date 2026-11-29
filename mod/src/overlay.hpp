#pragma once

struct MinaModAPI;
namespace tas::transport
{
struct Status;
}

// On-screen state, drawn through the mod ABI's DebugDraw. Same on both renderers.
namespace tas::overlay
{

// Loads data/debugdraw.font.yc. No text draws without it.
void init(MinaModAPI *mm);
// Draws into the Hud layer. Use on a tick, where the game resets and commits that layer.
void draw(const transport::Status &st);
// Resets the Hud layer, draws into it and commits it. Use on an iteration with no tick,
// where the game does neither.
void redraw(const transport::Status &st);

} // namespace tas::overlay
