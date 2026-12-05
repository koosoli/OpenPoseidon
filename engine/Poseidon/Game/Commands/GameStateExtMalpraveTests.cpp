// Test commands from Open Malprave (open-malprave 86b60ef1f, Game/Commands/GameStateExtTestAudio.cpp): the ones that
// read only what Open Poseidon has too - camera / view, units, weapons, turrets, shots, models, textures, roads, lamps,
// frame stats, visibility. Imported 2026-11-30 (DIAG-MP-05); each keeps Open Malprave's own description.

#include <Poseidon/Dev/Diag/CpuSampler.hpp>
#include <Evaluator/express.hpp>
#include <string>
#include <Poseidon/World/World.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/UI/UITestEngine.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/UI/DisplayUI.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Scene/ObjectClasses.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Network/NetworkCustomAssets.hpp>
#include <Poseidon/Network/NetworkImpl.hpp>
#include <Poseidon/Core/PlayerMuteIgnore.hpp>
#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/Input/KeyInput.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Input/MouseState.hpp>
#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Dev/Debug/SoundOverlay.hpp>
#include <Poseidon/Audio/Voice/VonCapture.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/UI/Settings/GameSettingsConfig.hpp>
#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/IO/Filesystem/Utf8Paths.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Camera/CamEffects.hpp>
#include <Poseidon/Graphics/Cursor/ICursorOverlay.hpp>
#include <Poseidon/UI/Map/UIMap.hpp>
#include <Poseidon/Graphics/Rendering/Draw/FontMapping.hpp>
#include <Poseidon/Dev/Debug/DebugOverlay.hpp>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <string_view>
#include <system_error>
#include <vector>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Common/Win.h>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Strings/StrFormat.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/platform.hpp>
#include <Poseidon/Core/Game/GameLoop.hpp>
#include <Poseidon/Dev/Debug/DebugCheats.hpp>
#include <Poseidon/Dev/Debug/DebugCommands.hpp>
#include <Poseidon/UI/Settings/AspectRatio.hpp>
#include <Poseidon/UI/Settings/PresentationRects.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Foundation/Modules/Modules.hpp>

using namespace Poseidon;
using namespace Poseidon::Dev;

/// triAimAt unit: the player's aim (the cursor's way) at that unit's chest (1.3 m over its feet) - for tests that look
/// through a sight at something.  -> its way's height in degrees

bool DiagToolsRefusedInMp(); // GameStateExtDebugTools.cpp: no test tools in multiplayer

GameValue TriAimAt(const GameState*, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const Object* target = GetObject(arg);
    if (!GWorld || !GWorld->UI() || !GWorld->CameraOn() || !target)
        return GameValue(0.0f);
    Vector3 dir = target->Position() + VUp * 1.3f - GWorld->CameraOn()->CameraPosition();
    if (dir.SquareSize() < 1e-6f)
        return GameValue(0.0f);
    dir.Normalize();
    GWorld->UI()->SetCursorDirection(dir);
    return GameValue(asinf(dir.Y()) * (180.0f / H_PI));
}

/// triAimInfo <unit> -> [degrees its weapon points to the right of the way it faces, degrees
/// up, the muzzle's place in its model x, y, z (metres), its eye's x, y, z], [] without a weapon in hand.  Asked
/// again and again while it moves: how much the move throws the weapon about.
GameValue TriAimInfo(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const EntityAI* unit = dyn_cast<EntityAI>(GetObject(arg));
    const int weapon = unit ? unit->SelectedWeapon() : -1;
    if (weapon >= 0)
    {
        const Vector3 dir = unit->DirectionWorldToModel(unit->GetWeaponDirection(weapon));
        const Vector3 muzzle = unit->GetWeaponPoint(weapon);
        const float deg = 180 / H_PI;
        array.Add(GameValue(atan2(dir.X(), dir.Z()) * deg));
        array.Add(GameValue(atan2(dir.Y(), sqrt(Square(dir.X()) + Square(dir.Z()))) * deg));
        array.Add(GameValue(muzzle.X()));
        array.Add(GameValue(muzzle.Y()));
        array.Add(GameValue(muzzle.Z()));
        // (and where its eye is, in the same space: what the weapon is seen from)
        const Vector3 eye = unit->PositionWorldToModel(unit->CameraPosition());
        array.Add(GameValue(eye.X()));
        array.Add(GameValue(eye.Y()));
        array.Add(GameValue(eye.Z()));
    }
    return value;
}

