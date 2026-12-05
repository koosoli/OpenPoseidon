#pragma once

// Two switches for the AI-path comparison of R1 Showcase_Infantry (Stratis): the Arma 3 medic needs ~39 s to the
// wounded in the original and 106 s here (OP_A2_COSTLOG diagnosis, 2026-11-23). Measured 2026-12-02: the forest
// switch alone brings it to 51 s (arrival 68 s, original 66 s), so it is ON for Arma 3 worlds unless OP_A2_FOREST_OUTER=0
// (LandSave.cpp); Arma 2 worlds and the bush factor stay off unless set.
//
//   OP_A2_FOREST_OUTER=1 -- an OPRW world's forest bit is carried into forestOuter (LoadOprwModern). Without it a
//                           cell that is Full and forest in the world file reaches the engine as Full without
//                           forestOuter, which Soldier::GetCost closes to soldiers, so the strategic plan goes round
//                           the wood; with it the cell is open and costs the forest factor (SoldierForestPenalty)
//                           instead of the object factor.
//   OP_A2_BUSH_COST=<f>  -- on an OPRW (Arma 2/3) world only, a passable bush item (OITSpaceBush) costs a soldier f
//                           times open ground instead of 2. f is read as a number in [1, 2] ("1", "1.2", also "1,2");
//                           anything else, or no variable, keeps 2. A CWA/OFP world always keeps 2. The operative
//                           path's cost per metre is what Path::SpeedAtCost turns into the wanted speed, so at 2 a run
//                           through scrub was halved to under the run threshold and the soldier walked.
//
// The pure parts (the translation of one geography cell, the bush factor) are separate from the environment reads so a
// unit test can pin both settings.

#include <Poseidon/AI/Path/AITypes.hpp>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace Poseidon::ArmaPath
{

inline bool EnvOn(const char* name)
{
    const char* e = std::getenv(name);
    return e && *e == '1';
}

inline bool ForestOuterEnabled()
{
    static const bool on = EnvOn("OP_A2_FOREST_OUTER");
    return on;
}

/// OP_A2_FOREST_OUTER as set: 1 ("1"), 0 (any other value, "0" in practice), -1 when unset. Unset, an Arma 3 world
/// carries the forest bit (LoadOprwModern, 2026-12-02: R1's medic reached the wounded at 68 s, the original at 66 s,
/// against 134 s without); an Arma 2 world does not, as nothing was measured there.
inline int ForestOuterSetting()
{
    static const int setting = [] {
        const char* e = std::getenv("OP_A2_FOREST_OUTER");
        return !e || !*e ? -1 : *e == '1' ? 1 : 0;
    }();
    return setting;
}

/// A value of OP_A2_BUSH_COST read as a number in [1, 2] (a decimal comma is read as a point). False for null, empty,
/// unparsable, trailing text or out of range.
inline bool TryParseBushCost(const char* value, float& factor)
{
    if (!value || !*value)
        return false;
    std::string text(value);
    for (char& c : text)
        if (c == ',')
            c = '.';
    char* end = nullptr;
    const double v = std::strtod(text.c_str(), &end);
    if (!end || end == text.c_str())
        return false;
    while (*end == ' ' || *end == '\t')
        ++end;
    if (*end != '\0' || !std::isfinite(v) || v < 1.0 || v > 2.0)
        return false;
    factor = static_cast<float>(v);
    return true;
}

/// The bush factor a value of OP_A2_BUSH_COST asks for; 2 (the default) when it is not a number in [1, 2].
inline float ParseBushCost(const char* value)
{
    float factor = 2.0f;
    return TryParseBushCost(value, factor) ? factor : 2.0f;
}

/// OP_A2_BUSH_COST as read once from the environment (2 when unset or invalid).
inline float BushCostSetting()
{
    static const float factor = ParseBushCost(std::getenv("OP_A2_BUSH_COST"));
    return factor;
}

/// Whether the variable is set at all (for the log line; an invalid value is set but gives 2).
inline const char* BushCostRaw()
{
    const char* e = std::getenv("OP_A2_BUSH_COST");
    return e ? e : "";
}

/// Whether the world loaded now is an OPRW (Arma 2/3) world: set by Landscape::LoadOprwModern, cleared at the start
/// of every world load (Landscape::LoadData). Read on the main thread by Soldier::GetTypeCost.
inline bool& CurrentWorldIsOprwFlag()
{
    static bool oprw = false;
    return oprw;
}
inline void SetCurrentWorldIsOprw(bool oprw) { CurrentWorldIsOprwFlag() = oprw; }
inline bool CurrentWorldIsOprw() { return CurrentWorldIsOprwFlag(); }

/// One OPRW (Arma 2/3) geography cell in the engine's layout, given its decoded fields. `carryForest` puts the world's
/// forest bit into forestOuter (OP_A2_FOREST_OUTER); off, the cell is exactly what LoadOprwModern always made.
inline GeographyInfo TranslateOprwGeography(unsigned maxWaterDepth, bool full, bool forest, bool road,
                                            unsigned objects, unsigned hardObjects, unsigned gradient, bool carryForest)
{
    GeographyInfo info;
    info.packed = 0;
    info.u.waterDepth = maxWaterDepth;
    info.u.full = full ? 1 : 0;
    info.u.road = road ? 1 : 0;
    info.u.howManyObjects = objects;
    info.u.howManyHardObjects = hardObjects;
    info.u.gradient = gradient;
    if (carryForest && forest)
        info.u.forestOuter = 1;
    return info;
}

/// What a passable bush item (OITSpaceBush) costs a soldier relative to open ground: the OP_A2_BUSH_COST factor
/// (`setting`, already parsed, 2 when unset) on an OPRW world, always 2 on a CWA/OFP world.
inline float SoldierBushTypeCost(float setting, bool worldIsOprw)
{
    if (!worldIsOprw || !(setting >= 1.0f && setting <= 2.0f))
        return 2.0f;
    return setting;
}

} // namespace Poseidon::ArmaPath
