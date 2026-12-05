
#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Game/Scripting/ScriptGame.hpp>
#include <cctype>
#include <string>
#include <unordered_set>
#include <Poseidon/Core/Config/UserConfig.hpp>
#include <Poseidon/Core/Version.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Detection/Detector.hpp>
#include <Poseidon/World/Scene/ObjectClasses.hpp>
#include <Poseidon/World/Scene/Fireplace.hpp>

#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>

#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/AIRadio.hpp>
#include <Poseidon/UI/Map/UIMap.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Car.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Airplane.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Entities/Vehicles/Misc/Ship.hpp>
#include <Poseidon/Audio/DynSound.hpp>
#include <Poseidon/World/Scene/Camera/CameraHold.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Network/NetworkScriptValueCodec.hpp>
#include <Poseidon/Network/WireBounds.hpp>
#include <Poseidon/Core/resincl.hpp>

#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/UI/Locale/StringtableExt.hpp>

#include <Poseidon/Game/UiActions.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Foundation/Platform/AppConfig.hpp>

#include <ctype.h>
#include <time.h>
#include <string.h>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Time/Time.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/platform.hpp>

using Poseidon::Foundation::GetEnumValue;

using namespace Poseidon;
namespace Poseidon
{
} // namespace Poseidon

#ifdef _WIN32
#include <io.h>
#else
#include <dirent.h>
#endif

#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/IO/PreprocC/Preproc.h>

#include <Poseidon/Foundation/Platform/VersionNo.h>

#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <vector>

namespace Poseidon
{
void CreatePath(RString);
void AddDeadIdentity(RString);
RString FindScript(RString name);
RString GetUserDirectory();
} // namespace Poseidon

static RString ConfigFullName(RString filename)
{
    if (filename.GetLength() == 0)
    {
        return RString();
    }

    // avoid path in filename
    if (strchr(filename, '\\'))
    {
        return RString();
    }
    if (strchr(filename, '/'))
    {
        return RString();
    }
    return Poseidon::GetUserDirectory() + RString("Config/") + filename;
}

static GameFileType GetFile(GameValuePar oper)
{
    PoseidonAssert(oper.GetType() == GameFile);
    return static_cast<GameDataFile*>(oper.GetData())->GetFile();
}

GameValue ConfigNew(const GameState* state)
{
    GameFileType file;
    file.SetIndex(GFileEntries.Add(new ParamFile));
    file.readOnly = false;
    return GameValueExt(file);
}

GameValue ConfigLoad(const GameState* state, GameValuePar oper1)
{
    GameFileType file;

    RString fullname = ConfigFullName(oper1);
    if (fullname.GetLength() > 0)
    {
        ParamFile* cfg = new ParamFile();
        if (cfg->Parse(fullname) == LSOK)
        {
            file.SetIndex(GFileEntries.Add(cfg));
        }
        else
        {
            delete cfg;
        }
    }
    return GameValueExt(file);
}

GameValue ConfigSave(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    RString fullname = ConfigFullName(oper2);
    if (fullname.GetLength() == 0)
    {
        return NOTHING;
    }

    GameFileType file = GetFile(oper1);
    if (file.GetIndex() < 0)
    {
        return NOTHING;
    }
    if (file.readOnly)
    {
        return NOTHING;
    }
    ParamClass* cfg = GFileEntries[file.GetIndex()].cls;
    if (!cfg)
    {
        return NOTHING;
    }
    if (cfg->GetFile() != cfg)
    {
        return NOTHING;
    }
    CreatePath(fullname);
    static_cast<ParamFile*>(cfg)->Save(fullname);

    return NOTHING;
}

GameValue ClassOpen(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameFileType file = GetFile(oper1);

    GameFileType result;
    result.readOnly = file.readOnly;

    if (file.GetIndex() < 0)
    {
        return GameValueExt(result);
    }
    ParamClass* cfg = GFileEntries[file.GetIndex()].cls;
    if (!cfg)
    {
        return GameValueExt(result);
    }

    RString name = oper2;
    ParamClass* cls = const_cast<ParamClass*>(cfg->GetClass(name));
    if (cls)
    {
        result.SetIndex(GFileEntries.Add(cls));
    }

    return GameValueExt(result);
}

GameValue ClassAdd(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameFileType file = GetFile(oper1);

    GameFileType result;
    result.readOnly = file.readOnly;

    if (file.GetIndex() < 0)
    {
        return GameValueExt(result);
    }
    if (file.readOnly)
    {
        return GameValueExt(result);
    }
    ParamClass* cfg = GFileEntries[file.GetIndex()].cls;
    if (!cfg)
    {
        return GameValueExt(result);
    }

    RString name = oper2;
    ParamClass* cls = cfg->AddClass(name);
    if (cls)
    {
        result.SetIndex(GFileEntries.Add(cls));
    }

    return GameValueExt(result);
}

static GameValue EntryToGameValue(const GameState* state, const IParamArrayValue& entry)
{
    if (entry.IsTextValue())
    {
        return entry.GetValueRaw();
    }
    else if (entry.IsFloatValue() || entry.IsIntValue())
    {
        return entry.GetFloat();
    }
    else if (entry.IsArrayValue())
    {
        GameValue value = state->CreateGameValue(GameArray);
        GameArrayType& array = value;
        array.Resize(entry.GetItemCount());
        for (int i = 0; i < entry.GetItemCount(); i++)
        {
            array[i] = EntryToGameValue(state, *entry.GetItem(i));
        }
        return value;
    }
    else
    {
        return RString();
    }
}

static GameValue EntryToGameValue(const GameState* state, const ParamEntry& entry)
{
    if (entry.IsArray())
    {
        GameValue value = state->CreateGameValue(GameArray);
        GameArrayType& array = value;
        array.Resize(entry.GetSize());
        for (int i = 0; i < entry.GetSize(); i++)
        {
            array[i] = EntryToGameValue(state, entry[i]);
        }
        return value;
    }
    else if (entry.IsClass())
    {
        return RString();
    }
    else if (entry.IsTextValue())
    {
        return entry.GetValueRaw();
    }
    else if (entry.IsFloatValue() || entry.IsIntValue())
    {
        return (float)entry;
    }
    else
    {
        return RString();
    }
}

GameValue ValueGet(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameFileType file = GetFile(oper1);
    if (file.GetIndex() < 0)
    {
        return RString();
    }
    ParamClass* cfg = GFileEntries[file.GetIndex()].cls;
    if (!cfg)
    {
        return RString();
    }

    RString name = oper2;
    const ParamEntry* entry = cfg->FindEntry(name);
    if (!entry)
    {
        return RString();
    }

    return EntryToGameValue(state, *entry);
}

void GameValueToEntry(IParamArrayValue& entry, GameValuePar value)
{
    switch (value.GetType())
    {
        case GameScalar:
        {
            float val = value;
            entry.AddValue(val);
        }
        break;
        case GameString:
        {
            RString val = value;
            entry.AddValue(val);
        }
        break;
        case GameArray:
        {
            const GameArrayType& array = value;
            IParamArrayValue* subEntry = entry.AddArrayValue();
            if (!subEntry)
            {
                break;
            }
            for (int i = 0; i < array.Size(); i++)
            {
                GameValueToEntry(*subEntry, array[i]);
            }
        }
        break;
        default:
            LOG_ERROR(Script, "Unsupported type {}", value.GetType());
            break;
    }
}

