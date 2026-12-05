// Mission editor operations - see EditorOps.hpp.
// Ported from the VBS1 Remastered fork's Game/Vbs1/EditorOps.cpp (GPL-3.0-or-later).
#include <Poseidon/UI/Map/EditorOps.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/SaveVersion.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/IO/Filesystem/Utf8Paths.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Serialization/ParamArchive.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <random>
#include <set>
#include <system_error>

// Defined at global scope in AI/ArcadeTemplate.cpp.
void SelectLeader(Poseidon::ArcadeGroupInfo& gInfo);

namespace Poseidon
{
ArcadeTemplate& GetGClipboard();
RString GetUserDirectory();
} // namespace Poseidon

namespace Poseidon::EditorOps
{
namespace
{
const char* const kExt = ".optpl";
const char* const kForkExt = ".vbs1rtpl"; // the fork writes the same format

std::string SaveText(ArcadeTemplate& t)
{
    ParamArchiveSave ar(MissionsVersion);
    ATSParams params;
    ar.SetParams(&params);
    if (ar.Serialize("Mission", t, 1) != LSOK)
        return std::string();
    QOStream out;
    ar.GetParamFile()->Save(out, 0);
    return std::string(out.str(), out.pcount());
}
std::string Loc(const char* key, const char* fallback)
{
    return LocalizeStringWithFallback(key, fallback);
}
std::string Fmt(const char* key, const char* fallback, const char* a = "", const char* b = "")
{
    char buf[512];
    snprintf(buf, sizeof(buf), Loc(key, fallback).c_str(), a, b);
    return buf;
}
const ParamEntry* VehicleClass(const char* cls)
{
    const ParamEntry* cfg = Pars.FindEntry("CfgVehicles");
    return cfg && cls ? cfg->FindEntry(cls) : nullptr;
}
std::string DisplayName(const char* cls)
{
    if (const ParamEntry* e = VehicleClass(cls))
        if (const ParamEntry* d = e->FindEntry("displayName"))
        {
            RString s = *d;
            if (s.GetLength() > 0)
                return (const char*)s;
        }
    return cls ? cls : "";
}
float Ground(const Vector3& p)
{
    return GLOB_LAND ? GLOB_LAND->RoadSurfaceYAboveWater(p.X(), p.Z()) : p.Y();
}
std::string NowText()
{
    std::time_t now = std::time(nullptr);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    char buf[64];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmv);
    return buf;
}
bool IsTemplateFile(const std::filesystem::path& p)
{
    const std::string ext = FilesystemPathToUtf8(p.extension());
    return stricmp(ext.c_str(), kExt) == 0 || stricmp(ext.c_str(), kForkExt) == 0;
}
} // namespace

