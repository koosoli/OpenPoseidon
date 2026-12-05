#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Game/Commands/GameStateExtEvents.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Network/NetworkScriptValueCodec.hpp>
#include <cmath>
#include <cstring>

namespace Poseidon
{
bool IsScriptEventMessage(RString name)
{
    return strncmp(name, ScriptEventPrefix, strlen(ScriptEventPrefix)) == 0;
}
void ReceiveScriptEvent(const GameState* state, RString name, GameValuePar payload)
{
    if (state && IsScriptEventMessage(name))
        state->DispatchScriptEvent((const char*)name + strlen(ScriptEventPrefix), payload);
}
} // namespace Poseidon

namespace
{
// Bound work before invoking the shared serializer, including cyclic arrays.
bool ValidatePayload(GameValuePar value, size_t& budget, int depth = 0)
{
    if (depth > 16 || budget < 16 || value.GetNil())
        return false;
    budget -= 16; // conservative allowance for type/length/reference metadata
    if (value.GetType() == GameScalar)
        return std::isfinite(static_cast<float>(value));
    if (value.GetType() == GameBool || value.GetType() == GameObject || value.GetType() == GameGroup)
        return true;
    if (value.GetType() == GameString)
    {
        const RString text = value;
        if (static_cast<size_t>(text.GetLength()) > budget)
            return false;
        budget -= text.GetLength();
        return true;
    }
    if (value.GetType() == GameArray)
    {
        const GameArrayType& array = value;
        if (array.Size() > 1024)
            return false;
        for (int i = 0; i < array.Size(); ++i)
            if (!ValidatePayload(array[i], budget, depth + 1))
                return false;
        return true;
    }
    return false;
}

// Deliberately narrower than remoteExec: explicit positive owner IDs, objects,
// groups, or flat lists of those. Empty lists target nobody, never everybody.
bool ValidateTarget(GameValuePar target, bool& local, int depth = 0)
{
    if (target.GetType() == GameScalar)
    {
        const float id = target;
        if (!std::isfinite(id) || id < 2 || id > 16777215 || std::floor(id) != id)
            return false;
        local = local || id == 2;
        return true;
    }
    if (target.GetType() == GameObject)
    {
        Object* object = static_cast<GameDataObject*>(target.GetData())->GetObject();
        if (!object)
            return false;
        local = local || object->IsLocal();
        return true;
    }
    if (target.GetType() == GameGroup)
    {
        AIGroup* group = static_cast<GameDataGroup*>(target.GetData())->GetGroup();
        if (!group)
            return false;
        local = local || group->IsLocal();
        return true;
    }
    if (target.GetType() == GameArray && depth == 0)
    {
        const GameArrayType& targets = target;
        if (targets.Size() > 128)
            return false;
        for (int i = 0; i < targets.Size(); ++i)
            if (!ValidateTarget(targets[i], local, depth + 1))
                return false;
        return true;
    }
    return false;
}
GameValue Raise(const GameState* state, GameValuePar input, int scope)
{
    const GameArrayType& args = input;
    if (args.Size() != (scope == 3 ? 3 : 2) || args[0].GetType() != GameString)
        return GameValue(false);
    const RString name = args[0];
    if (!Poseidon::ScriptEventRegistry::ValidName((const char*)name))
        return GameValue(false);
    bool local = true;
    if (scope == 3)
    {
        local = false;
        if (!ValidateTarget(args[2], local))
            return GameValue(false);
    }
    if (scope == 0 || !Poseidon::GWorld || Poseidon::GWorld->GetMode() != Poseidon::GModeNetware)
        return GameValue(!local || state->DispatchScriptEvent(name, args[1]));

    Poseidon::RemoteExecTargetSelector selector;
    if (scope == 3)
    {
        if (!Poseidon::BuildRemoteExecTargetSelector(selector, args[2]))
            return GameValue(false);
    }
    else
    {
        selector.kind = Poseidon::RemoteExecTargetKind::Scalar;
        selector.scalar = scope == 2 ? 2 : 0;
    }
    AutoArray<char> payload, targets;
    if (!Poseidon::EncodeScriptEventPayload(payload, args[1]) ||
        !Poseidon::EncodeRemoteExecTargetSelector(targets, selector))
        return GameValue(false);
    // Server resolves recipients and echoes to the sender if appropriate; no eager
    // local dispatch, so a hosted server and global sender never fire twice.
    return GameValue(
        GetNetworkManager().RemoteExec(RString(Poseidon::ScriptEventPrefix) + name, payload,
                                       selector.kind == Poseidon::RemoteExecTargetKind::Scalar ? selector.scalar : -2,
                                       targets, false, RString(), true));
}
} // namespace

bool Poseidon::EncodeScriptEventPayload(AutoArray<char>& output, GameValuePar payload)
{
    output.Clear();
    size_t budget = 65536;
    return ValidatePayload(payload, budget) && EncodeScriptValue(output, payload);
}

GameValue OpAddEventHandler(const GameState* state, GameValuePar input)
{
    const GameArrayType& args = input;
    if (args.Size() != 2 || args[0].GetType() != GameString || args[1].GetType() != GameString)
        return GameValue(-1.0f);
    return GameValue(
        static_cast<float>(state->ScriptEvents().Add((const char*)(RString)args[0], (const char*)(RString)args[1])));
}
GameValue OpRemoveEventHandler(const GameState* state, GameValuePar input)
{
    const GameArrayType& args = input;
    if (args.Size() != 2 || args[0].GetType() != GameString || args[1].GetType() != GameScalar)
        return GameValue(false);
    const float id = args[1];
    if (!std::isfinite(id) || id < 0 || id > 16777215 || std::floor(id) != id)
        return GameValue(false);
    return GameValue(state->ScriptEvents().Remove((const char*)(RString)args[0], static_cast<int>(id)));
}
GameValue OpLocalEvent(const GameState* s, GameValuePar a)
{
    return Raise(s, a, 0);
}
GameValue OpGlobalEvent(const GameState* s, GameValuePar a)
{
    return Raise(s, a, 1);
}
GameValue OpServerEvent(const GameState* s, GameValuePar a)
{
    return Raise(s, a, 2);
}
GameValue OpTargetEvent(const GameState* s, GameValuePar a)
{
    return Raise(s, a, 3);
}
