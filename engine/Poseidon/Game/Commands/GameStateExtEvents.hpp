#pragma once
#include <Evaluator/express.hpp>

GameValue OpAddEventHandler(const GameState*, GameValuePar);
GameValue OpRemoveEventHandler(const GameState*, GameValuePar);
GameValue OpLocalEvent(const GameState*, GameValuePar);
GameValue OpGlobalEvent(const GameState*, GameValuePar);
GameValue OpServerEvent(const GameState*, GameValuePar);
GameValue OpTargetEvent(const GameState*, GameValuePar);

namespace Poseidon
{
inline constexpr const char* ScriptEventPrefix = "op_event_";
bool IsScriptEventMessage(RString name);
bool EncodeScriptEventPayload(AutoArray<char>& output, GameValuePar payload);
// Reserved network names never fall through to executable script identifiers.
void ReceiveScriptEvent(const GameState* state, RString name, GameValuePar payload);
} // namespace Poseidon