unsigned long long Fingerprint(const ArcadeTemplate& t)
{
    ArcadeTemplate copy = t; // saving compacts ids: never on the live template
    const std::string s = SaveText(copy);
    unsigned long long h = 1469598103934665603ULL; // FNV-1a
    for (unsigned char c : s)
    {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h ^ (unsigned long long)s.size();
}

// ------------------------------------------------------------------ undo / redo

void UndoHistory::Reset(const ArcadeTemplate& t, const void* owner)
{
    _undo.clear();
    _redo.clear();
    _committed = t;
    _hash = Fingerprint(t);
    _owner = owner;
    _valid = true;
}

bool UndoHistory::Commit(const ArcadeTemplate& t)
{
    if (!_valid)
    {
        Reset(t, _owner);
        return false;
    }
    const unsigned long long h = Fingerprint(t);
    if (h == _hash)
        return false;
    _undo.push_back(_committed);
    if (_undo.size() > MaxSteps)
        _undo.erase(_undo.begin());
    _redo.clear();
    _committed = t;
    _hash = h;
    return true;
}

bool UndoHistory::Step(ArcadeTemplate& t, std::vector<ArcadeTemplate>& from, std::vector<ArcadeTemplate>& to)
{
    Commit(t); // an edit not yet committed is a step of its own
    if (from.empty())
        return false;
    to.push_back(t);
    t = from.back();
    from.pop_back();
    _committed = t;
    _hash = Fingerprint(t);
    return true;
}

bool UndoHistory::Undo(ArcadeTemplate& t)
{
    return Step(t, _undo, _redo);
}

bool UndoHistory::Redo(ArcadeTemplate& t)
{
    // Commit() inside Step() would clear the redo list on a pending edit: that is right, an edit
    // made after an undo ends the redo branch
    return Step(t, _redo, _undo);
}

// ------------------------------------------------------------------ selection, summary

bool ExtractSelection(ArcadeTemplate& src, ArcadeTemplate& out)
{
    out.Clear();
    out.intel = src.intel;
    std::set<int> ids;
    std::set<std::string> markers;
    std::set<int> syncs;
    for (int i = 0; i < src.groups.Size(); i++)
    {
        ArcadeGroupInfo& g = src.groups[i];
        bool any = false;
        for (int j = 0; j < g.units.Size(); j++)
            any = any || g.units[j].selected;
        if (!any)
            continue; // a route alone belongs to its group
        const int k = out.groups.Add();
        ArcadeGroupInfo& d = out.groups[k];
        d.side = g.side;
        for (int j = 0; j < g.units.Size(); j++)
            if (g.units[j].selected)
            {
                d.units.Add(g.units[j]);
                ids.insert(g.units[j].id);
                for (int m = 0; m < g.units[j].markers.Size(); m++)
                    markers.insert((const char*)g.units[j].markers[m]);
            }
        // the group's route and its own triggers come with it
        for (int j = 0; j < g.waypoints.Size(); j++)
        {
            d.waypoints.Add(g.waypoints[j]);
            for (int s = 0; s < g.waypoints[j].synchronizations.Size(); s++)
                syncs.insert(g.waypoints[j].synchronizations[s]);
        }
        for (int j = 0; j < g.sensors.Size(); j++)
            d.sensors.Add(g.sensors[j]);
        SelectLeader(d);
    }
    for (int i = 0; i < src.emptyVehicles.Size(); i++)
        if (src.emptyVehicles[i].selected)
        {
            out.emptyVehicles.Add(src.emptyVehicles[i]);
            ids.insert(src.emptyVehicles[i].id);
        }
    for (int i = 0; i < src.sensors.Size(); i++)
    {
        const ArcadeSensorInfo& s = src.sensors[i];
        bool take = s.selected || (s.idVehicle >= 0 && ids.count(s.idVehicle));
        for (int k = 0; !take && k < s.synchronizations.Size(); k++)
            take = syncs.count(s.synchronizations[k]) > 0;
        if (take)
            out.sensors.Add(s);
    }
    for (int i = 0; i < src.markers.Size(); i++)
        if (src.markers[i].selected || markers.count((const char*)src.markers[i].name))
            out.markers.Add(src.markers[i]);

    // references to what stays behind are cut (a waypoint keeps its place)
    for (int i = 0; i < out.groups.Size(); i++)
        for (int j = 0; j < out.groups[i].waypoints.Size(); j++)
        {
            ArcadeWaypointInfo& w = out.groups[i].waypoints[j];
            if (w.id >= 0 && !ids.count(w.id))
                w.id = -1;
            w.idStatic = -1;
        }
    for (int i = 0; i < out.sensors.Size(); i++)
    {
        if (out.sensors[i].idVehicle >= 0 && !ids.count(out.sensors[i].idVehicle))
            out.sensors[i].idVehicle = -1;
        out.sensors[i].idStatic = -1;
    }
    out.nextVehId = src.nextVehId;
    out.nextSyncId = src.nextSyncId;
    out.CheckSynchro();
    out.Compact();
    out.ClearSelection();
    return out.groups.Size() + out.emptyVehicles.Size() + out.sensors.Size() + out.markers.Size() > 0;
}

Summary Summarize(const ArcadeTemplate& t)
{
    Summary s;
    int bySide[16] = {};
    const ParamEntry* man = VehicleClass("Man");
    auto isMan = [&](const char* cls) {
        const ParamEntry* e = VehicleClass(cls);
        if (!e || !man || !e->IsClass() || !man->IsClass())
            return false;
        return e->GetClassInterface()->IsDerivedFrom(*man->GetClassInterface());
    };
    for (int i = 0; i < t.groups.Size(); i++)
    {
        const ArcadeGroupInfo& g = t.groups[i];
        s.groups++;
        s.waypoints += g.waypoints.Size();
        s.triggers += g.sensors.Size();
        for (int j = 0; j < g.units.Size(); j++)
        {
            if (isMan(g.units[j].vehicle))
                s.men++;
            else
                s.vehicles++;
            if ((int)g.units[j].side >= 0 && (int)g.units[j].side < 16)
                bySide[(int)g.units[j].side]++;
        }
    }
    s.vehicles += t.emptyVehicles.Size();
    s.triggers += t.sensors.Size();
    s.markers = t.markers.Size();
    int best = 0;
    for (int k = 0; k < 4; k++)
        if (bySide[k] > best)
            best = bySide[k], s.side = k;
    return s;
}

std::string SummaryText(const Summary& s)
{
    std::string r;
    auto part = [&](int n, const char* one, const char* many) {
        if (n <= 0)
            return;
        if (!r.empty())
            r += ", ";
        r += std::to_string(n) + " " + (n == 1 ? one : many);
    };
    part(s.men, "man", "men");
    part(s.vehicles, "vehicle", "vehicles");
    part(s.waypoints, "waypoint", "waypoints");
    part(s.triggers, "trigger", "triggers");
    part(s.markers, "marker", "markers");
    return r.empty() ? std::string("empty") : r;
}

// ------------------------------------------------------------------ composition templates

std::string TemplatesDir()
{
    return std::string((const char*)GetUserDirectory()) + "EditorTemplates\\";
}

std::vector<TemplateInfo> ListTemplates(const std::string& dirIn)
{
    std::vector<TemplateInfo> list;
    std::error_code ec;
    const std::filesystem::path dir = FilesystemPathFromUtf8(dirIn.empty() ? TemplatesDir() : dirIn);
    if (!std::filesystem::is_directory(dir, ec))
        return list;
    std::vector<std::pair<std::filesystem::file_time_type, std::string>> files;
    for (const auto& e : std::filesystem::directory_iterator(dir, ec))
    {
        if (!e.is_regular_file(ec) || !IsTemplateFile(e.path()))
            continue;
        files.emplace_back(e.last_write_time(ec), FilesystemPathToUtf8(e.path()));
    }
    std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) {
        return a.first != b.first ? a.first > b.first : a.second > b.second;
    });
    for (const auto& f : files)
    {
        ParamArchiveLoad ar(f.second.c_str());
        TemplateInfo ti;
        ti.file = f.second;
        RString name, desc, created, world;
        int side = -1;
        ar.Serialize("tplName", name, 1, RString());
        ar.Serialize("tplDescription", desc, 1, RString());
        ar.Serialize("tplCreated", created, 1, RString());
        ar.Serialize("tplWorld", world, 1, RString());
        ar.Serialize("tplSide", side, 1, -1);
        ti.name = (const char*)name;
        ti.description = (const char*)desc;
        ti.created = (const char*)created;
        ti.world = (const char*)world;
        ti.side = side;
        int v = 0;
        ar.Serialize("tplMen", v, 1, 0), ti.sum.men = v;
        ar.Serialize("tplVehicles", v, 1, 0), ti.sum.vehicles = v;
        ar.Serialize("tplGroups", v, 1, 0), ti.sum.groups = v;
        ar.Serialize("tplWaypoints", v, 1, 0), ti.sum.waypoints = v;
        ar.Serialize("tplTriggers", v, 1, 0), ti.sum.triggers = v;
        ar.Serialize("tplMarkers", v, 1, 0), ti.sum.markers = v;
        ti.sum.side = side;
        if (ti.name.empty())
            ti.name = FilesystemPathToUtf8(FilesystemPathFromUtf8(f.second).stem());
        list.push_back(std::move(ti));
    }
    return list;
}

