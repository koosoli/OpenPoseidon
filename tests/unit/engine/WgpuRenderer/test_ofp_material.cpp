// OFP-MATERIALS: the family rules and the GPU packing (engine/WgpuRenderer/OfpMaterial.hpp).
// Standalone like test_reflect_material.cpp: clang++ -std=c++20 test_ofp_material.cpp && ./a.out
#include "../../../../engine/WgpuRenderer/OfpMaterial.hpp"
#include <cassert>

using namespace Poseidon::OfpMaterial;

int main()
{
    // Czech part names, either slash, any case.
    assert(Classify("Data\\Jeep_Sklo.paa", "data3d\\jeep.p3d", true).family == Family::Glass);
    // A facade atlas named for its windows stays a wall (its panes are WGR_WINDOW_GLASS's).
    assert(Classify("Data\\domek1_front_okna.pac", "data3d\\domek1.p3d", false).family == Family::Plaster);
    assert(Classify("data/zed_cihly.pac", "", false).family == Family::Brick);
    assert(Classify("data\\strecha_tasky.pac", "", false).family == Family::RoofTile);
    assert(Classify("data\\plech_rez.pac", "", false).family == Family::Metal);
    assert(Classify("data\\prkna2.pac", "", false).family == Family::Wood);
    assert(Classify("data\\omitka_zluta.pac", "", false).family == Family::Plaster);
    assert(Classify("data\\beton_panel.pac", "", false).family == Family::Plaster);
    assert(Classify("data\\plachta.pac", "", false).family == Family::Fabric);
    assert(Classify("data\\jeep_kolo.pac", "", true).family == Family::Rubber);
    assert(Classify("data\\smrk_kura.pac", "", false).family == Family::Bark);
    assert(Classify("data\\smrk_jehlici.pac", "", false).family == Family::Foliage);
    assert(Classify("data\\kamen_zed.pac", "", false).family == Family::Stone);
    assert(Classify("data\\asfalt.pac", "", false).family == Family::Asphalt);
    // Part codes on a house fall back to the model: a rendered wall.
    assert(Classify("data\\dum01_side.pac", "data3d\\domek_zluty.p3d", false).family == Family::Plaster);
    assert(Classify("data\\abc_side.pac", "data3d\\dum02.p3d", false).family == Family::Plaster);
    // A vehicle's panel is painted metal, not plaster.
    assert(Classify("data\\bmp_panel.pac", "data3d\\bmp.p3d", true).family == Family::PaintedMetal);
    assert(Classify("data\\bmp_side.pac", "data3d\\bmp.p3d", true).family == Family::PaintedMetal);
    // Nothing recognisable: generic.
    assert(Classify("data\\xyz.pac", "data3d\\xyz.p3d", false).family == Family::Generic);

    // Names round-trip for the curated table.
    for (int i = 1; i < int(Family::Count); ++i)
        assert(FamilyFromName(FamilyName(Family(i))) == Family(i));
    assert(FamilyFromName("concrete") == Family::Plaster);
    assert(FamilyFromName("nonsense") == Family::None);

    // Packing: unorm8 lanes, family + flags + valid bit.
    const Params brick = Preset(Family::Brick);
    const auto w = Pack(brick, kFlagOwnMap);
    assert((w[0] & 0xFFu) == Unorm8(0.85f));
    assert(((w[0] >> 16) & 0xFFu) == Unorm8(0.45f));
    assert((w[1] & 0xFFu) == uint32_t(Family::Brick));
    assert((w[1] & kFlagOwnMap) != 0 && (w[1] & kFlagOrm) == 0);
    assert((w[1] & kFlagValid) != 0);
    assert(((w[1] >> 16) & 0xFFu) == Unorm8(0.8f));
    const auto none = Pack(Preset(Family::None), kFlagOwnMap);
    assert(none[0] == 0 && none[1] == 0);
    // Glass: smooth dielectric, no metal.
    assert(Preset(Family::Glass).roughness < 0.1f && Preset(Family::Glass).metal == 0.0f);
    return 0;
}