/// triArmor <object> -> string "armor A mass M dammage D": the config armour of what it is (EntityAI type, else
/// the shape), its mass in kg and its total damage - what a melee blow's hull hit is divided by, what a
/// meleeMass shove is set against, and what CfgUndead >> crewBreakIn / breakInMaxArmor read (Melee.cpp BrokenIn).
GameValue TriArmor(const GameState* /*state*/, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    Object* obj = GetObject(arg);
    if (!obj) return GameValue(RString("FAIL:null"));
    char buf[128];
    snprintf(buf, sizeof(buf), "armor %.1f mass %.0f dammage %.3f", obj->GetArmor(), obj->GetMass(),
             obj->GetTotalDammage());
    return GameValue(RString(buf));
}

/// triAudioPlaying -> ["name|3D or 2D|volume|metres from the listener", ...]: every wave that
/// is sounding at this moment.
GameValue TriAudioPlaying(const GameState* state)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    if (GSoundsys)
    {
        // (Open Poseidon: from the sound overlay's list, IAudioSystem::DiagSounds; "volume" is its level there)
        std::vector<IAudioSystem::DiagSound> list;
        Vector3 listener = VZero;
        GSoundsys->DiagSounds(list, listener);
        for (const IAudioSystem::DiagSound& s : list)
        {
            char line[512];
            snprintf(line, sizeof(line), "%s|%s|%.3f|%.1f", (const char*)s.name, s.is3D ? "3D" : "2D", s.peak,
                     s.is3D ? (s.pos - listener).Size() : 0.0f);
            array.Add(GameValue(RString(line)));
        }
    }
    return value;
}

/// triAudioPeaks -> ["file|peak dB", ...]: what each voice put into the mix in its last block, after its distance and
/// gain (the G2 overlay's figures) - a sound's real loudness at the listener, where triAudioPlaying gives its volume
/// setting (24 Nov 2026, the S3 distance test)
GameValue TriAudioPeaks(const GameState* state)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    if (GSoundsys)
    {
        std::vector<IAudioSystem::DiagSound> list;
        Vector3 listener = VZero;
        GSoundsys->DiagSounds(list, listener);
        for (const auto& s : list)
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "%s|%.1f", (const char*)s.name,
                     s.peak > 1e-6f ? 20.0f * std::log10(s.peak) : -120.0f);
            array.Add(GameValue(RString(buf)));
        }
    }
    return value;
}

/// triCamera -> "x y z dx dy dz": the scene camera as drawn this frame (after the firing shake), its position minus
/// the player's (so a man standing still gives a steady reading) and its view direction.
GameValue TriCamera(const GameState* /*state*/)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    if (!GScene || !GScene->GetCamera())
        return GameValue(RString("FAIL:no_camera"));
    const Camera& cam = *GScene->GetCamera();
    Vector3 p = cam.Position();
    if (GWorld && GWorld->PlayerOn())
        p -= GWorld->PlayerOn()->Position();
    const Vector3 d = cam.Direction();
    char buf[160];
    snprintf(buf, sizeof(buf), "%.4f %.4f %.4f %.5f %.5f %.5f", p.X(), p.Y(), p.Z(), d.X(), d.Y(), d.Z());
    return GameValue(RString(buf));
}