std::string SaveTemplate(ArcadeTemplate& t, const std::string& name, const std::string& description,
                         const std::string& pathIn)
{
    std::string path = pathIn;
    if (path.empty())
    {
        const std::string dir = TemplatesDir();
        CreateDirectoryUtf8(dir.c_str());
        std::time_t now = std::time(nullptr);
        std::tm tmv{};
#ifdef _WIN32
        localtime_s(&tmv, &now);
#else
        localtime_r(&now, &tmv);
#endif
        char fname[96];
        strftime(fname, sizeof(fname), "tpl_%Y%m%d_%H%M%S", &tmv);
        path = dir + fname + kExt;
        std::error_code ec;
        for (int k = 2; std::filesystem::exists(FilesystemPathFromUtf8(path), ec); k++)
            path = dir + fname + "_" + std::to_string(k) + kExt;
    }

    const Summary s = Summarize(t);
    ParamArchiveSave ar(MissionsVersion);
    ATSParams params;
    ar.SetParams(&params);
    RString rName(name.c_str()), rDesc(description.c_str()), rCreated(NowText().c_str()),
        rWorld(Glob.header.worldname);
    int side = s.side, men = s.men, veh = s.vehicles, grp = s.groups, wp = s.waypoints, trg = s.triggers,
        mk = s.markers;
    ar.Serialize("tplName", rName, 1);
    ar.Serialize("tplDescription", rDesc, 1);
    ar.Serialize("tplCreated", rCreated, 1);
    ar.Serialize("tplWorld", rWorld, 1);
    ar.Serialize("tplSide", side, 1);
    ar.Serialize("tplMen", men, 1);
    ar.Serialize("tplVehicles", veh, 1);
    ar.Serialize("tplGroups", grp, 1);
    ar.Serialize("tplWaypoints", wp, 1);
    ar.Serialize("tplTriggers", trg, 1);
    ar.Serialize("tplMarkers", mk, 1);
    ArcadeTemplate copy = t; // saving compacts ids
    if (ar.Serialize("Mission", copy, 1) != LSOK)
        return std::string();
    return ar.Save(path.c_str()) == LSOK ? path : std::string();
}