void GameValueToEntry(ParamEntry& entry, GameValuePar value)
{
    switch (value.GetType())
    {
        case GameScalar:
        {
            float val = value;
            entry.AddValue(val);
        }
        break;
        case GameString:
        {
            RString val = value;
            entry.AddValue(val);
        }
        break;
        case GameArray:
        {
            const GameArrayType& array = value;
            IParamArrayValue* subEntry = entry.AddArrayValue();
            if (!subEntry)
            {
                break;
            }
            for (int i = 0; i < array.Size(); i++)
            {
                GameValueToEntry(*subEntry, array[i]);
            }
        }
        break;
        default:
            LOG_ERROR(Script, "Unsupported type {}", value.GetType());
            break;
    }
}

void GameValueToEntry(ParamClass& cls, RString name, GameValuePar value)
{
    switch (value.GetType())
    {
        case GameBool:
        case GameScalar:
        {
            float val = value;
            cls.Add(name, val);
        }
        break;
        case GameString:
        {
            RString val = value;
            cls.Add(name, val);
        }
        break;
        case GameArray:
        {
            const GameArrayType& array = value;
            ParamEntry* entry = cls.AddArray(name);
            for (int i = 0; i < array.Size(); i++)
            {
                GameValueToEntry(*entry, array[i]);
            }
        }
        break;
        default:
            LOG_ERROR(Script, "Unsupported type {}", value.GetType());
            break;
    }
}

GameValue ValueAdd(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& array = oper2;
    if (array.Size() != 2)
    {
        return NOTHING;
    }
    if (array[0].GetType() != GameString)
    {
        return NOTHING;
    }

    GameFileType file = GetFile(oper1);
    if (file.GetIndex() < 0)
    {
        return NOTHING;
    }
    if (file.readOnly)
    {
        return NOTHING;
    }
    ParamClass* cfg = GFileEntries[file.GetIndex()].cls;
    if (!cfg)
    {
        return NOTHING;
    }

    RString name = array[0];
    GameValueToEntry(*cfg, name, array[1]);
    return NOTHING;
}

GameValue ConfigListNames(const GameState* state)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
#ifdef _WIN32
    RString mask = Poseidon::GetUserDirectory() + RString("Config\\*.*");

    _finddata_t info;
    intptr_t h = _findfirst(mask, &info);
    if (h != -1)
    {
        do
        {
            if ((info.attrib & _A_SUBDIR) == 0)
            {
                array.Add(RString(info.name));
            }
        } while (0 == _findnext(h, &info));
        _findclose(h);
    }
#else
    RString dir = Poseidon::GetUserDirectory() + RString("Config");
    DIR* d = opendir(dir);
    if (d)
    {
        struct dirent* ent;
        while ((ent = readdir(d)) != nullptr)
        {
            if (ent->d_type != DT_DIR)
            {
                array.Add(RString(ent->d_name));
            }
        }
        closedir(d);
    }
#endif

    return value;
}

GameValue AddMPReportHeader(const GameState* state, GameValuePar oper1)
{
    GStats.AddReportHeader(oper1);
    return NOTHING;
}

GameValue AddMPReportEvent(const GameState* state, GameValuePar oper1)
{
    GStats.AddReportEvent(oper1);
    return NOTHING;
}

GameValue AddMPReportFooter(const GameState* state, GameValuePar oper1)
{
    GStats.AddReportFooter(oper1);
    return NOTHING;
}

void FillReportUnitInfo(const GameState* state, GameArrayType& value, MPReportUnitInfo& unit)
{
    value.Realloc(5);
    value.Resize(5);

    value[0] = unit.name;
    value[1] = unit.player;
    value[2] = state->CreateGameValue(GameArray);
    GameArrayType& pos = value[2];
    pos.Realloc(2);
    pos.Resize(2);
    pos[0] = unit.position.X();
    pos[1] = unit.position.Z();
    value[3] = GameValueExt(unit.side);
    value[4] = unit.type;
}

GameValue GetMPReportKills(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    RString name = oper1;
    for (int i = 0; i < GStats._mission._reportEvents.Size(); i++)
    {
        MPReportEvent& event = GStats._mission._reportEvents[i];
        if (event.type != MPRETKill)
            continue;
        if (stricmp(event.unit2.name, name) != 0)
            continue;

        int index = array.Add(state->CreateGameValue(GameArray));
        GameArrayType& row = array[index];
        row.Add(event.t.toFloat());
        index = row.Add(state->CreateGameValue(GameArray));
        FillReportUnitInfo(state, row[index], event.unit1);
        index = row.Add(state->CreateGameValue(GameArray));
        FillReportUnitInfo(state, row[index], event.unit2);
        row.Add(event.unit1.position.Distance(event.unit2.position));
    }

    return value;
}

GameValue GetMPReportKilled(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    RString name = oper1;
    for (int i = 0; i < GStats._mission._reportEvents.Size(); i++)
    {
        MPReportEvent& event = GStats._mission._reportEvents[i];
        if (event.type != MPRETKill)
            continue;
        if (stricmp(event.unit1.name, name) != 0)
            continue;

        int index = array.Add(state->CreateGameValue(GameArray));
        GameArrayType& row = array[index];
        row.Add(event.t.toFloat());
        index = row.Add(state->CreateGameValue(GameArray));
        FillReportUnitInfo(state, row[index], event.unit1);
        index = row.Add(state->CreateGameValue(GameArray));
        FillReportUnitInfo(state, row[index], event.unit2);
        row.Add(event.unit1.position.Distance(event.unit2.position));
    }

    return value;
}

GameValue GetMPReportInjuries(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    RString name = oper1;
    for (int i = 0; i < GStats._mission._reportEvents.Size(); i++)
    {
        MPReportEvent& event = GStats._mission._reportEvents[i];
        if (event.type != MPRETInjury)
            continue;
        if (stricmp(event.unit1.name, name) != 0)
            continue;

        int index = array.Add(state->CreateGameValue(GameArray));
        GameArrayType& row = array[index];
        row.Add(event.t.toFloat());
        index = row.Add(state->CreateGameValue(GameArray));
        FillReportUnitInfo(state, row[index], event.unit1);
        index = row.Add(state->CreateGameValue(GameArray));
        FillReportUnitInfo(state, row[index], event.unit2);
        row.Add(event.value);
        row.Add(event.text);
    }

    return value;
}

#if _ENABLE_CHEATS
GameValue DBG_SwitchLandscape(const GameState* state, GameValuePar oper1)
{
    RString landscape = oper1;
    strcpy(Glob.header.worldname, landscape);
    GWorld->SwitchLandscape(GetWorldName(landscape));
    void InitWorld();
    InitWorld();
    return NOTHING;
}