/// triCameraFov -> string: the view as drawn now - "left top: H x V degrees" (tangents of the half-angles, and the full
/// angles across and high).
GameValue TriCameraFov(const GameState* /*state*/)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const Camera* cam = GScene ? GScene->GetCamera() : nullptr;
    if (!cam)
        return GameValue(RString("FAIL:no_camera"));
    char text[96];
    std::snprintf(text, sizeof(text), "%.3f %.3f: %.1f x %.1f degrees", cam->Left(), cam->Top(),
                  2.0 * std::atan(cam->Left()) * 57.29578, 2.0 * std::atan(cam->Top()) * 57.29578);
    return GameValue(RString(text));
}

/// triCamAim vehicle -> [the camera's position x, y, z, its direction x, y, z, the selected weapon's direction x, y, z,
/// degrees between the two directions] - whether a gunner's view looks where his gun points (Dec: "Sights are not on
/// top of the barrels, match it to the aiming reticles").
GameValue TriCamAim(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const EntityAI* veh = dyn_cast<EntityAI>(GetObject(arg));
    const Camera* cam = GScene ? GScene->GetCamera() : nullptr;
    if (!veh || !cam)
        return value;
    const int weapon = veh->SelectedWeapon();
    const Vector3 p = cam->Position(), d = cam->Direction().Normalized();
    const Vector3 g = weapon >= 0 ? veh->GetWeaponDirection(weapon).Normalized() : VZero;
    for (float v : {p[0], p[1], p[2], d[0], d[1], d[2], g[0], g[1], g[2]})
        array.Add(GameValue(v));
    array.Add(GameValue(acosf(std::clamp(d.DotProduct(g), -1.0f, 1.0f)) * 57.29578f));
    return value;
}

/// triCloudlets -> how many smoke puffs (cloudlets) are alive in the world, and where the newest is
GameValue TriCloudlets(const GameState* /*state*/)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    if (!GWorld)
        return GameValue(RString("0"));
    const int n = GWorld->NCloudlets();
    const Entity* last = n > 0 ? GWorld->GetCloudlet(n - 1) : nullptr;
    char buf[160];
    if (last)
        snprintf(buf, sizeof buf, "%d at %.2f %.2f %.2f", n, last->Position().X(), last->Position().Y(), last->Position().Z());
    else
        snprintf(buf, sizeof buf, "%d", n);
    return GameValue(RString(buf));
}

/// triFindObjects ["part of a model's name", most] -> [[model, x, z, height above the ground, direction], ...] of the
/// island's own objects whose model name holds that (any case), over the whole island - to find a place by what
/// stands there (a harbour's cranes and piers for a scene).
GameValue TriFindObjects(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    if (arg.GetType() != GameArray || !GLandscape)
        return value;
    const GameArrayType& a = arg;
    if (a.Size() < 2 || a[0].GetType() != GameString)
        return value;
    RString want = a[0];
    want.Lower();
    const int most = toInt((GameScalarType)a[1]);
    int xMin, xMax, zMin, zMax;
    const Vector3 mid(51200, 0, 51200);
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, mid, mid, 51200.0f);
    for (int x = xMin; x <= xMax && out.Size() < most; x++)
        for (int z = zMin; z <= zMax && out.Size() < most; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size() && out.Size() < most; i++)
            {
                const Object* o = list[i];
                if (!o || !o->GetShape())
                    continue;
                RString name = o->GetShape()->Name();
                name.Lower();
                if (!strstr((const char*)name, (const char*)want))
                    continue;
                GameValue e = state->CreateGameValue(GameArray);
                GameArrayType& ea = e;
                Vector3Val p = o->Position();
                ea.Add(GameValue(name));
                ea.Add(GameValue(p.X()));
                ea.Add(GameValue(p.Z()));
                ea.Add(GameValue(p.Y() - GLandscape->SurfaceY(p.X(), p.Z())));
                ea.Add(GameValue(atan2f(o->Direction().X(), o->Direction().Z()) * 57.29578f));
                out.Add(e);
            }
        }
    return value;
}

