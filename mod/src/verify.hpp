#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

struct MinaModAPI;

// Hash of the state a run depends on, for comparing two runs. Leaves out what follows the
// view, so it is the same at any window size.
namespace tas::verify
{

void init(MinaModAPI *mm);

// One hash, zero when there is no world. Folded in this order:
//
// Room index, room clock, random stream state, the player's state machine (state, next
// state, ticks in state) and the player's in-control timer, each when readable.
//
// Then the scene graph in traversal order: each entity's type and local transform, each
// component's type, each CombatCore's health and maximum health. Floats go in as their bits.
//
// Two things are left out, because the game derives them from the camera, which it rounds to
// the window's pixel scale. An entity whose component is exactly an AnimTile is skipped with
// everything under it. An entity with a component derived from AnimTile, or a MoonBoss,
// keeps its node but loses its transform (the game places it from a tile layer's scroll
// offset).
std::uint64_t fingerprint();

// The same walk. Also appends one line per input in fold order, each ending in the hash
// after it. What is left out is written too: a node on a line starting with a dash, a
// transform under the keys vr, vs and vt. docs/protocol.md has the format.
std::uint64_t fingerprint(std::string &lines, std::size_t &nodes);

} // namespace tas::verify
