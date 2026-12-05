#pragma once
// Per-weapon animation sets and the magazine bone: the pure rules, with no engine state, so they are unit-tested
// (tests/unit/engine/Poseidon/World/Entities/Infantry/test_man_anim_sets.cpp).
//
// Ported from VBS1 Remastered (GPLv3, "M16A4 animations: per-weapon animation sets and a reload that carries the
// magazine", c902a20). Its engine mechanisms, as they are here:
//
//   CfgVBS1RAnimSets >> <set> >> replace[] = {"stock.rtm", "weapon.rtm", ...}
//     A weapon whose class says vbs1rAnimSet = "<set>" replaces the stock RTM of every move that plays one of the
//     listed files, while the weapon is the soldier's primary weapon. A move the set does not list stays stock, so
//     a set may replace only the reload.
//
//   Bone "vbs1r_mag", model entry vbs1rMagModel
//     A reload RTM may animate a bone named vbs1r_mag. While the animation has it somewhere other than the weapon's
//     magazine well, the weapon model's "magazine" section is hidden and vbs1rMagModel is drawn on the bone, so the
//     magazine leaves the rifle in the soldier's hand, falls, or comes out of the pouch.
//
// Nothing here changes a weapon that declares neither entry.

#include <cctype>
#include <string>
#include <type_traits>
#include <vector>

namespace Poseidon
{
namespace ManAnimSets
{

// a path as the set compares it: lower case, '/' -> '\', no leading separator
inline std::string NormalizeAnimPath(const char* path)
{
    std::string s = path ? path : "";
    for (char& c : s)
    {
        c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    size_t first = 0;
    while (first < s.size() && s[first] == '\\')
    {
        first++;
    }
    return s.substr(first);
}

inline std::string AnimFileName(const std::string& normalized)
{
    const size_t slash = normalized.find_last_of('\\');
    return slash == std::string::npos ? normalized : normalized.substr(slash + 1);
}

struct Replacement
{
    std::string from; // normalised
    std::string to;   // as written (the animation bank normalises it itself)
};

// replace[] is a flat list of pairs; an odd tail and a pair with an empty side are ignored
inline std::vector<Replacement> ParseReplacements(const std::vector<std::string>& flat)
{
    std::vector<Replacement> out;
    for (size_t k = 0; k + 1 < flat.size(); k += 2)
    {
        if (flat[k].empty() || flat[k + 1].empty())
        {
            continue;
        }
        out.push_back({NormalizeAnimPath(flat[k].c_str()), flat[k + 1]});
    }
    return out;
}

// the file `stockFile` (a move's animation as the bank names it) is replaced by: the first pair that names it,
// by full path or - when the pair names a bare file - by file name; nullptr = stock
inline const Replacement* FindReplacement(const std::vector<Replacement>& set, const char* stockFile)
{
    const std::string file = NormalizeAnimPath(stockFile);
    if (file.empty())
    {
        return nullptr;
    }
    for (const Replacement& r : set)
    {
        if (r.from == file)
        {
            return &r;
        }
        if (r.from.find('\\') == std::string::npos && r.from == AnimFileName(file))
        {
            return &r;
        }
    }
    return nullptr;
}

// ---- the magazine bone -------------------------------------------------------------------------------------------

enum class MagBoneState
{
    Absent, // the animation has no such bone (it reads as identity): the model's own magazine stays
    InWell, // the bone sits where the weapon bone does: the magazine is in the rifle
    Gone,   // the bone is squashed to nothing: no magazine anywhere (between the pouch and the well)
    Out,    // the bone has the magazine somewhere of its own: drawn there
};

// `bone` and `gun` are the pose matrices of the magazine bone and of the weapon bone ("zbran"), model space
template <class M> MagBoneState ClassifyMagazineBone(const M& bone, const M& gun)
{
    const auto diff = [](const M& a, const M& b)
    {
        return (a.DirectionAside() - b.DirectionAside()).SquareSize() + (a.DirectionUp() - b.DirectionUp()).SquareSize() +
               (a.Direction() - b.Direction()).SquareSize() + (a.Position() - b.Position()).SquareSize();
    };
    using V = std::decay_t<decltype(bone.Position())>;
    const float fromIdentity = (bone.DirectionAside() - V(1, 0, 0)).SquareSize() + (bone.DirectionUp() - V(0, 1, 0)).SquareSize() +
                               (bone.Direction() - V(0, 0, 1)).SquareSize() + bone.Position().SquareSize();
    if (fromIdentity < 1e-6f)
    {
        return MagBoneState::Absent;
    }
    if (diff(bone, gun) < 1e-6f)
    {
        return MagBoneState::InWell;
    }
    // the volume the bone's axes span: a magazine squashed to ~0 has none
    const float det = bone.DirectionAside() * bone.DirectionUp().CrossProduct(bone.Direction());
    return det > 0.1f ? MagBoneState::Out : MagBoneState::Gone;
}

struct MagazineDraw
{
    bool hideModelMagazine; // the weapon model's "magazine" section is not drawn
    bool drawLooseMagazine; // vbs1rMagModel is drawn on the bone
};

// the rule DrawProxies applies: nothing changes unless a reload animates, the weapon names a loose magazine model
// and the animation has the bone
inline MagazineDraw PlanMagazineDraw(bool reloadAnimating, bool haveLooseModel, MagBoneState state)
{
    if (!reloadAnimating || !haveLooseModel)
    {
        return {false, false};
    }
    switch (state)
    {
        case MagBoneState::Gone:
            return {true, false};
        case MagBoneState::Out:
            return {true, true};
        default:
            return {false, false};
    }
}

} // namespace ManAnimSets
} // namespace Poseidon