/// triFireResult [vehicle, target] -> what its AI reckons of firing at that target (EntityAI::WhatFireResult, the
/// decision to fire or only watch), with what goes into it: [known to the group 0 / 1, possible 0 / 1, weapon,
/// damage, gain, cost, loan, in range (its first weapon) 0 .. 1, how far off the target's position is known (m), how
/// far it may be off for its ammunition (m), seconds since seen, distance (m), target speed (m/s)]
GameValue TriFireResult(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const GameArrayType& in = arg;
    if (in.Size() < 2)
        return value;
    EntityAI* unit = dyn_cast<EntityAI>(GetObject(in[0]));
    Object* of = GetObject(in[1]);
    AIUnit* brain = unit ? unit->CommanderUnit() : nullptr;
    AIGroup* group = brain ? brain->GetGroup() : nullptr;
    const Target* t = nullptr;
    if (group)
    {
        const TargetList& list = group->GetTargetList();
        for (int i = 0; i < list.Size(); i++)
            if (list[i] && list[i]->idExact == of)
                t = list[i];
    }
    array.Add(GameValue(t ? 1.0f : 0.0f));
    if (!t || !unit)
        return value;
    FireResult result;
    const bool possible = unit->WhatFireResult(result, *t, 60.0f);
    float timeToAim = 0;
    const float inRange = unit->NMagazineSlots() > 0 ? unit->FireInRange(0, timeToAim, *t) : 0;
    const WeaponModeType* mode = unit->NMagazineSlots() > 0 ? unit->GetWeaponMode(0) : nullptr;
    array.Add(GameValue(possible ? 1.0f : 0.0f));
    array.Add(GameValue(static_cast<float>(result.weapon)));
    array.Add(GameValue(result.dammage));
    array.Add(GameValue(result.gain));
    array.Add(GameValue(result.cost));
    array.Add(GameValue(result.loan));
    array.Add(GameValue(inRange));
    array.Add(GameValue(t->posError.Size()));
    array.Add(GameValue(mode && mode->_ammo ? mode->_ammo->indirectHitRange * 2 : -1.0f));
    array.Add(GameValue(Glob.time - t->lastSeen));
    array.Add(GameValue(unit->Position().Distance(t->position)));
    array.Add(GameValue(t->idExact ? t->idExact->Speed().Size() : -1.0f));
    // and the round's weight against it, as WhatShootResult has it: [hit, the target's armour, its size (m), the
    // damage one round does (under 0.004: not worth firing), its hit over its armour (under 0.1: not worth it)]
    const AmmoType* ammo = mode ? mode->_ammo.GetRef() : nullptr;
    LODShape* shape = t->type ? t->type->GetShape() : nullptr;
    const float radius = shape ? shape->GeometrySphere() : 3;
    const float invArmor = t->type ? t->type->GetInvArmor() : 0;
    array.Add(GameValue(ammo ? ammo->hit : -1.0f));
    array.Add(GameValue(invArmor > 0 ? 1 / invArmor : -1.0f));
    array.Add(GameValue(radius));
    array.Add(GameValue(ammo ? ammo->hit * ammo->hit * invArmor * (0.27f / radius) * (0.27f / radius) : -1.0f));
    array.Add(GameValue(ammo ? ammo->hit * invArmor : -1.0f));
    return value;
}

/// triGunner vehicle -> why its gun fires or not, as the gunner's own test has it (TransportCrew.cpp): [weapon,
/// target's class or "", watching only 0 / 1, loaded, aimed 0 .. 1, ready, fire enabled, seconds since the target was
/// seen, how far off its position is known (m), the target's distance (m), its speed (m/s)]
GameValue TriGunner(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    EntityAI* unit = dyn_cast<EntityAI>(GetObject(arg));
    if (!unit)
        return value;
    const int weapon = unit->SelectedWeapon();
    Target* t = unit->GetFireTarget();
    array.Add(GameValue(static_cast<float>(weapon)));
    array.Add(GameValue(RString(t && t->idExact ? (const char*)t->idExact->GetType()->GetName() : "")));
    array.Add(GameValue(unit->IsFirePrepare() ? 1.0f : 0.0f));
    array.Add(GameValue(weapon >= 0 && unit->GetWeaponLoaded(weapon) ? 1.0f : 0.0f));
    array.Add(GameValue(weapon >= 0 && t ? unit->GetAimed(weapon, t) : 0.0f));
    array.Add(GameValue(weapon >= 0 && t && unit->GetWeaponReady(weapon, t) ? 1.0f : 0.0f));
    array.Add(GameValue(t && unit->GetAIFireEnabled(t) ? 1.0f : 0.0f));
    array.Add(GameValue(t ? (Glob.time - t->lastSeen) : -1.0f));
    array.Add(GameValue(t ? t->posError.Size() : -1.0f));
    array.Add(GameValue(t && t->idExact ? unit->Position().Distance(t->idExact->Position()) : -1.0f));
    array.Add(GameValue(t && t->idExact ? t->idExact->Speed().Size() : -1.0f));
    return value;
}