bool LoadTemplate(const std::string& file, ArcadeTemplate& out)
{
    // binarized first, then text, as the editor loads a mission.sqm (UIMapDisplay.cpp)
    ATSParams params;
    ParamArchiveLoad ar;
    ar.SetParams(&params);
    if (!ar.LoadBin(file.c_str()) && ar.Load(file.c_str()) != LSOK)
        return false;
    return ar.Serialize("Mission", out, 1) == LSOK;
}

bool DeleteTemplate(const std::string& file)
{
    std::error_code ec;
    return std::filesystem::remove(FilesystemPathFromUtf8(file), ec);
}

namespace
{
bool ClassExists(const std::string& cls)
{
    const ParamClass* cfg = Pars.GetClass("CfgVehicles");
    return cfg && cfg->FindEntry(cls.c_str()) != nullptr;
}
} // namespace

std::string ClassForSide(const std::string& cls, int side)
{
    const char letter = side == 1 ? 'W' : side == 0 ? 'E' : side == 2 ? 'G' : 0;
    if (!letter)
        return cls;
    // soldiers: Soldier<W|E|G>..., Officer<W|E|G>...
    for (const char* stem : {"Soldier", "Officer"})
    {
        std::string low = cls, ls = stem;
        for (char& c : low)
            c = (char)tolower((unsigned char)c);
        for (char& c : ls)
            c = (char)tolower((unsigned char)c);
        const size_t at = low.find(ls);
        if (at == std::string::npos || at + ls.size() >= cls.size())
            continue;
        const char cur = (char)toupper((unsigned char)cls[at + ls.size()]);
        if (cur != 'W' && cur != 'E' && cur != 'G')
            continue;
        std::string c2 = cls;
        c2[at + ls.size()] = letter;
        if (ClassExists(c2))
            return c2;
    }
    // common vehicles: west / east / resistance
    static const char* const kRows[][3] = {
        {"M1Abrams", "T80", "T72"}, {"M60", "T72", "T72"},  {"M113", "BMP", "BMP"},
        {"HMMWV", "UAZ", "UAZ"},    {"Truck5t", "Ural", "Ural"}, {"Truck5tOpen", "Ural", "Ural"},
    };
    for (const auto& row : kRows)
        for (int k = 0; k < 3; k++)
            if (stricmp(cls.c_str(), row[k]) == 0)
            {
                const int col = side == 1 ? 0 : side == 0 ? 1 : 2;
                return ClassExists(row[col]) ? std::string(row[col]) : cls;
            }
    return cls;
}