GameValue DBG_Screenshot(const GameState* state, GameValuePar oper1)
{
    GEngine->Screenshot(oper1);
    return NOTHING;
}
#endif

GameValue SetDate(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& array = oper1;
    if (!CheckSize(state, array, 5))
    {
        return NOTHING;
    }
    for (int i = 0; i < 5; i++)
    {
        if (!CheckType(state, array[i], GameScalar))
        {
            return NOTHING;
        }
    }

    GWorld->SetDate(toInt((float)array[0]), toInt((float)array[1]), toInt((float)array[2]), toInt((float)array[3]),
                    toInt((float)array[4]));
    return NOTHING;
}

GameValue CenterCreate(const GameState* state, GameValuePar oper1)
{
    GameSideType side = GetSide(oper1);
    if (!GWorld->GetCenter(side))
    {
        AICenter* center = GWorld->CreateCenter(side);
        if (center)
        {
            GetNetworkManager().CreateObject(center);
        }
    }
    return oper1;
}

GameValue CenterDelete(const GameState* state, GameValuePar oper1)
{
    GameSideType side = GetSide(oper1);
    AICenter* center = GWorld->GetCenter(side);
    if (center && center->NGroups() == 0)
    {
        GWorld->DeleteCenter(side);
    }
    return NOTHING;
}

GameValue CenterSetFriend(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& array = oper2;
    if (!CheckSize(state, array, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameSide))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameScalar))
    {
        return NOTHING;
    }

    GameSideType side = GetSide(oper1);
    AICenter* center = GWorld->GetCenter(side);
    if (center)
    {
        GameSideType side = GetSide(array[0]);
        center->SetFriendship(side, array[1]);

        GetNetworkManager().UpdateObject(center);
    }
    return NOTHING;
}

// Several airports (World::_airports): a mission's say over which a side's planes land at (AirplaneAuto::Airport).
//   setAirportClosed [airport, true]   closed to everyone (false: open again)
//   setAirportSide [airport, west]     only that side and its friends land there (sideLogic: anyone again)
// `airport` is a number (0 the main one, then the world's SecondaryAirports in order) or its name: the
// SecondaryAirports class ("Malden"), or for the main one "main" or the world's airportName ("Everon" in Fusion).
static int ScriptAirport(const GameState* state, GameValuePar value)
{
    int airport = -1;
    if (value.GetType() == GameScalar)
    {
        airport = toInt(static_cast<float>(value));
    }
    else if (CheckType(state, value, GameString))
    {
        const GameStringType name = value;
        airport = GWorld->FindAirport(name);
    }
    else
    {
        return -1;
    }
    if (airport < 0 || airport >= GWorld->AirportCount())
    {
        LOG_WARN(Script, "no such airport ({} in this world)", GWorld->AirportCount());
        return -1;
    }
    return airport;
}

GameValue SetAirportClosed(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& array = oper1;
    if (!CheckSize(state, array, 2) || !CheckType(state, array[1], GameBool))
    {
        return NOTHING;
    }
    const int airport = ScriptAirport(state, array[0]);
    if (airport >= 0)
    {
        GWorld->SetAirportClosed(airport, static_cast<bool>(array[1]));
    }
    return NOTHING;
}

GameValue SetAirportSide(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& array = oper1;
    if (!CheckSize(state, array, 2) || !CheckType(state, array[1], GameSide))
    {
        return NOTHING;
    }
    const int airport = ScriptAirport(state, array[0]);
    if (airport >= 0)
    {
        const GameSideType side = GetSide(array[1]);
        GWorld->SetAirportSide(airport, side < TSideUnknown ? static_cast<int>(side) : -1);
    }
    return NOTHING;
}

GameValue GroupCreate(const GameState* state, GameValuePar oper1)
{
    GameSideType side = GetSide(oper1);
    AICenter* center = GWorld->GetCenter(side);
    // Arma 3 makes a side's center when its first group is created (createCenter is gone):
    // Old Man's mission has no civilian or east unit until its areas spawn them. Arma 2 OA 1.64
    // does too: in SP_EyeForEye (no west group) `createGroup west` gives "B 1-1-A" and its
    // createUnit a unit (grp, original's RPT); ours gave grpNull and the unit never existed.
    // The logic side too: `createGroup sideLogic` in a mission without a logic (VR) gave grpNull, so a module made by
    // script (ModuleCurator_F for Zeus) never existed (05.12.).
    if (!center && ScriptDialectGame() >= 2 && (side < TSideUnknown || side == TLogic))
    {
        center = GWorld->CreateCenter(side);
        if (center)
            GetNetworkManager().CreateObject(center);
    }
    if (center && center->NGroups() < MaxGroups)
    {
        Ref<AIGroup> group = new AIGroup();
        center->AddGroup(group);

        group->AddFirstWaypoint(VZero);

        Mission mis;
        mis._action = Mission::Arcade;
        center->SendMission(group, mis);

        GetNetworkManager().CreateObject(group);
        return GameValueExt(group);
    }
    return GROUP_NULL;
}

GameValue GroupDelete(const GameState* state, GameValuePar oper1)
{
    GameGroupType group = GetGroup(oper1);
    if (group && group->NUnits() == 0)
    {
        group->RemoveFromCenter();
    }
    return NOTHING;
}

GameValue MarkerCreate(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& array = oper1;
    if (!CheckSize(state, array, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameString))
    {
        return NOTHING;
    }

    GameStringType name = array[0];
    Vector3 pos;
    if (!GetPos(state, pos, array[1]))
    {
        return RString();
    }

    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            return RString();
        }
    }

    int index = markersMap.Add();
    ArcadeMarkerInfo& marker = markersMap[index];
    marker.name = name;
    marker.position = pos;

    return array[0];
}

GameValue MarkerDelete(const GameState* state, GameValuePar oper1)
{
    GameStringType name = oper1;
    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            markersMap.Delete(i);
            break;
        }
    }
    return NOTHING;
}

GameValue MarkerSetText(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameStringType name = oper1;
    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            markersMap[i].text = oper2;
            break;
        }
    }
    return NOTHING;
}

GameValue MarkerSetShape(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameStringType name = oper1;
    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            GameStringType type = oper2;
            markersMap[i].markerType = GetEnumValue<MarkerType>((const char*)type);
            break;
        }
    }
    return NOTHING;
}

GameValue MarkerSetBrush(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameStringType name = oper1;
    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            markersMap[i].fillName = oper2;
            markersMap[i].OnFillChanged();
            break;
        }
    }
    return NOTHING;
}

GameValue MarkerGetDir(const GameState* state, GameValuePar oper1)
{
    GameStringType name = oper1;
    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            return markersMap[i].angle;
        }
    }
    return 0.0f;
}

GameValue MarkerSetDir(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameStringType name = oper1;
    for (int i = 0; i < markersMap.Size(); i++)
    {
        if (stricmp(markersMap[i].name, name) == 0)
        {
            markersMap[i].angle = oper2;
            break;
        }
    }
    return NOTHING;
}

GameValue ObjGetMove(const GameState* state, GameValuePar oper1)
{
    EntityAI* obj = dyn_cast<EntityAI>(GetObject(oper1));
    if (!obj)
    {
        return RString();
    }
    return obj->GetCurrentMove();
}