/// triMapObject id -> the island's object with that id (a map house, a lamp), objNull when none - CWA's scripts have
/// no "pos nearestObject id" (22 Nov 2026, the doors save test)
GameValue TriMapObject(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    if (arg.GetType() != GameScalar || !GLandscape)
        return GameValueExt((Object*)nullptr);
    const int id = toInt((float)(GameScalarType)arg);
    return GameValueExt(GLandscape->GetObject(id));
}

/// triModelPoint [object, "name"] -> [x, y, z] of that point of its model's memory level, in
/// the model's space as the engine holds it; [] when the model has none of that name.
GameValue TriModelPoint(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const GameArrayType& in = arg;
    if (in.Size() == 2 && in[1].GetType() == GameString)
    {
        Object* obj = GetObject(in[0]);
        LODShape* shape = obj ? obj->GetShape() : nullptr;
        const RString name = in[1];
        if (shape && shape->MemoryPointExists(name))
        {
            const Vector3 point = shape->MemoryPoint(name);
            array.Add(GameValue(point.X()));
            array.Add(GameValue(point.Y()));
            array.Add(GameValue(point.Z()));
        }
    }
    return value;
}

/// triMoveName <man or vehicle> -> the name of the move (animation state) it is in now, "" when it has none.
/// For seeing from a test which animation plays when (a monster's attack, its spit, its death).
GameValue TriMoveName(const GameState* /*state*/, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const EntityAI* unit = dyn_cast<EntityAI>(GetObject(arg));
    return GameValue(unit ? unit->GetCurrentMove() : RString(""));
}

/// triNearestRoad [x, y] -> [x, y, direction in degrees] of the piece of road nearest that place of the map (within
/// 400 m), [] when there is none.  For pictures of a road.
GameValue TriNearestRoad(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    if (arg.GetType() != GameArray || !GLandscape)
        return value;
    const GameArrayType& a = arg;
    if (a.Size() < 2)
        return value;
    const Vector3 at((GameScalarType)a[0], 0, (GameScalarType)a[1]);
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, at, at, 400.0f);
    float best = FLT_MAX;
    const Object* road = nullptr;
    for (int x = xMin; x <= xMax; x++)
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                const Object* o = list[i];
                if (o->GetType() != Network)
                    continue;
                const float d = (o->Position() - at).SquareSizeXZ();
                if (d < best)
                {
                    best = d;
                    road = o;
                }
            }
        }
    if (road)
    {
        out.Add(GameValue(road->Position().X()));
        out.Add(GameValue(road->Position().Z()));
        out.Add(GameValue(std::atan2(road->Direction().X(), road->Direction().Z()) * (180.0f / 3.14159265f)));
    }
    return value;
}

/// triPosWorld <object> -> [x, north, height]: where the object really is - its height over the world's zero, not
/// over the surface under it as getPos gives (29 Nov 2026: an interior world's floors over floors - getPos says 0 on
/// the balcony and on the floor under it alike).  [] when not an object.
GameValue TriPosWorld(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    Object* obj = GetObject(arg);
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& a = v;
    if (!obj)
        return v;
    const Vector3 p = obj->Position();
    a.Add(GameValue((float)p.X()));
    a.Add(GameValue((float)p.Z()));
    a.Add(GameValue((float)p.Y()));
    return v;
}