void Place(ArcadeTemplate& dst, ArcadeTemplate tpl, Vector3Par pos, float rotRad, int side, float spread)
{
    Vector3 sum = VZero;
    int count = 0;
    tpl.CalculateCenter(sum, count, false);
    if (count == 0)
        return;
    const Vector3 c = sum / (float)count;
    if (fabsf(rotRad) > 1e-4f)
        tpl.Rotate(c, rotRad, false);
    tpl.AddOffset(Vector3(pos.X() - c.X(), 0, pos.Z() - c.Z()));
    static std::mt19937 rng((unsigned)std::time(nullptr));
    std::uniform_real_distribution<float> uni(-1.0f, 1.0f);
    for (int i = 0; i < tpl.groups.Size(); i++)
    {
        ArcadeGroupInfo& g = tpl.groups[i];
        if (spread > 0.5f)
            g.AddOffset(Vector3(uni(rng) * spread, 0, uni(rng) * spread));
        if (side >= 0 && side <= 3)
        {
            g.side = (TargetSide)side;
            for (int j = 0; j < g.units.Size(); j++)
            {
                ArcadeUnitInfo& u = g.units[j];
                u.side = (TargetSide)side;
                const std::string c2 = ClassForSide((const char*)u.vehicle, side);
                if (stricmp(c2.c_str(), u.vehicle) != 0)
                {
                    u.vehicle = c2.c_str();
                    RString iconName = Pars >> "CfgVehicles" >> u.vehicle >> "icon";
                    u.icon = GlobLoadTexture(GetPictureName(iconName));
                }
            }
        }
    }

    // on the ground where it lands
    if (GLOB_LAND)
    {
        for (int i = 0; i < tpl.groups.Size(); i++)
        {
            ArcadeGroupInfo& g = tpl.groups[i];
            for (int j = 0; j < g.units.Size(); j++)
                g.units[j].position[1] = Ground(g.units[j].position);
            for (int j = 0; j < g.waypoints.Size(); j++)
                g.waypoints[j].position[1] = Ground(g.waypoints[j].position);
            for (int j = 0; j < g.sensors.Size(); j++)
                g.sensors[j].position[1] = Ground(g.sensors[j].position);
        }
        for (int i = 0; i < tpl.emptyVehicles.Size(); i++)
            tpl.emptyVehicles[i].position[1] = Ground(tpl.emptyVehicles[i].position);
        for (int i = 0; i < tpl.sensors.Size(); i++)
            tpl.sensors[i].position[1] = Ground(tpl.sensors[i].position);
        for (int i = 0; i < tpl.markers.Size(); i++)
            tpl.markers[i].position[1] = Ground(tpl.markers[i].position);
    }

    dst.ClearSelection();
    const int g0 = dst.groups.Size(), v0 = dst.emptyVehicles.Size(), s0 = dst.sensors.Size(),
              m0 = dst.markers.Size();
    dst.Merge(tpl); // Merge never brings a second player (it clears the flag) and makes names unique
    for (int i = g0; i < dst.groups.Size(); i++)
    {
        dst.groups[i].Select(true);
        for (int j = 0; j < dst.groups[i].waypoints.Size(); j++)
            dst.groups[i].waypoints[j].selected = false;
    }
    for (int i = v0; i < dst.emptyVehicles.Size(); i++)
        dst.emptyVehicles[i].selected = true;
    for (int i = s0; i < dst.sensors.Size(); i++)
        dst.sensors[i].selected = true;
    for (int i = m0; i < dst.markers.Size(); i++)
        dst.markers[i].selected = true;
}