GameValue MissionName(const GameState* state)
{
    const MissionHeader* header = GetNetworkManager().GetMissionHeader();
    if (!header)
    {
        return Glob.header.filenameReal;
    }
    if (header->name.GetLength() == 0)
    {
        return Glob.header.filenameReal;
    }
    return header->name;
}

GameValue WorldName(const GameState* state)
{
    return Glob.header.worldname;
}

GameValue MissionStart(const GameState* state)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    array.Resize(6);

    tm* t = localtime(&GStats._mission._time);
    array[0] = (float)(t->tm_year + 1900);
    array[1] = (float)(t->tm_mon + 1);
    array[2] = (float)t->tm_mday;
    array[3] = (float)t->tm_hour;
    array[4] = (float)t->tm_min;
    array[5] = (float)t->tm_sec;

    return value;
}

GameValue IsServer(const GameState* state)
{
    // Arma 1/2 content (--arma1/--arma2) treats a single-player game as its own server:
    // mission scripts put the whole mission set-up behind 'if (isServer)'.
    if (Poseidon::Arma1Compat::Active() && GWorld && GWorld->GetMode() != GModeNetware)
        return GameValue(true);
    return GetNetworkManager().IsServer();
}

GameValue IsJIP(const GameState* state)
{
    return GetNetworkManager().IsJIP();
}

GameValue ServerPause(const GameState* state)
{
    if (GetNetworkManager().IsServer() && GWorld)
    {
        GWorld->SetSimulationEnabled(false);
        LOG_INFO(Network, "Server simulation paused");
    }
    return NOTHING;
}

GameValue ServerResume(const GameState* state)
{
    if (GetNetworkManager().IsServer() && GWorld)
    {
        GWorld->SetSimulationEnabled(true);
        LOG_INFO(Network, "Server simulation resumed");
    }
    return NOTHING;
}

GameValue SaveMission(const GameState* state, GameValuePar oper1)
{
    if (GetNetworkManager().IsServer())
    {
        GameStringType filename = oper1;
        GetNetworkManager().SaveWorldState(filename);
    }
    return NOTHING;
}

GameValue LoadMission(const GameState* state, GameValuePar oper1)
{
    if (GetNetworkManager().IsServer())
    {
        GameStringType filename = oper1;
        GetNetworkManager().LoadWorldState(filename);
    }
    return NOTHING;
}

GameValue OnPlayerConnected(const GameState* state, GameValuePar oper1)
{
    GameState* gs = GWorld->GetGameState();
    gs->VarSet("onplayerconnectedcode", oper1, false, false);
    return NOTHING;
}

GameValue OnPlayerDisconnected(const GameState* state, GameValuePar oper1)
{
    GameState* gs = GWorld->GetGameState();
    gs->VarSet("onplayerdisconnectedcode", oper1, false, false);
    return NOTHING;
}

namespace
{
float sizeLand()
{
    return LandGrid * static_cast<float>(LandRange);
}
} // namespace

GameValue WorldSize(const GameState* state)
{
    return sizeLand();
}

GameValue MapWidth(const GameState* state)
{
    DisplayMap* disp = dynamic_cast<DisplayMap*>(GWorld->Map());
    if (!disp)
    {
        return -1.0f;
    }
    CStaticMap* map = disp->GetMap();
    if (!map)
    {
        return -1.0f;
    }

    return sizeLand() * map->_scaleX;
}

GameValue MapHeight(const GameState* state)
{
    DisplayMap* disp = dynamic_cast<DisplayMap*>(GWorld->Map());
    if (!disp)
    {
        return -1.0f;
    }
    CStaticMap* map = disp->GetMap();
    if (!map)
    {
        return -1.0f;
    }

    return sizeLand() * map->_scaleY;
}

GameValue MapLeftTopPos(const GameState* state)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    DisplayMap* disp = dynamic_cast<DisplayMap*>(GWorld->Map());
    if (!disp)
    {
        return array;
    }
    CStaticMap* map = disp->GetMap();
    if (!map)
    {
        return array;
    }

    float landSize = sizeLand();
    array.Resize(2);
    array[0] = -map->_scaleX * map->_mapX * landSize;
    array[1] = (1 + map->_scaleY * map->_mapY) * landSize;
    return array;
}

int PlayersNumber(TargetSide side)
{
    int count = 0;
    for (int i = 0; i < GetNetworkManager().NPlayerRoles(); i++)
    {
        const PlayerRole* role = GetNetworkManager().GetPlayerRole(i);
        if (!role)
        {
            continue;
        }
        if (role->side != side)
        {
            continue;
        }

        if (role->player != NO_PLAYER)
        {
            count++;
        }
    }
    return count;
}

GameValue PlayersNumber(const GameState* state, GameValuePar oper1)
{
    return (float)PlayersNumber(GetSide(oper1));
}

GameValue StringLoad(const GameState* state, GameValuePar oper1)
{
    QIFStreamB in;
    if (OpenScript(in, oper1))
    {
        return RString(in.act(), in.rest());
    }
    return RString();
}

// "a3\functions_f\Sides\..\paramsCheck.inc" -> "a3\functions_f\paramsCheck.inc": the
// archives know no "." or ".." folders, and Arma 3's function library includes its shared
// headers that way (#include "..\paramsCheck.inc").
static std::string CollapseDots(const std::string& path)
{
    std::vector<std::string> parts;
    std::string part;
    const auto flush = [&]
    {
        if (part == "..")
        {
            if (!parts.empty() && parts.back() != "..")
                parts.pop_back();
            else
                parts.push_back(part);
        }
        else if (!part.empty() && part != ".")
            parts.push_back(part);
        part.clear();
    };
    for (char c : path)
    {
        if (c == '\\' || c == '/')
            flush();
        else
            part += c;
    }
    flush();
    std::string out;
    for (size_t i = 0; i < parts.size(); i++)
        out += (i ? "\\" : "") + parts[i];
    return out;
}

class FilePreprocessor : public Preproc
{
  public:
    // Folder of the file being preprocessed ("ca\\modules\\functions\\"), for includes
    // given relative to it. Arma 2 scripts include both ways.
    std::string baseDir;

  private:
    // Folders of the files being read, innermost last: an included file's own includes
    // resolve beside IT first (Old Man's commonDefines.inc, in Systems\\defines, includes
    // "profilingDefines.inc" next to itself, not next to the script that included it).
    std::vector<std::string> _dirs;

