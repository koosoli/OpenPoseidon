#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Asset/Addon/AddonSystem.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>

#include <string.h>

// (OP) Only the project's own feature packs may change what the retail config locks: the rifles pack
// (assets\Mods\@OP_Rifles) puts its model on the retail M16, whose CfgWeapons is access 1 (add-only).
// A third-party mod stays bound by the locks -- the decision is the archive's location, not a name it
// could give itself.

using namespace Poseidon;

TEST_CASE("AddonSystem - own feature packs are the engine's assets\\Mods\\@OP_* archives", "[addon][trusted]")
{
    CHECK(AddonSystem::IsOwnFeaturePack("D:\\Game\\assets\\Mods\\@OP_Rifles\\AddOns\\op_rifles.pbo"));
    CHECK(AddonSystem::IsOwnFeaturePack("C:/build/dist/x64-win-rwdi/assets/Mods/@OP_Battleship/AddOns/op_battleship.pbo"));
    CHECK(AddonSystem::IsOwnFeaturePack("D:\\Game\\ASSETS\\MODS\\@op_rifles\\addons\\op_rifles.pbo"));
    // the player's own Mods folder, a mod naming itself like ours, and anything else: not ours
    CHECK_FALSE(AddonSystem::IsOwnFeaturePack("D:\\Game\\Mods\\@OP_Rifles\\AddOns\\op_rifles.pbo"));
    CHECK_FALSE(AddonSystem::IsOwnFeaturePack("D:\\Game\\@CSLA\\AddOns\\op_rifles.pbo"));
    CHECK_FALSE(AddonSystem::IsOwnFeaturePack("D:\\Game\\AddOns\\op_rifles.pbo"));
    CHECK_FALSE(AddonSystem::IsOwnFeaturePack("D:\\Game\\assets\\Mods\\@Other\\AddOns\\x.pbo"));
    CHECK_FALSE(AddonSystem::IsOwnFeaturePack(""));
    CHECK_FALSE(AddonSystem::IsOwnFeaturePack(nullptr));
}

namespace
{
const char* const RetailWeapons = "class CfgWeapons {\n"
                                  "    access = 1;\n"
                                  "    class Riffle { model = \"riffle\"; };\n"
                                  "    class M16: Riffle { model = \"m16_proxy\"; optics = 1; };\n"
                                  "};\n";
const char* const RiflesPack = "class CfgWeapons {\n"
                               "    class M16 { model = \"\\op_rifles\\m16a2\"; optics3D = 1; };\n"
                               "};\n";

RString ModelOfM16(ParamFile& pf)
{
    const ParamEntry* weapons = pf.FindEntry("CfgWeapons");
    REQUIRE(weapons);
    const ParamEntry* m16 = weapons->FindEntry("M16");
    REQUIRE(m16);
    const ParamEntry* model = m16->FindEntry("model");
    REQUIRE(model);
    return model->GetValue();
}
} // namespace

TEST_CASE("ParamClass - a locked class changes only under a trusted update", "[paramfile][merge][access][trusted]")
{
    ParamFile retail;
    QIStream in(RetailWeapons, strlen(RetailWeapons));
    retail.Parse(in);
    ParamFile pack;
    QIStream packIn(RiflesPack, strlen(RiflesPack));
    pack.Parse(packIn);

    SECTION("any addon: the lock holds, the model stays the retail one")
    {
        ParamClass::SetTrustedUpdate(false);
        retail.Update(pack);
        CHECK(ModelOfM16(retail) == RString("m16_proxy"));
    }
    SECTION("the project's own pack: the model is replaced, and the next update is bound again")
    {
        ParamClass::SetTrustedUpdate(true);
        retail.Update(pack);
        ParamClass::SetTrustedUpdate(false);
        CHECK(ModelOfM16(retail) == RString("\\op_rifles\\m16a2"));

        const char* const later = "class CfgWeapons { class M16 { model = \"someone_else\"; }; };\n";
        ParamFile other;
        QIStream otherIn(later, strlen(later));
        other.Parse(otherIn);
        retail.Update(other);
        CHECK(ModelOfM16(retail) == RString("\\op_rifles\\m16a2"));
    }
}