// ------------------------------------------------------------------ clipboard in the profile

void SaveClipboard()
{
    ArcadeTemplate& clip = GetGClipboard();
    const std::string dir = TemplatesDir();
    CreateDirectoryUtf8(dir.c_str());
    ParamArchiveSave ar(MissionsVersion);
    ATSParams params;
    ar.SetParams(&params);
    ArcadeTemplate copy = clip;
    if (ar.Serialize("Mission", copy, 1) == LSOK)
        ar.Save((dir + "_clipboard.sqm").c_str());
}

bool LoadClipboardIfEmpty()
{
    ArcadeTemplate& clip = GetGClipboard();
    if (clip.groups.Size() + clip.emptyVehicles.Size() + clip.sensors.Size() + clip.markers.Size() > 0)
        return false;
    const std::string path = TemplatesDir() + "_clipboard.sqm";
    std::error_code ec;
    if (!std::filesystem::exists(FilesystemPathFromUtf8(path), ec))
        return false;
    ArcadeTemplate t;
    if (!LoadTemplate(path, t))
        return false;
    clip = t;
    return true;
}

// ------------------------------------------------------------------ the mission check

void CheckMission(ArcadeTemplate& t, bool multiplayer, std::vector<Issue>& out)
{
    out.clear();
    auto add = [&](int sev, std::string text, const Vector3* p) {
        Issue is;
        is.severity = sev;
        is.text = std::move(text);
        is.hasPos = p != nullptr;
        is.pos = p ? *p : VZero;
        out.push_back(std::move(is));
    };
    // the player / playable units
    if (!multiplayer && !t.FindPlayer())
        add(2, Loc("STR_OP_EDN_CHK_NOPLAYER", "There is no player unit."), nullptr);
    if (multiplayer)
    {
        bool any = false;
        for (int i = 0; i < t.groups.Size() && !any; i++)
            for (int j = 0; j < t.groups[i].units.Size() && !any; j++)
                any = t.groups[i].units[j].player != APNonplayable;
        if (!any)
            add(2, Loc("STR_OP_EDN_CHK_NOPLAYABLE", "There is no playable unit."), nullptr);
    }
    // names used twice
    std::map<std::string, int> names;
    auto noteName = [&](const RString& n) {
        if (n.GetLength() == 0)
            return;
        std::string k = (const char*)n;
        for (char& c : k)
            c = (char)tolower((unsigned char)c);
        names[k]++;
    };
    for (int i = 0; i < t.groups.Size(); i++)
        for (int j = 0; j < t.groups[i].units.Size(); j++)
            noteName(t.groups[i].units[j].name);
    for (int i = 0; i < t.emptyVehicles.Size(); i++)
        noteName(t.emptyVehicles[i].name);
    for (const auto& kv : names)
        if (kv.second > 1)
            add(2, Fmt("STR_OP_EDN_CHK_DUPNAME", "The name '%s' is used more than once.", kv.first.c_str()), nullptr);

    // triggers without effect / that never fire
    auto sensorLabel = [&](const ArcadeSensorInfo& s) {
        if (s.text.GetLength() > 0)
            return std::string((const char*)s.text);
        if (s.name.GetLength() > 0)
            return std::string((const char*)s.name);
        return Loc("STR_OP_EDN_TRIGGER", "trigger");
    };
    // the effects' sound and music default to "$NONE$", not ""
    auto given = [](const RString& v) { return v.GetLength() > 0 && stricmp(v, "$NONE$") != 0; };
    auto checkSensor = [&](const ArcadeSensorInfo& s) {
        const bool hasEffect = s.expActiv.GetLength() > 0 || s.expDesactiv.GetLength() > 0 ||
                               s.synchronizations.Size() > 0 || s.type != ASTNone || given(s.effects.sound) ||
                               given(s.effects.voice) || given(s.effects.soundEnv) || given(s.effects.soundDet) ||
                               given(s.effects.track) ||
                               s.effects.title.GetLength() > 0 || s.effects.cameraEffect.GetLength() > 0 ||
                               s.name.GetLength() > 0;
        if (!hasEffect)
            add(1, Fmt("STR_OP_EDN_CHK_TRIGNOEFFECT", "Trigger '%s' does nothing when it fires.", sensorLabel(s).c_str()),
                &s.position);
        const bool cond = s.expCond.GetLength() > 0 && stricmp(s.expCond, "this") != 0;
        if (s.activationBy == ASANone && !cond && s.idVehicle < 0 && s.idStatic < 0)
            add(1, Fmt("STR_OP_EDN_CHK_TRIGNEVER", "Trigger '%s' has no activation and no condition: it never fires.",
                       sensorLabel(s).c_str()),
                &s.position);
    };
    for (int i = 0; i < t.sensors.Size(); i++)
        checkSensor(t.sensors[i]);
    for (int i = 0; i < t.groups.Size(); i++)
        for (int j = 0; j < t.groups[i].sensors.Size(); j++)
            checkSensor(t.groups[i].sensors[j]);

    // waypoints to targets that are gone
    for (int i = 0; i < t.groups.Size(); i++)
        for (int j = 0; j < t.groups[i].waypoints.Size(); j++)
        {
            const ArcadeWaypointInfo& w = t.groups[i].waypoints[j];
            char n[16];
            snprintf(n, sizeof(n), "%d", j + 1);
            int ig, iu;
            if (w.id >= 0 && !t.FindUnit(w.id, ig, iu))
                add(1, Fmt("STR_OP_EDN_CHK_WPTARGET", "Waypoint %s points at a unit that no longer exists.", n),
                    &w.position);
            if (w.type == ACGETIN && w.id < 0 && w.idStatic < 0)
                add(1, Fmt("STR_OP_EDN_CHK_GETIN", "Get-in waypoint %s is not on a vehicle.", n), &w.position);
        }

    // units tied to markers that are gone; empty vehicles nobody can use
    auto checkUnit = [&](const ArcadeUnitInfo& u) {
        for (int m = 0; m < u.markers.Size(); m++)
            if (!t.FindMarker(u.markers[m]))
                add(1,
                    Fmt("STR_OP_EDN_CHK_MARKER", "%s is placed on marker '%s', which does not exist.",
                        DisplayName(u.vehicle).c_str(), (const char*)u.markers[m]),
                    &u.position);
    };
    for (int i = 0; i < t.groups.Size(); i++)
        for (int j = 0; j < t.groups[i].units.Size(); j++)
            checkUnit(t.groups[i].units[j]);
    for (int i = 0; i < t.emptyVehicles.Size(); i++)
    {
        const ArcadeUnitInfo& u = t.emptyVehicles[i];
        checkUnit(u);
        const ParamEntry* e = VehicleClass(u.vehicle);
        const bool crewed = e && (e->ReadValue("hasDriver", false) || e->ReadValue("hasGunner", false) ||
                                  e->ReadValue("hasCommander", false));
        if (crewed && u.lock == LSLocked)
            add(1, Fmt("STR_OP_EDN_CHK_LOCKED", "Empty %s is locked: nobody can get in.", DisplayName(u.vehicle).c_str()),
                &u.position);
    }
    // the stock rule set as the last word (what Preview needs)
    if (out.empty() && !t.IsConsistent(nullptr, multiplayer))
        add(2, Loc("STR_OP_EDN_CHK_INCONSISTENT", "The mission is inconsistent (Preview will say why)."), nullptr);
    std::stable_sort(out.begin(), out.end(), [](const Issue& a, const Issue& b) { return a.severity > b.severity; });
}

int CountErrors(const std::vector<Issue>& issues)
{
    int n = 0;
    for (const Issue& i : issues)
        n += i.severity >= 2 ? 1 : 0;
    return n;
}
} // namespace Poseidon::EditorOps