  protected:
    QIStream* OnEnterInclude(const char* filename) override
    {
        std::string name = filename ? filename : "";
        // Arma 2 names bank paths with a leading backslash ("\\ca\\modules\\...").
        while (!name.empty() && (name[0] == '\\' || name[0] == '/'))
            name.erase(0, 1);
        for (auto dir = _dirs.rbegin(); !QIFStreamB::FileExist(name.c_str()) && dir != _dirs.rend(); ++dir)
        {
            if (dir->empty())
                continue;
            const std::string relative = CollapseDots(*dir + name);
            if (QIFStreamB::FileExist(relative.c_str()))
                name = relative;
        }
        if (!QIFStreamB::FileExist(name.c_str()) && !baseDir.empty())
        {
            const std::string relative = CollapseDots(baseDir + name);
            if (QIFStreamB::FileExist(relative.c_str()))
                name = relative;
        }
        if (!QIFStreamB::FileExist(name.c_str()))
        {
            return nullptr;
        }
        QIFStreamB* stream = new QIFStreamB();
        stream->AutoOpen(name.c_str());
        const size_t slash = name.find_last_of("\\/");
        _dirs.push_back(slash == std::string::npos ? std::string() : name.substr(0, slash + 1));
        return stream;
    }
    void OnExitInclude(QIStream* stream) override
    {
        if (!_dirs.empty())
            _dirs.pop_back();
        if (stream)
        {
            delete (QIFStreamB*)stream;
        }
    }
};
// Arma 3's profiling macros (PROFILE_START, PROFILE_INFO, PROFILE_STOP, ...) are empty outside an internal build
// (Old Man's Systems\defines\profilingDefines.inc: "#else #define PROFILE_START(blockName)" and so on). A few of
// Old Man's scripts call them without including that file (Misc\fn_OM_generateHash.sqf, the SmartMarkers
// functions), so they reach the evaluator as "PROFILE_INFO(...)" and the whole function fails to compile. Calls that
// survived preprocessing are dropped here, as the release definitions would; newlines inside stay for line numbers.
static void DropUnexpandedProfilingCalls(std::string& text)
{
    static const char kPrefix[] = "PROFILE_";
    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    char quote = 0;
    while (i < text.size())
    {
        const char c = text[i];
        if (quote)
        {
            out.push_back(c);
            if (c == quote)
                quote = 0;
            i++;
            continue;
        }
        if (c == '"' || c == '\'')
        {
            quote = c;
            out.push_back(c);
            i++;
            continue;
        }
        const bool wordStart = i == 0 || !(std::isalnum(static_cast<unsigned char>(text[i - 1])) || text[i - 1] == '_');
        if (wordStart && text.compare(i, sizeof(kPrefix) - 1, kPrefix) == 0)
        {
            size_t j = i + sizeof(kPrefix) - 1;
            while (j < text.size() && (std::isupper(static_cast<unsigned char>(text[j])) ||
                                       std::isdigit(static_cast<unsigned char>(text[j])) || text[j] == '_'))
                j++;
            size_t k = j;
            while (k < text.size() && (text[k] == ' ' || text[k] == '\t'))
                k++;
            if (k < text.size() && text[k] == '(')
            {
                int depth = 0;
                char q = 0;
                size_t e = k;
                for (; e < text.size(); e++)
                {
                    const char d = text[e];
                    if (q)
                    {
                        if (d == q)
                            q = 0;
                    }
                    else if (d == '"' || d == '\'')
                        q = d;
                    else if (d == '(')
                        depth++;
                    else if (d == ')' && --depth == 0)
                        break;
                }
                if (e < text.size())
                {
                    for (size_t m = i; m <= e; m++)
                        if (text[m] == '\n')
                            out.push_back('\n');
                    i = e + 1;
                    continue;
                }
            }
        }
        out.push_back(c);
        i++;
    }
    text.swap(out);
}

// Arma 2 content: preprocesses a script/FSM file (#include, #define, #ifdef) the way
// preprocessFile does. False when the file cannot be opened or preprocessed.
bool PreprocessScriptFile(const char* name, std::string& out)
{
    std::string file = name ? name : "";
    const bool absolute = !file.empty() && (file[0] == '\\' || file[0] == '/');
    while (!file.empty() && (file[0] == '\\' || file[0] == '/'))
        file.erase(0, 1);
    if (!absolute)
    {
        const std::string inMission = std::string((const char*)GetMissionDirectory()) + file;
        if (QIFStreamB::FileExist(inMission.c_str()))
            file = inMission;
        else if (!QIFStreamB::FileExist(file.c_str()))
            file = (const char*)Poseidon::FindScript(RString(file.c_str()));
    }
    if (file.empty() || !QIFStreamB::FileExist(file.c_str()))
        return false;
    FilePreprocessor preproc;
    const size_t slash = file.find_last_of("\\/");
    if (slash != std::string::npos)
        preproc.baseDir = file.substr(0, slash + 1);
    QOStream processed;
    if (!preproc.Process(&processed, RString(file.c_str())))
        return false;
    out.assign(processed.str(), processed.pcount());
    // Drop what the preprocessor leaves behind as directives ("#line ..."): the
    // expression evaluator does not read them.
    std::string kept;
    kept.reserve(out.size());
    size_t pos = 0;
    while (pos < out.size())
    {
        size_t end = out.find('\n', pos);
        if (end == std::string::npos)
            end = out.size();
        size_t b = pos;
        while (b < end && (out[b] == ' ' || out[b] == '\t'))
            b++;
        if (b >= end || out[b] != '#')
            kept.append(out, pos, end - pos);
        kept.push_back('\n');
        pos = end + 1;
    }
    out.swap(kept);
    if (ScriptDialectGame() >= 3 && out.find("PROFILE_") != std::string::npos)
        DropUnexpandedProfilingCalls(out);
    return true;
}

GameValue StringPreprocess(const GameState* state, GameValuePar oper1)
{
    if (ScriptDialectGame() >= 2)
    {
        // Arma 2 names its library scripts by absolute bank path ("\\ca\\modules\\...").
        std::string text;
        if (PreprocessScriptFile(RString(oper1), text))
            return RString(text.c_str());
    }
    RString filename = Poseidon::FindScript(oper1);
    FilePreprocessor preproc;
    QOStream processed;
    if (preproc.Process(&processed, filename))
    {
        return RString(processed.str(), processed.pcount());
    }
    return RString();
}

GameValue PublicExec(const GameState* state, GameValuePar oper1)
{
    RString command = (RString)oper1;
    if (GWorld->GetMode() == GModeNetware)
    {
        GetNetworkManager().PublicExec(command);
    }

    return NOTHING;
}

GameValue Player(const GameState* state);                     // GameStateExtGrp.cpp
GameValue ObjSide(const GameState* state, GameValuePar oper1); // GameStateExtUi.cpp