/// triProxies man -> for each proxy of his finest level: "name | bone of its first point | shape drawn there or -";
/// then "handgun move <0/1> selected <0/1>" (the katana on the hand-gun proxy: ninja_make.py)
GameValue TriProxies(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const Man* man = dyn_cast<Man>(GetObject(arg));
    LODShape* lod = man ? man->GetShape() : nullptr;
    Shape* shape = lod ? lod->LevelOpaque(0) : nullptr;
    if (!shape)
        return value;
    const AnimationRTWeights& wgt = man->Type()->GetWeights()[0];
    for (int i = 0; i < shape->NProxies(); i++)
    {
        const ProxyObject& proxy = shape->Proxy(i);
        const NamedSelection& sel = shape->NamedSel(proxy.selection);
        const int bone = sel.Size() > 0 ? wgt[sel[0]][0].GetSel() : -1;
        LODShapeWithShadow* drawn = nullptr;
        Matrix4 t = MIdentity, inv = MIdentity;
        man->GetProxy(drawn, 0, t, inv, *man, i);
        array.Add(GameValue(RString(Format("%s | %d | %s", (const char*)proxy.name, bone,
                                           drawn ? (const char*)drawn->GetName() : "-"))));
    }
    array.Add(GameValue(RString(Format("handgun move %d selected %d", man->ShowHandGun() ? 1 : 0,
                                       man->IsHandGunSelected() ? 1 : 0))));
    return value;
}

/// triShapeInfo "part of a model's name" -> every loaded model whose name holds it, each level: resolution, vertices,
/// faces, whether it has its vertex buffer (a level without one is drawn by the old path, lit differently)
GameValue TriShapeInfo(const GameState* /*state*/, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    RString part = arg;
    std::string out;
    Shapes.ForEach(
        [&](LODShapeWithShadow& shape)
        {
            if (!strstr(shape.Name(), (const char*)part))
                return;
            out += shape.Name();
            out += ":";
            for (int l = 0; l < shape.NLevels(); l++)
            {
                const Shape* level = shape.Level(l);
                if (!level)
                    continue;
                char t[160];
                // (land: the level's clip hints - "keep" = every face keeps its height above the ground, so the
                // vertex shader bends it; "some" = only some faces, bent on the CPU as before)
                const int andLand = level->GetAndHints() & ClipLandMask;
                const int orLand = level->GetOrHints() & ClipLandMask;
                const char* land =
                    andLand == ClipLandKeep ? "keep" : (orLand & (ClipLandKeep | ClipLandOn)) ? "some" : "-";
                snprintf(t, sizeof(t), " [%g v%d f%d vb%d p%d land:%s(and %x or %x)", shape.Resolution(l),
                         level->NVertex(), level->NFaces(), level->GetVertexBuffer() ? 1 : 0, level->NProxies(), land,
                         andLand, orLand);
                out += t;
                // (collision-type levels - geometry, view, fire, resolutions 1e13 up: the share of faces facing away
                // from the level's middle, as the engine holds them - a stock model's are all out; a level written
                // with its faces in the wrong order is all in, and a man inside it is held there)
                if (shape.Resolution(l) >= 1e12f && level->NPos() > 0 && level->NFaces() > 0)
                {
                    Vector3 mid = VZero;
                    for (int i = 0; i < level->NPos(); i++)
                        mid += level->Pos(i);
                    mid = mid * (1.0f / level->NPos());
                    int outward = 0, faces = 0;
                    for (Offset o = level->BeginFaces(); o < level->EndFaces(); level->NextFace(o))
                    {
                        const Poly& f = level->Face(o);
                        if (f.N() < 3)
                            continue;
                        const Vector3 a0 = level->Pos(f.GetVertex(0)), a1 = level->Pos(f.GetVertex(1)),
                                      a2 = level->Pos(f.GetVertex(2));
                        const Vector3 n = (a1 - a0).CrossProduct(a2 - a0);
                        const Vector3 c = (a0 + a1 + a2) * (1.0f / 3);
                        faces++;
                        if (n * (c - mid) > 0)
                            outward++;
                    }
                    snprintf(t, sizeof(t), " out%d/%d", outward, faces);
                    out += t;
                }
                // (the first proxy: its model as loaded, or none)
                if (level->NProxies() > 0)
                {
                    const ProxyObject& proxy = level->Proxy(0);
                    const LODShapeWithShadow* ps = proxy.obj ? proxy.obj->GetShape() : nullptr;
                    out += " ";
                    out += ps ? ps->Name() : "(no model)";
                }
                out += "]";
            }
            out += "; ";
        });
    return GameValue(RString(out.c_str()));
}

