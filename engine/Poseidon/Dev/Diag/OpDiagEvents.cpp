// OpDiag: the engine-side event log (Claude, 24 Nov 2026; debug-tool idea 7 of the ofp-knowledge list - Dec "Go").
//
// Every unit's script events - Killed, Hit, GetIn, GetOut, Fired (with its projectile), IncomingMissile, Dammaged,
// AnimChanged, Impact, Engine, Gear, Fuel, Init - written to events.jsonl as "eh" lines, with no script handler on
// any unit: the community's per-unit addEventHandler boilerplate and its nearestObject-[shooter, ammo] guesses, done
// by the engine. EntityAI::IsEventHandler says yes to a wanted event, so its arguments are built as for a handler,
// and EntityAI::OnEvent writes them here before it runs whatever handlers there are.
//   diag_events {on: true, kinds: "Fired,Hit,Killed"}   (no kinds: all but AnimChanged; "all": AnimChanged too)
// Off by default (AnimChanged alone is many a second). Needs --diag.

#if POSEIDON_DIAG
#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <Poseidon/AI/EntityAIType.hpp> // (ENTITY_EVENT_ENUM: the names)
#include <string>

namespace Poseidon::Dev::OpDiag
{
namespace
{
bool s_on = false;
unsigned s_kinds = 0; // a bit per EntityEvent (13 of them)
#define OM_EV_NAME(type, prefix, name) #name,
const char* const kNames[] = {ENTITY_EVENT_ENUM(EntityEvent, EE, OM_EV_NAME)};
#undef OM_EV_NAME
constexpr int kCount = static_cast<int>(sizeof(kNames) / sizeof(kNames[0]));
} // namespace

const char* EntityEventName(int event)
{
    return event >= 0 && event < kCount ? kNames[event] : "?";
}

bool EntityEventsWanted(int event)
{
    return s_on && event >= 0 && event < 32 && (s_kinds & (1u << event)) && Enabled();
}

void LogEntityEvent(const Object* who, const char* name, const char* args)
{
    Ev e("eh");
    e.Obj("unit", who).Str("event", name ? name : "?").Str("args", args ? args : "");
}

void SetEntityEvents(bool on, const char* kinds)
{
    const char* const* names = kNames;
    const int count = kCount;
    s_on = on;
    s_kinds = 0;
    const std::string k = kinds ? kinds : "";
    for (int i = 0; i < count && i < 32; i++)
    {
        const std::string n = names[i];
        const bool all = k == "all";
        const bool listed = !k.empty() && ("," + k + ",").find("," + n + ",") != std::string::npos;
        if (all || listed || (k.empty() && n != "AnimChanged"))
            s_kinds |= 1u << i;
    }
}

} // namespace Poseidon::Dev::OpDiag
#endif