namespace
{
struct RemoteExecDescriptor
{
    RString name;
    int target = 0;
    AutoArray<char> targetSpec;
    bool jip = false;
    RString jipKey;
};

bool ParseRemoteExecDescriptor(const GameState* state, GameValuePar descriptor, bool allowJip,
                               RemoteExecDescriptor& out)
{
    if (descriptor.GetType() == GameString)
    {
        out.name = (RString)descriptor;
        RemoteExecTargetSelector selector;
        selector.kind = RemoteExecTargetKind::Scalar;
        selector.scalar = out.target;
        EncodeRemoteExecTargetSelector(out.targetSpec, selector);
        return out.name.GetLength() > 0;
    }
    if (descriptor.GetType() != GameArray)
    {
        if (state)
        {
            state->TypeError(GameString | GameArray, descriptor.GetType(), "remoteExec");
        }
        return false;
    }

    const GameArrayType& array = descriptor.GetData()->GetArray();
    if (array.Size() < 1 || array[0].GetType() != GameString)
    {
        return false;
    }
    if (array.Size() > (allowJip ? 3 : 2))
    {
        return false;
    }

    out.name = (RString)(GameStringType)array[0];
    if (array.Size() > 1)
    {
        RemoteExecTargetSelector selector;
        if (!BuildRemoteExecTargetSelector(selector, array[1]) ||
            !EncodeRemoteExecTargetSelector(out.targetSpec, selector))
        {
            return false;
        }
        out.target = selector.kind == RemoteExecTargetKind::Scalar ? selector.scalar : 0;
    }
    else
    {
        RemoteExecTargetSelector selector;
        selector.kind = RemoteExecTargetKind::Scalar;
        selector.scalar = out.target;
        EncodeRemoteExecTargetSelector(out.targetSpec, selector);
    }
    if (allowJip && array.Size() > 2)
    {
        if (array[2].GetType() == GameBool)
        {
            out.jip = (bool)array[2];
        }
        else if (array[2].GetType() == GameString)
        {
            out.jip = true;
            out.jipKey = (RString)(GameStringType)array[2];
        }
        else
        {
            return false;
        }
    }
    return out.name.GetLength() > 0;
}

// Outside a network game this machine is the server and the only client (Arma 3: clientOwner 2):
// it is targeted by 0 (everyone), 2, a negative number other than -2, by any object, group or
// string, and by the player's own side (BIS_fnc_endMissionServer sends "SideLost" to the losing
// sides and "SideWon" to the winners: every side used to end the mission here, the first one
// with "SideLost"); a list targets it when one of its items does, an empty one nobody.
bool TargetsThisMachine(GameValuePar target)
{
    if (target.GetType() == GameSide)
    {
        const GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
        if (!gs)
            return true;
        const GameValue player = Player(gs);
        return GetObject(player) == nullptr || ObjSide(gs, player).IsEqualTo(target);
    }
    switch (target.GetType())
    {
        case GameScalar:
        {
            const int id = toInt(static_cast<float>(target));
            return id == 0 || id == 2 || (id < 0 && id != -2);
        }
        case GameBool: // BIS_fnc_MP's "isServer" form: true is the server
            return true;
        case GameArray:
        {
            const GameArrayType& list = target;
            for (int i = 0; i < list.Size(); i++)
                if (TargetsThisMachine(list[i]))
                    return true;
            return false;
        }
        default:
            return true;
    }
}

// Whether `lowerName` is a binary script command (an operator), from the commands registered
// at start-up; read once, the first time a remoteExec asks.
static bool IsBinaryCommand(const GameState* gs, const std::string& lowerName)
{
    static std::unordered_set<std::string> names;
    static bool built = false;
    if (!built)
    {
        built = true;
        AutoArray<RStringS> dic;
        gs->AppendOperatorList(dic, [](const char*) { return true; });
        for (int i = 0; i < dic.Size(); i++)
        {
            std::string n = (const char*)dic[i];
            for (char& c : n)
                c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            names.insert(n);
        }
    }
    return names.count(lowerName) != 0;
}

// Arma 3 single player runs remoteExec / remoteExecCall here and now: a function is called (or
// spawned) with the parameters, a command takes them as its argument ([left, right] for a binary
// one). Its function library sends through them -- BIS_fnc_MP, every conversation line
// (BIS_fnc_kbTellLocal), subtitles, notifications -- and outside a network game nothing ran.
GameValue RemoteExecHere(GameValuePar params, GameValuePar descriptor, bool callMode)
{
    RString name;
    GameValue target = GameValue(0.0f);
    if (descriptor.GetType() == GameString)
        name = descriptor;
    else if (descriptor.GetType() == GameArray)
    {
        const GameArrayType& a = descriptor;
        if (a.Size() < 1 || a[0].GetType() != GameString)
            return NOTHING;
        name = a[0];
        if (a.Size() > 1)
            target = a[1];
    }
    if (name.GetLength() == 0 || !TargetsThisMachine(target) || !Poseidon::WireBounds::ValidIdentifier(name, 256))
        return NOTHING;
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs)
        return NOTHING;
    const std::string fn = (const char*)name;
    std::string lower = fn;
    for (char& c : lower)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    const bool function = lower.find("_fnc_") != std::string::npos || lower.find("fnc_") == 0;
    GameVarSpace local(gs->GetContext());
    gs->BeginContext(&local);
    gs->VarSetLocal("_this", params, false, true);
    if (function)
        gs->EvaluateMultiple((std::string("_this ") + (callMode ? "call " : "spawn ") + fn).c_str());
    else if (params.GetType() == GameArray && static_cast<const GameArrayType&>(params).Size() == 2 &&
             IsBinaryCommand(gs, lower))
    {
        // [left, right] for a binary command ([_unit, _face] remoteExec ["setFace"]): asked as
        // one first, the unary attempt was a logged script error every time
        gs->EvaluateMultiple(("(_this select 0) " + fn + " (_this select 1)").c_str());
        if (gs->GetLastError() != EvalOK)
            gs->EvaluateMultiple((fn + " _this").c_str());
    }
    else
    {
        gs->EvaluateMultiple((fn + " _this").c_str());
        if (gs->GetLastError() != EvalOK && params.GetType() == GameArray)
            gs->EvaluateMultiple(("(_this select 0) " + fn + " (_this select 1)").c_str());
    }
    gs->EndContext();
    return NOTHING;
}

GameValue RemoteExecImpl(const GameState* state, GameValuePar params, GameValuePar descriptor, bool callMode)
{
    if (GWorld->GetMode() != GModeNetware)
        return RemoteExecHere(params, descriptor, callMode);

    RemoteExecDescriptor parsed;
    if (!ParseRemoteExecDescriptor(state, descriptor, !callMode, parsed))
        return NOTHING;

    if (!Poseidon::WireBounds::ValidIdentifier(parsed.name, 256))
    {
        LOG_WARN(Network, "remoteExec rejected invalid identifier '{}'", (const char*)parsed.name);
        return NOTHING;
    }

    AutoArray<char> encodedParams;
    if (!Poseidon::EncodeScriptValue(encodedParams, params))
    {
        LOG_WARN(Network, "remoteExec rejected unsupported payload for '{}'", (const char*)parsed.name);
        return NOTHING;
    }

    GetNetworkManager().RemoteExec(parsed.name, encodedParams, parsed.target, parsed.targetSpec, parsed.jip,
                                   parsed.jipKey, callMode);
    return NOTHING;
}

} // namespace

GameValue RemoteExec(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return RemoteExecImpl(state, oper1, oper2, false);
}

GameValue RemoteExecCall(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return RemoteExecImpl(state, oper1, oper2, true);
}

GameValue RemoteExecRemove(const GameState* state, GameValuePar oper1)
{
    if (GWorld->GetMode() != GModeNetware)
        return NOTHING;

    RString key = (RString)oper1;
    if (key.GetLength() > 0)
    {
        GetNetworkManager().RemoteExecRemove(key);
    }
    return NOTHING;
}