/// triShots -> string: the shots in flight, " / " between - "<ammo class> L|R x,z,height speed" (L local, R a copy
/// of another machine's: for multiplayer tests); "none" when none.
GameValue TriShots(const GameState* /*state*/)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    std::string out;
    for (int i = 0; GWorld && i < GWorld->NFastVehicles(); i++)
    {
        Entity* e = GWorld->GetFastVehicle(i);
        if (!e || !e->GetNonAIType())
            continue;
        const Vector3 p = e->Position();
        char line[160];
        std::snprintf(line, sizeof(line), "%s%s %c %.0f,%.0f,%.1f %.0f", out.empty() ? "" : " / ",
                      (const char*)e->GetNonAIType()->GetName(), e->IsLocal() ? 'L' : 'R', p.X(), p.Z(), p.Y(),
                      e->Speed().Size());
        out += line;
    }
    return GameValue(RString(out.empty() ? "none" : out.c_str()));
}

/// triNearestLamp [x, y] -> [x, y, height of its light over the ground, lit 0 / 1, damage, lamps found, lamps lit, the lamp, its light's brightness now (-1 none)] of
/// the street lamp nearest that place of the map (within 600 m; a lit one before an unlit one), [] when there is none.  For looking at a lamp's
/// light at night.
/// triSurfaceY [x, z] -> [the ground's height there, the sea's level now] (metres; the ground under the sea is below
/// it) - to fit a scene of objects to the land.
GameValue TriSurfaceY(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    if (arg.GetType() != GameArray || !GLandscape)
        return value;
    const GameArrayType& a = arg;
    if (a.Size() < 2)
        return value;
    out.Add(GameValue(GLandscape->SurfaceY((GameScalarType)a[0], (GameScalarType)a[1])));
    out.Add(GameValue(GLandscape->GetSeaLevel()));
    return value;
}

/// triWeaponShape <unit> -> what the model of the weapon in its hands is, to fit another to it:
/// [least x, y, z, most x, y, z of the model, muzzle x, y, z, the way of the muzzle x, y, z,
/// "eye" point x, y, z] in the model's own space (metres); [] without a weapon with a model.
GameValue TriWeaponShape(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    const EntityAI* unit = dyn_cast<EntityAI>(GetObject(arg));
    const int weapon = unit ? unit->SelectedWeapon() : -1;
    if (weapon < 0)
        return value;
    const MagazineSlot& slot = unit->GetMagazineSlot(weapon);
    LODShape* model = slot._weapon ? slot._weapon->_model.GetRef() : nullptr;
    if (!model || !slot._muzzle)
        return value;
    const Vector3 lo = model->Min(), hi = model->Max();
    Vector3 eye = VZero;
    if (Shape* mem = model->MemoryLevel())
    {
        eye = mem->NamedPosition("eye");
    }
    for (const Vector3& v : {lo, hi, slot._muzzle->_muzzlePos, slot._muzzle->_muzzleDir, eye})
    {
        array.Add(GameValue(v.X()));
        array.Add(GameValue(v.Y()));
        array.Add(GameValue(v.Z()));
    }
    return value;
}

/// triSetFpsCap <n> -> nothing (frames a second the game paces itself to; 0 = no cap).
/// For tests: a slow machine is made by capping a quick one.
GameValue TriSetFpsCap(const GameState* /*state*/, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    Poseidon::gUserFpsCap = static_cast<int>(static_cast<float>(oper1));
    return GameValue();
}

