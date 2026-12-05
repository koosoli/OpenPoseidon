// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// ARMA-GROUND-POM (owner, 2026-11-21: parallax on the other Arma maps too, from their own textures). The
// authored surface stack (terrain.wgsl, a3_pom_march) marches the RED channel of each surface's normal map,
// which TexConvert.cfg makes the height field of a `_nopx` (`channelSwizzleR = "A"; //height field`). Census
// 2026-11-21, slope of red against the stored normal:
//   Arma 2 / OA (Chernarus, Utes, Takistan, Zargabad): `_nopx`, red = height with Arma 3's sign on every
//     layer that carries one (|r| 0.19..0.94); grass and field are flat as authored (red std 0.017).
//   DayZ (Chernarus+, Livonia): `_nopx`, red = height (|r| 0.23..0.92) EXCEPT cp_grass_tall, whose red is
//     the depth (r = -0.31): it is inverted here so its 1 is the top again.
//   Arma 1 (Sahrani, Rahmadi): `_nohq`, red = 1 - source alpha = 0 everywhere: no height at all. The height is
//     integrated from the normal itself (Frankot-Chellappa over the tiling image) and written into red; the
//     same integration reproduces the authored red of the A2/A3 `_nopx` at r = 0.3..1.0 (median 0.88).
// Decided per image from its own pixels at load, so a world that does something else is measured, not assumed.
#include <Poseidon/Graphics/Textures/PAADecoder.hpp>

namespace Poseidon
{
class Texture;

struct ArmaRelief
{
    // WGR_ARMA_GROUND_POM=0 turns the Arma 1 / Arma 2 / DayZ relief off (default on); Arma 3 has its own
    // switch, WGR_A3_GROUND_POM. The terrain shader reads the same variable (shaders::arma_ground_pom_on).
    static bool Enabled();

    enum class Verdict
    {
        Authored,   // red is a height with Arma 3's sign: the image is used as it is
        Inverted,   // red is a depth: replaced, red = 1 - red
        Derived,    // red carries nothing: replaced, red = the height integrated from the normal
        Unreadable, // no pixels: the image is used as it is
    };
    static const char* Name(Verdict v);

    // The replacement image (R = height, 1 = top; G, B, A as stored) or an invalid one when `normal` is to be
    // used as it is. `slope` is the correlation of red's x slope with the stored normal's x (A3: > 0).
    static DecodedImage Prepare(const Texture* normal, Verdict& verdict, float& slope);
};
} // namespace Poseidon