GameValue ObjGetVectorUp(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);

    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    array.Resize(3);
    if (obj)
    {
        Vector3Val up = obj->DirectionUp();
        array[0] = up.X();
        array[1] = up.Z();
        array[2] = up.Y();
    }
    else
    {
        array[0] = 0.0f;
        array[1] = 0.0f;
        array[2] = 0.0f;
    }
    return value;
}
GameValue ObjGetVectorDir(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);

    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    array.Resize(3);
    if (obj)
    {
        Vector3Val dir = obj->Direction();
        array[0] = dir.X();
        array[1] = dir.Z();
        array[2] = dir.Y();
    }
    else
    {
        array[0] = 0.0f;
        array[1] = 0.0f;
        array[2] = 0.0f;
    }
    return value;
}
GameValue ObjSetVectorUp(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (!CheckSize(state, array, 3))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[2], GameScalar))
    {
        return NOTHING;
    }

    Vector3 up(array[0], array[2], array[1]);

    Vector3 dir = obj->Direction();

    // check dependency
    if (up[0] * dir[1] == up[1] * dir[0] && up[0] * dir[2] == up[2] * dir[0] && up[1] * dir[2] == up[2] * dir[1])
    {
        return NOTHING;
    }

    obj->SetUpAndDirection(up, dir);

    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (ai)
    {
        ai->IsMoved();
    }
    return NOTHING;
}
GameValue ObjSetVectorDir(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (!CheckSize(state, array, 3))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[2], GameScalar))
    {
        return NOTHING;
    }

    Vector3 dir(array[0], array[2], array[1]);
    Vector3Val oldDir = obj->Direction();
    Vector3Val oldUp = obj->DirectionUp();

    // treat as an azimuth-only change: rotate the existing up vector by the azimuth delta
    float oldAngle = atan2(oldDir.X(), oldDir.Z());
    float angle = atan2(dir.X(), dir.Z());
    float angleDif = -AngleDifference(angle, oldAngle);
    Vector3 up = Matrix3(MRotationY, angleDif) * oldUp;

    // check dependency - if dependent, orientation is impossible and we cannot set it
    if (up[0] * dir[1] == up[1] * dir[0] && up[0] * dir[2] == up[2] * dir[0] && up[1] * dir[2] == up[2] * dir[1])
    {
        return NOTHING;
    }

    obj->SetUpAndDirection(up, dir);
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (ai)
    {
        ai->IsMoved();
    }

    return NOTHING;
}
GameValue ObjSetVectorDirectionAndUp(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (!CheckSize(state, array, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameArray))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameArray))
    {
        return NOTHING;
    }
    const GameArrayType& arrayDirection = array[0];
    if (!CheckSize(state, arrayDirection, 3))
    {
        return NOTHING;
    }
    if (!CheckType(state, arrayDirection[0], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, arrayDirection[1], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, arrayDirection[2], GameScalar))
    {
        return NOTHING;
    }
    const GameArrayType& arrayUp = array[1];
    if (!CheckSize(state, arrayUp, 3))
    {
        return NOTHING;
    }
    if (!CheckType(state, arrayUp[0], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, arrayUp[1], GameScalar))
    {
        return NOTHING;
    }
    if (!CheckType(state, arrayUp[2], GameScalar))
    {
        return NOTHING;
    }

    Vector3 dir(arrayDirection[0], arrayDirection[2], arrayDirection[1]);
    Vector3 up(arrayUp[0], arrayUp[2], arrayUp[1]);

    // check dependency
    if (up[0] * dir[1] == up[1] * dir[0] && up[0] * dir[2] == up[2] * dir[0] && up[1] * dir[2] == up[2] * dir[1])
    {
        return NOTHING;
    }

    obj->SetDirectionAndUp(dir, up);

    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (ai)
    {
        ai->IsMoved();
    }
    return NOTHING;
}

// ammo/weapon/vehicle (sub)param(array) config readers
namespace
{
GameValue getValueParam(const ParamEntry& entry, const GameStringType& paramName)
{
    const ParamEntry* param = entry.FindEntry(paramName);
    if (!param || (param->IsClass() || param->IsArray()))
    {
        return NOTHING;
    }

    // Note: could reuse EntryToGameValue here
    if (param->IsFloatValue() || param->IsIntValue())
    {
        // return as string even for numeric config values, matching the original engine
        return GameValue(param->operator float()).GetText();
    }
    if (param->IsTextValue())
    {
        return param->operator RStringB();
    }
    return NOTHING;
}

GameValue getArrayParam(const GameState* state, const ParamEntry& entry, const GameStringType& paramName)
{
    const ParamEntry* param = entry.FindEntry(paramName);
    if (!param || !param->IsArray())
    {
        return NOTHING;
    }

    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    array.Resize(param->GetSize());
    for (int i = 0; i < param->GetSize(); i++)
    {
        array[i] = EntryToGameValue(state, (*param)[i]);
    }
    return value;
}

GameValue getValueParam(const GameState* state, GameValuePar oper1, GameValuePar oper2, const char* cfgName)
{
    GameStringType ammoName = oper1;
    const ParamEntry* ammoClass = (Pars >> cfgName).FindEntry(ammoName);
    if (!ammoClass)
    {
        return NOTHING;
    }
    GameStringType paramName = oper2;
    return getValueParam(*ammoClass, paramName);
}

GameValue getArrayParam(const GameState* state, GameValuePar oper1, GameValuePar oper2, const char* cfgName)
{
    GameStringType ammoName = oper1;
    const ParamEntry* ammoClass = (Pars >> cfgName).FindEntry(ammoName);
    if (!ammoClass)
    {
        return NOTHING;
    }
    GameStringType paramName = oper2;
    return getArrayParam(state, *ammoClass, paramName);
}

GameValue getSubValueParam(const GameState* state, GameValuePar oper1, GameValuePar oper2, const char* cfgName)
{
    const GameArrayType& lhsArr = oper1;
    if (!CheckSize(state, lhsArr, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, lhsArr[0], GameString))
    {
        return NOTHING;
    }
    if (!CheckType(state, lhsArr[1], GameString))
    {
        return NOTHING;
    }

    GameStringType ammoName = lhsArr[0];
    const ParamEntry* ammoClass = (Pars >> cfgName).FindEntry(ammoName);
    if (!ammoClass)
    {
        return NOTHING;
    }

    GameStringType subParamName = lhsArr[1];
    const ParamEntry* subClass = ammoClass->FindEntry(subParamName);
    if (!subClass || !subClass->IsClass())
    {
        return NOTHING;
    }

    GameStringType paramName = oper2;
    return getValueParam(*subClass, paramName);
}

GameValue getSubArrayParam(const GameState* state, GameValuePar oper1, GameValuePar oper2, const char* cfgName)
{
    const GameArrayType& lhsArr = oper1;
    if (!CheckSize(state, lhsArr, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, lhsArr[0], GameString))
    {
        return NOTHING;
    }
    if (!CheckType(state, lhsArr[1], GameString))
    {
        return NOTHING;
    }

    GameStringType ammoName = lhsArr[0];
    const ParamEntry* ammoClass = (Pars >> cfgName).FindEntry(ammoName);
    if (!ammoClass)
    {
        return NOTHING;
    }

    GameStringType subParamName = lhsArr[1];
    const ParamEntry* subClass = ammoClass->FindEntry(subParamName);
    if (!subClass || !subClass->IsClass())
    {
        return NOTHING;
    }

    GameStringType paramName = oper2;
    return getArrayParam(state, *subClass, paramName);
}
} // namespace

