#pragma once
// LOCAL-SHADOW-STABLE (licht-aa plan 18.11., phase 4.1): which of this frame's lights own a local
// shadow view, and in which slot -- chosen so it does not jump.
//
// Until now the first lights in score order took the slots, slot 0 upward. The score is a
// distance/brightness rank around the camera, so on a walk past a row of tunnel lamps two lamps
// swapped rank every few metres: their views swapped slots (each slot's depth cache missed), and a
// lamp at the edge of the budget dropped its shadow and got it back frame to frame.
//
// Two rules fix both, and change nothing while the set of lights is stable anyway:
//   * Hysteresis on membership: a light that owned a view last frame keeps it while it is still
//     among the first `wanted + margin` candidates. A newcomer only gets a view when there is room.
//   * Stable order: kept lights are laid out in last frame's order, newcomers after them. The
//     views of lights that stay never move; only a light that LEAVES shifts the ones behind it.
//
// Lights carry no identity across frames, so "the same light" is the nearest light of the same
// kind (spot/point) within `matchRadius` of where an owner was last frame. Header-only and free
// of engine types, so the unit test can drive it directly.

#include <algorithm>
#include <vector>

namespace Poseidon::LocalShadowSlots
{
struct Candidate
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
    bool spot = true; //!< a spot spends one view, a point light six (its cube)
};

struct Owner
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
    bool spot = true;
};

struct Settings
{
    int wantedLights = 0;   //!< LocalShadowSettings::maxLights
    int maxViews = 24;      //!< kMaxLocalShadows
    int margin = 4;         //!< hysteresis: ranks beyond `wantedLights` an owner may slip and keep its view
    float matchRadius = 1.5f; //!< metres a light may move between two frames and still be "the same"
    bool stable = true;     //!< false = the old rule (score order, slot 0 upward), for A/B
    bool heroFirst = true;  //!< LIGHT-HERO on: the top-ranked spot is kept in view 0
};

struct Result
{
    std::vector<int> firstView; //!< per candidate: its first view, or -1 (no shadow)
    int viewsUsed = 0;
    int lightsKept = 0;   //!< owners from last frame that kept their view
    int lightsAdded = 0;  //!< lights that got a view they did not have
    int lightsDropped = 0; //!< last frame's owners that lost theirs
    //! Light positions in slot order whose light is not the one that held that position last
    //! frame (any rule): the "a tile changed owner" count the phase-4.1 log reports.
    int ownerChanges = 0;
};

inline int ViewsFor(bool spot)
{
    return spot ? 1 : 6;
}

//! `owners` is last frame's list in slot order; it is replaced by this frame's.
inline Result Choose(const Candidate* cand, int n, const Settings& s, std::vector<Owner>& owners)
{
    Result r;
    r.firstView.assign(static_cast<size_t>(std::max(n, 0)), -1);
    const int wanted = std::max(s.wantedLights, 0);
    std::vector<int> chosen; // candidate indices, in slot order
    chosen.reserve(static_cast<size_t>(wanted));
    int views = 0;
    auto tryTake = [&](int i)
    {
        const int need = ViewsFor(cand[i].spot);
        if (static_cast<int>(chosen.size()) >= wanted || views + need > s.maxViews)
            return false;
        chosen.push_back(i);
        views += need;
        return true;
    };

    std::vector<char> taken(static_cast<size_t>(std::max(n, 0)), 0);
    // Slot order as a list of candidate indices; -1-kind marks a HOLE a light left behind
    // (kHoleSpot / kHolePoint), which a newcomer of the same kind may fill so nobody behind it moves.
    constexpr int kHoleSpot = -2, kHolePoint = -3;
    std::vector<int> order;
    if (s.stable && !owners.empty())
    {
        // Last frame's owners, in their old slot order, each matched to the nearest unclaimed
        // candidate of its kind within the hysteresis band.
        const int band = std::min(n, wanted + std::max(s.margin, 0));
        const float r2 = s.matchRadius * s.matchRadius;
        for (const Owner& o : owners)
        {
            int best = -1;
            float bestD = r2;
            for (int i = 0; i < band; ++i)
            {
                if (taken[static_cast<size_t>(i)] || cand[i].spot != o.spot)
                    continue;
                const float dx = cand[i].x - o.x, dy = cand[i].y - o.y, dz = cand[i].z - o.z;
                const float d = dx * dx + dy * dy + dz * dz;
                if (d <= bestD)
                {
                    bestD = d;
                    best = i;
                }
            }
            if (best >= 0 && tryTake(best))
            {
                taken[static_cast<size_t>(best)] = 1;
                order.push_back(best);
                ++r.lightsKept;
            }
            else
            {
                order.push_back(o.spot ? kHoleSpot : kHolePoint);
                ++r.lightsDropped;
            }
        }
    }
    else
    {
        r.lightsDropped = static_cast<int>(owners.size());
    }
    // Newcomers in score order -- for the old rule, everybody. A newcomer first takes a hole of
    // its own kind (same view count), else goes to the end.
    for (int i = 0; i < n; ++i)
    {
        if (taken[static_cast<size_t>(i)])
            continue;
        if (!tryTake(i))
            continue;
        taken[static_cast<size_t>(i)] = 1;
        ++r.lightsAdded;
        const int hole = cand[i].spot ? kHoleSpot : kHolePoint;
        auto it = std::find(order.begin(), order.end(), hole);
        if (it != order.end())
            *it = i;
        else
            order.push_back(i);
    }
    // Holes nobody filled close up (the lights behind them move down).
    order.erase(std::remove_if(order.begin(), order.end(), [](int v) { return v < 0; }), order.end());
    // LIGHT-HERO: view 0 gets the fine tile when it is a spot, and it was meant for the light that
    // matters most (the top-ranked one: the flashlight in the player's hand). Keep that: when the
    // top candidate is a chosen spot and view 0 holds another spot, the two swap (same view count,
    // so nobody else moves).
    if (s.stable && s.heroFirst && n > 0 && cand[0].spot && !order.empty() && order[0] != 0 && cand[order[0]].spot)
    {
        auto it = std::find(order.begin(), order.end(), 0);
        if (it != order.end())
            std::iter_swap(order.begin(), it);
    }
    chosen = order;

    std::vector<Owner> next;
    next.reserve(chosen.size());
    const float r2 = s.matchRadius * s.matchRadius;
    int first = 0;
    for (size_t k = 0; k < chosen.size(); ++k)
    {
        const Candidate& c = cand[chosen[k]];
        r.firstView[static_cast<size_t>(chosen[k])] = first;
        bool same = false;
        if (k < owners.size() && owners[k].spot == c.spot)
        {
            const float dx = c.x - owners[k].x, dy = c.y - owners[k].y, dz = c.z - owners[k].z;
            same = dx * dx + dy * dy + dz * dz <= r2;
        }
        if (!same)
            ++r.ownerChanges;
        next.push_back({c.x, c.y, c.z, c.spot});
        first += ViewsFor(c.spot);
    }
    r.viewsUsed = first;
    if (!s.stable)
    {
        // The old rule has no notion of "kept": count it the same way so the A/B log compares.
        r.lightsAdded = static_cast<int>(chosen.size());
    }
    owners = std::move(next);
    return r;
}
} // namespace Poseidon::LocalShadowSlots
