// SPDX-License-Identifier: GPL-3.0-or-later
// Where a side's supplies go, by cause, included by ConquestReferee.cpp inside its anonymous namespace (owner,
// 2026-10-28: "why am I losing supplies even if I do not build something? Those costs need to be transparent to the
// commander"). Every change to the side's pool at the HQ that is not income is written down; the top bar's supplies
// show the last five minutes of it, cause by cause, under the pointer.

enum class Cost
{
    Production, // squads and structures, paid as their clocks run (and cancellations back)
    Support,    // mortars, air strikes, the naval guns, paradrops, a new warship
    Trucks,     // supply trucks loading at the HQ for the bases
    Taxi,       // helicopter lifts for squads far from where they go
    Aid,        // the aid station treating the wounded
    Arsenal,    // gear taken from the HQ's arsenal box
    Penalty,    // civilians killed
    Refund,     // a helicopter stood down, a structure with nowhere to stand
};
constexpr int CostKinds = 8;
constexpr float LedgerWindow = 300.0f; // seconds the commander sees

const char* CostName(Cost c)
{
    static const char* names[CostKinds] = {"Production", "Support fire and drops", "Moved to the bases by truck (still ours)", "Helicopter lifts",
                                           "Aid station", "Arsenal", "Civilian penalties", "Refunds"};
    return names[static_cast<int>(c)];
}

// `amount` of `side`'s pool, spent (below 0) or back (above 0), for `cause`.
void Ledger(Referee& r, int side, Cost cause, float amount)
{
    if (side < 0 || side >= MaxSides || amount == 0.0f)
        return;
    auto& book = r.ledger[side];
    const float now = Now();
    book.push_back({now, static_cast<int>(cause), amount});
    while (!book.empty() && now - book.front().at > LedgerWindow)
        book.erase(book.begin());
}

// The same, when `budget` is the side's pool (a base's own stock is not the commander's purse).
void LedgerIfPool(Referee& r, int side, const float& budget, Cost cause, float amount)
{
    if (side >= 0 && side < MaxSides && &budget == &r.war.pool[side])
        Ledger(r, side, cause, amount);
}