GameValue ParamAmmo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getValueParam(state, oper1, oper2, "CfgAmmo");
}
GameValue ParamArrayAmmo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getArrayParam(state, oper1, oper2, "CfgAmmo");
}
GameValue ParamSubAmmo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getSubValueParam(state, oper1, oper2, "CfgAmmo");
}
GameValue ParamSubArrayAmmo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getSubArrayParam(state, oper1, oper2, "CfgAmmo");
}
GameValue ParamWeapons(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getValueParam(state, oper1, oper2, "CfgWeapons");
}
GameValue ParamArrayWeapons(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getArrayParam(state, oper1, oper2, "CfgWeapons");
}
GameValue ParamSubWeapons(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getSubValueParam(state, oper1, oper2, "CfgWeapons");
}
GameValue ParamSubArrayWeapons(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getSubArrayParam(state, oper1, oper2, "CfgWeapons");
}
GameValue ParamVehicles(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getValueParam(state, oper1, oper2, "CfgVehicles");
}
GameValue ParamArrayVehicles(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getArrayParam(state, oper1, oper2, "CfgVehicles");
}
GameValue ParamSubVehicles(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getSubValueParam(state, oper1, oper2, "CfgVehicles");
}
GameValue ParamSubArrayVehicles(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return getSubArrayParam(state, oper1, oper2, "CfgVehicles");
}

// If a class name exists in both CfgVehicles and CfgAmmo, VehicleTypeBank::Load can never create
// the CfgAmmo object, so createShell on such a class is unsupported.
GameValue ShellCreate(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& array = oper1;
    if (!CheckSize(state, array, 5))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, array[0], GameString))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, array[1], GameObject) && !CheckType(state, array[1], GameArray))
    {
        return OBJECT_NULL;
    }
    state->SetError(EvalOK);
    if (!CheckType(state, array[2], GameArray))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, array[3], GameObject))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, array[4], GameObject))
    {
        return OBJECT_NULL;
    }

    const GameArrayType& arrayVelocity = array[2];
    if (!CheckSize(state, arrayVelocity, 3))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, arrayVelocity[0], GameScalar))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, arrayVelocity[1], GameScalar))
    {
        return OBJECT_NULL;
    }
    if (!CheckType(state, arrayVelocity[2], GameScalar))
    {
        return OBJECT_NULL;
    }

    RString typeName = array[0];
    if (!(Pars >> "CfgAmmo").FindEntry(typeName))
    {
        return OBJECT_NULL;
    }

    EntityType* type = VehicleTypes.New(typeName);

    AmmoType* aType = dynamic_cast<AmmoType*>(type);
    if (!aType)
    {
        return OBJECT_NULL;
    }

    Object* obj = GetObject(array[3]);
    EntityAI* vehAI = dyn_cast<EntityAI>(obj);
    Object* pTarget = GetObject(array[4]);
    Vehicle* shot = NewShot(vehAI, aType, pTarget);

    Vector3 pos;
    if (!GetPos(state, pos, array[1]))
    {
        return OBJECT_NULL;
    }
    Vector3 speed(arrayVelocity[0], arrayVelocity[2], arrayVelocity[1]);

    // orient the shell along its velocity
    shot->SetOrient(speed.Normalized(), VUp);
    shot->SetSpeed(speed);
    shot->SetPosition(pos);
    GLOB_WORLD->AddFastVehicle(shot);

    return GameValueExt(shot);
}

GameValue GetLaserTarget(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return OBJECT_NULL;
    }
    EntityAI* vehicle = dyn_cast<EntityAI>(obj);
    if (!vehicle)
    {
        return OBJECT_NULL;
    }

    return GameValueExt(vehicle->GetLaserTarget());
}

// (OP) ship shipBarrage [x, y, rounds]: a battleship's barrage on the point from any mission, not only Conquest's
// (owner, 2026-11-01: "it should be anyways be accessible outside of conquest"): the turrets train round, fire in turn,
// and the rounds land there (Ship::ScriptBarrage, ShipBattery.cpp). rounds defaults to 9; false without a battery.
GameValue ObjShipBarrage(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Poseidon::Ship* ship = dynamic_cast<Poseidon::Ship*>(GetObject(oper1));
    const GameArrayType& array = oper2;
    if (!ship || array.Size() < 2 || !CheckType(state, array[0], GameScalar) || !CheckType(state, array[1], GameScalar))
    {
        return GameValue(false);
    }
    const float x = array[0], z = array[1];
    int rounds = 9;
    if (array.Size() > 2 && array[2].GetType() == GameScalar)
    {
        rounds = static_cast<int>(static_cast<float>(array[2]));
    }
    const float y = GLandscape ? GLandscape->SurfaceYAboveWater(x, z) : 0.0f;
    return GameValue(ship->ScriptBarrage(Vector3(x, y, z), rounds));
}

// (OP) plane planeRoll turns: barrel rolls flown by the plane on its ailerons (negative: to the left); false on the
// ground or not a plane (Airplane::ScriptRoll; owner, 2026-11-01: "i also want to see planes do barrel rolls")
GameValue ObjPlaneRoll(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Poseidon::Airplane* plane = dynamic_cast<Poseidon::Airplane*>(GetObject(oper1));
    return GameValue(plane != nullptr && plane->ScriptRoll(static_cast<float>(oper2)));
}

// (OP) plane planeCeiling metres: its AI pilot flies no higher than that over the ground, attack runs included (0: no
// ceiling); false if not an AI-flown plane (AirplaneAuto::SetHeightCeiling; Conquest's air cover)
GameValue ObjPlaneCeiling(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Poseidon::AirplaneAuto* plane = dynamic_cast<Poseidon::AirplaneAuto*>(GetObject(oper1));
    if (plane)
        plane->SetHeightCeiling(std::max(0.0f, static_cast<float>(oper2)));
    return GameValue(plane != nullptr);
}

// (OP) unit setLean value: the corner-peek lean the player's Q/E give (-1 left .. 1 right, 0 upright), for any man;
// jump unit: his jump, if he can (on his feet, not swimming). For scripted scenes (the feature reel).
GameValue ObjSetLean(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (Poseidon::Man* man = dynamic_cast<Poseidon::Man*>(GetObject(oper1)))
    {
        man->ScriptLean(static_cast<float>(oper2));
    }
    return NOTHING;
}

GameValue ObjJump(const GameState* state, GameValuePar oper1)
{
    Poseidon::Man* man = dynamic_cast<Poseidon::Man*>(GetObject(oper1));
    return GameValue(man != nullptr && man->ScriptJump());
}