/// triLodOf <object> -> [level the scene picks now, levels, metres from the camera, that level's resolution] (29 Nov
/// 2026, INTERIOR-WORLDS-PLAN step 10: measuring a level chunk's LOD switch distances; Scene::LevelFromDistance2 as
/// drawing asks it). [] when not an object or no camera
GameValue TriLodOf(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& a = v;
    // (an object, or a world object's id as the wrp numbers them: CWA has no nearestObject <id>)
    Object* obj = arg.GetType() == GameScalar && GLandscape
                      ? GLandscape->GetObject(static_cast<int>(static_cast<float>(arg)))
                      : GetObject(arg);
    if (!obj || !obj->GetShape() || !GScene || !GScene->GetCamera())
        return v;
    LODShape* shape = obj->GetShape();
    const Vector3 cam = GScene->GetCamera()->Position();
    const float d2 = obj->Position().Distance2(cam);
    const int level =
        GScene->LevelFromDistance2(shape, d2, obj->Scale(), obj->Direction(), GScene->GetCamera()->Direction());
    a.Add(GameValue((float)level));
    a.Add(GameValue((float)shape->NLevels()));
    a.Add(GameValue(sqrtf(d2)));
    a.Add(GameValue(level >= 0 && level < shape->NLevels() ? shape->Resolution(level) : -1.0f));
    return v;
}


// Called from GameStateExtTestAudio.cpp's INIT_MODULE (POSEIDON_DIAG builds) to pull this TU into the link;
// nothing else references it, so its INIT_MODULE would otherwise be dropped with it.
void EnsureGameStateExtMalpraveTestsLinked() {}

#if POSEIDON_DIAG // (integration) dev builds only, never registered in Release
INIT_MODULE(GameStateExtMalpraveTests, 3)
{
    GGameState.NewFunction(GameFunction(GameScalar, "triAimAt", TriAimAt, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "triAimInfo", TriAimInfo, GameObject));
    GGameState.NewFunction(GameFunction(GameString, "triArmor", TriArmor, GameObject));
    GGameState.NewNularOp(GameNular(GameArray, "triAudioPlaying", TriAudioPlaying));
    GGameState.NewNularOp(GameNular(GameArray, "triAudioPeaks", TriAudioPeaks));
    GGameState.NewNularOp(GameNular(GameString, "triCamera", TriCamera));
    GGameState.NewNularOp(GameNular(GameString, "triCameraFov", TriCameraFov));
    GGameState.NewFunction(GameFunction(GameArray, "triCamAim", TriCamAim, GameObject));
    GGameState.NewNularOp(GameNular(GameString, "triCloudlets", TriCloudlets));
    GGameState.NewFunction(GameFunction(GameArray, "triFindObjects", TriFindObjects, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "triFireResult", TriFireResult, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "triGunner", TriGunner, GameObject));
    GGameState.NewFunction(GameFunction(GameObject, "triMapObject", TriMapObject, GameScalar));
    GGameState.NewFunction(GameFunction(GameArray, "triModelPoint", TriModelPoint, GameArray));
    GGameState.NewFunction(GameFunction(GameString, "triMoveName", TriMoveName, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "triNearestRoad", TriNearestRoad, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "triPosWorld", TriPosWorld, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "triProxies", TriProxies, GameObject));
    GGameState.NewFunction(GameFunction(GameString, "triShapeInfo", TriShapeInfo, GameString));
    GGameState.NewNularOp(GameNular(GameString, "triShots", TriShots));
    GGameState.NewFunction(GameFunction(GameArray, "triSurfaceY", TriSurfaceY, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "triWeaponShape", TriWeaponShape, GameObject));
    GGameState.NewFunction(GameFunction(GameNothing, "triSetFpsCap", TriSetFpsCap, GameScalar));
    GGameState.NewFunction(GameFunction(GameArray, "triLodOf", TriLodOf, GameObject));
}
#endif // POSEIDON_DIAG
