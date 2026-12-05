// Mission editor operations (EditorOps, ported from the VBS1 Remastered fork): undo / redo, the
// composition-template round trip, the mission check, the optional unit description key, and a stock mission.sqm through load and save.
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/AI/ArcadeTemplate.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/SaveVersion.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Serialization/ParamArchive.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/UI/Editor/EditorScreen.hpp>
#include <Poseidon/UI/Map/EditorOps.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace Poseidon;

namespace
{
// The classes a test mission uses, so loading reads their (empty) icon and mapSize instead of
// complaining about a config the unit tests do not load.
void DeclareVehicleClasses(const std::set<std::string>& classes)
{
    ParamClass* cfg = Pars.GetClass("CfgVehicles") ? const_cast<ParamClass*>(Pars.GetClass("CfgVehicles"))
                                                   : Pars.AddClass("CfgVehicles");
    for (const std::string& c : classes)
        if (!cfg->FindEntry(c.c_str()))
        {
            ParamClass* cls = cfg->AddClass(c.c_str());
            cls->Add("icon", RString(""));
            cls->Add("mapSize", 0.0f);
            cls->Add("displayName", RString(c.c_str()));
        }
}

ArcadeUnitInfo MakeUnit(int id, const char* cls, float x, float z, bool player = false)
{
    ArcadeUnitInfo u;
    u.id = id;
    u.vehicle = cls;
    u.side = TWest;
    u.position = Vector3(x, 0, z);
    u.leader = false;
    if (player)
        u.player = APPlayerCommander;
    return u;
}

// two groups, one empty vehicle, one trigger
ArcadeTemplate MakeMission()
{
    DeclareVehicleClasses({"SoldierWB", "SoldierWG", "M113"});
    ArcadeTemplate t;
    for (int g = 0; g < 2; g++)
    {
        const int k = t.groups.Add();
        ArcadeGroupInfo& gi = t.groups[k];
        gi.side = TWest;
        for (int u = 0; u < 3; u++)
        {
            ArcadeUnitInfo ui = MakeUnit(g * 3 + u, u == 0 ? "SoldierWG" : "SoldierWB", 1000.0f + g * 50, 1000.0f + u * 5,
                                         g == 0 && u == 0);
            ui.leader = u == 0;
            gi.units.Add(ui);
        }
        const int w = gi.waypoints.Add();
        gi.waypoints[w].position = Vector3(1200.0f + g * 50, 0, 1200);
    }
    t.emptyVehicles.Add(MakeUnit(6, "M113", 1100, 1100));
    t.emptyVehicles[0].side = TEmpty;
    const int s = t.sensors.Add();
    t.sensors[s].position = Vector3(1300, 0, 1300);
    t.sensors[s].a = t.sensors[s].b = 50;
    t.sensors[s].expActiv = "hint \"go\"";
    t.nextVehId = 7;
    return t;
}

std::string SaveText(ArcadeTemplate t)
{
    ParamArchiveSave ar(MissionsVersion);
    ATSParams params;
    ar.SetParams(&params);
    REQUIRE(ar.Serialize("Mission", t, 1) == LSOK);
    QOStream out;
    ar.GetParamFile()->Save(out, 0);
    return std::string(out.str(), out.pcount());
}

bool LoadText(const std::string& text, ArcadeTemplate& t, const std::filesystem::path& file)
{
    {
        std::ofstream f(file, std::ios::binary);
        f << text;
    }
    return EditorOps::LoadTemplate(file.string(), t);
}

std::filesystem::path TempDir(const char* name)
{
    const std::filesystem::path dir = std::filesystem::current_path() / "tmp" / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("Editor undo / redo walks whole-template snapshots", "[UI][Map][editor]")
{
    ArcadeTemplate t = MakeMission();
    EditorOps::UndoHistory h;
    h.Reset(t, &t);
    const unsigned long long h0 = EditorOps::Fingerprint(t);

    CHECK_FALSE(h.Commit(t)); // nothing changed
    CHECK_FALSE(h.CanUndo());

    // the selection is not part of the mission: selecting is not an undo step
    t.groups[0].units[1].selected = true;
    CHECK_FALSE(h.Commit(t));
    t.ClearSelection();

    // step 1: move a unit
    t.groups[0].units[1].position = Vector3(2000, 0, 2000);
    CHECK(h.Commit(t));
    const unsigned long long h1 = EditorOps::Fingerprint(t);
    CHECK(h1 != h0);
    // step 2: delete the empty vehicle, left uncommitted: Undo commits it first
    t.emptyVehicles.Delete(0);
    const unsigned long long h2 = EditorOps::Fingerprint(t);

    REQUIRE(h.Undo(t));
    CHECK(EditorOps::Fingerprint(t) == h1);
    CHECK(t.emptyVehicles.Size() == 1);
    REQUIRE(h.Undo(t));
    CHECK(EditorOps::Fingerprint(t) == h0);
    CHECK_FALSE(h.Undo(t));

    REQUIRE(h.Redo(t));
    CHECK(EditorOps::Fingerprint(t) == h1);
    REQUIRE(h.Redo(t));
    CHECK(EditorOps::Fingerprint(t) == h2);
    CHECK_FALSE(h.Redo(t));

    // an edit after an undo ends the redo branch
    REQUIRE(h.Undo(t));
    t.groups[1].units[2].azimut = 90;
    CHECK(h.Commit(t));
    CHECK_FALSE(h.CanRedo());

    // the history is bounded
    for (int i = 0; i < (int)EditorOps::UndoHistory::MaxSteps + 10; i++)
    {
        t.groups[1].units[2].azimut = (float)i;
        h.Commit(t);
    }
    CHECK(h.UndoSteps() == EditorOps::UndoHistory::MaxSteps);
}

TEST_CASE("Editor composition template round trip", "[UI][Map][editor]")
{
    const std::filesystem::path dir = TempDir("editor-templates");
    ArcadeTemplate t = MakeMission();
    // select the second group and the empty vehicle
    t.groups[1].Select(true);
    t.emptyVehicles[0].selected = true;

    ArcadeTemplate sel;
    REQUIRE(EditorOps::ExtractSelection(t, sel));
    CHECK(sel.groups.Size() == 1);
    CHECK(sel.groups[0].units.Size() == 3);
    CHECK(sel.groups[0].waypoints.Size() == 1);
    CHECK(sel.emptyVehicles.Size() == 1);
    CHECK(sel.sensors.Size() == 0); // the trigger was not selected and is not tied to them

    const std::string path = EditorOps::SaveTemplate(sel, "Rifle squad", "test", (dir / "a.optpl").string());
    REQUIRE_FALSE(path.empty());

    const auto list = EditorOps::ListTemplates(dir.string() + "/");
    REQUIRE(list.size() == 1);
    CHECK(list[0].name == "Rifle squad");
    CHECK(list[0].description == "test");
    CHECK(list[0].sum.groups == 1);
    CHECK(list[0].sum.men + list[0].sum.vehicles == 4);

    ArcadeTemplate loaded;
    REQUIRE(EditorOps::LoadTemplate(list[0].file, loaded));
    CHECK(EditorOps::Fingerprint(loaded) == EditorOps::Fingerprint(sel));

    // placed twice into the mission at another spot: new ids, no second player, centred there
    ArcadeTemplate dst = MakeMission();
    const int groups0 = dst.groups.Size();
    EditorOps::Place(dst, loaded, Vector3(5000, 0, 5000), 0);
    EditorOps::Place(dst, loaded, Vector3(6000, 0, 6000), 0);
    CHECK(dst.groups.Size() == groups0 + 2);
    CHECK(dst.emptyVehicles.Size() == 3);
    std::set<int> ids;
    int players = 0;
    for (int i = 0; i < dst.groups.Size(); i++)
        for (int j = 0; j < dst.groups[i].units.Size(); j++)
        {
            ids.insert(dst.groups[i].units[j].id);
            players += dst.groups[i].units[j].player == APPlayerCommander ? 1 : 0;
        }
    for (int i = 0; i < dst.emptyVehicles.Size(); i++)
        ids.insert(dst.emptyVehicles[i].id);
    CHECK(ids.size() == 7 + 4 + 4); // 7 ids in the mission, 3 men and a vehicle per placement
    CHECK(players == 1);
    Vector3 sum = VZero;
    int count = 0;
    dst.groups[groups0 + 1].CalculateCenter(sum, count, false);
    REQUIRE(count > 0);
    CHECK(fabsf(sum.X() / count - 6000) < 300);
    CHECK(fabsf(sum.Z() / count - 6000) < 300);
    // the placed items are the selection
    CHECK(dst.groups[groups0 + 1].units[0].selected);
    CHECK_FALSE(dst.groups[0].units[0].selected);

    REQUIRE(EditorOps::DeleteTemplate(list[0].file));
    CHECK(EditorOps::ListTemplates(dir.string() + "/").empty());
}

TEST_CASE("Editor mission check finds the stock mistakes", "[UI][Map][editor]")
{
    ArcadeTemplate t = MakeMission();
    std::vector<EditorOps::Issue> issues;
    t.sensors[0].expActiv = "";            // a trigger that does nothing ...
    t.sensors[0].activationBy = ASANone;   // ... and never fires
    t.groups[0].units[1].name = "alpha";   // a name used twice
    t.groups[1].units[1].name = "Alpha";
    EditorOps::CheckMission(t, false, issues);
    std::string found;
    for (const auto& is : issues)
        found += std::to_string(is.severity) + ": " + is.text + "; ";
    INFO(found);
    CHECK(EditorOps::CountErrors(issues) == 1); // the duplicate name
    CHECK(issues.size() >= 3);
    CHECK(issues[0].severity == 2); // errors first

    // no player in single player is an error
    t.groups[0].units[0].player = APNonplayable;
    EditorOps::CheckMission(t, false, issues);
    CHECK(EditorOps::CountErrors(issues) == 2);
}

TEST_CASE("Unit description key is optional and round-trips", "[UI][Map][editor][sqm]")
{
    const std::filesystem::path dir = TempDir("editor-description");
    ArcadeTemplate t = MakeMission();
    const std::string plain = SaveText(t);
    CHECK(plain.find("description") == std::string::npos); // nothing new written when unset

    t.groups[0].units[1].description = "Alpha 1-2 Medic";
    const std::string text = SaveText(t);
    CHECK(text.find("description=\"Alpha 1-2 Medic\"") != std::string::npos);
    ArcadeTemplate back;
    REQUIRE(LoadText(text, back, dir / "m.sqm"));
    CHECK(std::string((const char*)back.groups[0].units[1].description) == "Alpha 1-2 Medic");
    CHECK(back.groups[0].units[0].description.GetLength() == 0);
    // a copy keeps it (ArcadeUnitInfo has a hand-written copy constructor)
    ArcadeUnitInfo copy(back.groups[0].units[1]);
    CHECK(std::string((const char*)copy.description) == "Alpha 1-2 Medic");
}

namespace
{
// The stock missions ship in PBOs; their mission.sqm is a stored entry. Deliberately local and tiny
// (a second reader beside the engine's FileBank machinery, which wants a running file server).
std::string ReadStoredPboEntry(const std::filesystem::path& pbo, const char* wanted)
{
    std::ifstream f(pbo, std::ios::binary);
    if (!f)
        return {};
    std::vector<char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    size_t at = 0;
    struct Entry
    {
        std::string name;
        uint32_t mime, size;
    };
    std::vector<Entry> entries;
    auto readName = [&]() {
        std::string s;
        while (at < data.size() && data[at])
            s += data[at++];
        at++;
        return s;
    };
    auto u32 = [&]() {
        uint32_t v = 0;
        if (at + 4 <= data.size())
            memcpy(&v, &data[at], 4);
        at += 4;
        return v;
    };
    for (bool first = true; at < data.size(); first = false)
    {
        Entry e;
        e.name = readName();
        e.mime = u32();
        u32(); // original size
        u32(); // reserved
        u32(); // time
        e.size = u32();
        if (first && e.name.empty() && e.mime == 0x56657273) // 'Vers' header: properties follow
        {
            while (at < data.size() && !readName().empty())
                readName();
            continue;
        }
        if (e.name.empty())
            break;
        entries.push_back(e);
    }
    for (const Entry& e : entries)
    {
        std::string lower = e.name;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (lower == wanted && e.mime == 0 && at + e.size <= data.size())
            return std::string(&data[at], e.size);
        at += e.size;
    }
    return {};
}

std::filesystem::path StockMissionPbo()
{
    if (const char* dir = std::getenv("OFPR_GAME_DIR"))
    {
        const auto p = std::filesystem::path(dir) / "Missions" / "01TakeTheCar.ABEL.pbo";
        if (std::filesystem::exists(p))
            return p;
    }
    for (const char* root : {"D:/SteamLibrary/steamapps/common", "C:/Program Files (x86)/Steam/steamapps/common",
                             "E:/SteamLibrary/steamapps/common"})
    {
        std::error_code ec;
        const auto p = std::filesystem::path(root) / "ARMA Cold War Assault" / "Missions" / "01TakeTheCar.ABEL.pbo";
        if (std::filesystem::exists(p, ec))
            return p;
    }
    return {};
}
} // namespace

TEST_CASE("A stock mission.sqm survives load and save unchanged in substance", "[UI][Map][editor][sqm]")
{
    const std::filesystem::path pbo = StockMissionPbo();
    if (pbo.empty())
        SKIP("ARMA Cold War Assault is not installed (stock missions are game data, not in the repository)");
    const std::string stock = ReadStoredPboEntry(pbo, "mission.sqm");
    REQUIRE_FALSE(stock.empty());

    const std::filesystem::path dir = TempDir("editor-stock-sqm");
    {
        std::ofstream f(dir / "mission.sqm", std::ios::binary);
        f << stock;
    }
    // as the editor loads a mission (UIMapDisplay.cpp): binarized first (the stock ones are), then
    // text; the stock file as text is what the checks below compare with
    ArcadeTemplate a;
    std::string stockText;
    int vehicles = 0;
    {
        ATSParams params;
        ParamArchiveLoad ar;
        ar.SetParams(&params);
        const std::string file = (dir / "mission.sqm").string();
        REQUIRE((ar.LoadBin(file.c_str()) || ar.Load(file.c_str()) == LSOK));
        QOStream out;
        ar.GetParamFile()->Save(out, 0);
        stockText.assign(out.str(), out.pcount());
        std::set<std::string> classes;
        const std::regex veh("vehicle=\"([^\"]+)\"");
        for (std::sregex_iterator it(stockText.begin(), stockText.end(), veh), e; it != e; ++it, ++vehicles)
            classes.insert((*it)[1].str());
        REQUIRE(vehicles > 0);
        DeclareVehicleClasses(classes);
        REQUIRE(ar.Serialize("Mission", a, 1) == LSOK);
    }
    REQUIRE(a.groups.Size() > 0);

    // what our editor writes: no key of ours on a stock mission, and stable on a second pass
    const std::string once = SaveText(a);
    // waypoints have a stock description= key; a unit's is ours and the stock file has none
    auto count = [](const std::string& text, const char* what) {
        int n = 0;
        for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            n++;
        return n;
    };
    CHECK(count(once, "description=") == count(stockText, "description="));
    ArcadeTemplate b;
    REQUIRE(LoadText(once, b, dir / "once.sqm"));
    const std::string twice = SaveText(b);
    CHECK(once == twice);
    CHECK(EditorOps::Fingerprint(a) == EditorOps::Fingerprint(b));

    // every unit came through: the stock file's vehicle entries are the Mission, Intro and Outro
    // sections together
    int units = 0;
    for (int i = 0; i < b.groups.Size(); i++)
        units += b.groups[i].units.Size();
    CHECK(units > 0);
    CHECK(units + b.emptyVehicles.Size() <= vehicles);

    // every key we write is one the stock file has (the stock game ignores the rest)
    std::set<std::string> ourKeys;
    const std::regex key("^\\s*([A-Za-z_][A-Za-z0-9_]*)(\\[\\])?=");
    {
        std::istringstream lines(once);
        std::string line;
        std::smatch m;
        while (std::getline(lines, line))
            if (std::regex_search(line, m, key))
                ourKeys.insert(m[1].str());
    }
    REQUIRE_FALSE(ourKeys.empty());
    std::string extra;
    for (const std::string& k : ourKeys)
        if (stockText.find(k + "=") == std::string::npos && stockText.find(k + "[]=") == std::string::npos)
            extra += k + " ";
    INFO("keys written that the stock file does not have: " << extra);
    CHECK(extra.empty());
}

// The editor screen (UI/Editor/EditorScreen) places templates onto another side, turned and spread,
// and undoes by snapshots of the same template the stock screen edits: what it saves must load back
// unchanged in either screen.
TEST_CASE("Editor screen: a template placed onto another side, turned and spread", "[UI][Map][editor]")
{
    DeclareVehicleClasses({"SoldierEB", "SoldierEG", "BMP"});
    ArcadeTemplate src = MakeMission();
    src.groups[1].Select(true);
    ArcadeTemplate sel;
    REQUIRE(EditorOps::ExtractSelection(src, sel));

    CHECK(EditorOps::ClassForSide("SoldierWB", 0) == "SoldierEB");
    CHECK(EditorOps::ClassForSide("SoldierWG", 0) == "SoldierEG");
    CHECK(EditorOps::ClassForSide("M113", 0) == "BMP");
    CHECK(EditorOps::ClassForSide("SoldierWB", -1) == "SoldierWB");     // as saved
    CHECK(EditorOps::ClassForSide("NoSuchClassW", 0) == "NoSuchClassW"); // nothing to swap to

    ArcadeTemplate dst = MakeMission();
    const int g0 = dst.groups.Size();
    EditorOps::Place(dst, sel, Vector3(4000, 0, 4000), 0.5f, (int)TEast, 50.0f);
    REQUIRE(dst.groups.Size() == g0 + 1);
    const ArcadeGroupInfo& g = dst.groups[g0];
    CHECK(g.side == TEast);
    for (int j = 0; j < g.units.Size(); j++)
    {
        CHECK(g.units[j].side == TEast);
        CHECK(strncmp((const char*)g.units[j].vehicle, "SoldierE", 8) == 0);
        // centred on the point, moved by at most the spread (plus the group's own extent)
        CHECK(fabsf(g.units[j].position.X() - 4000) < 50 + 60);
        CHECK(fabsf(g.units[j].position.Z() - 4000) < 50 + 60);
    }
}

TEST_CASE("Editor screen: a mission edited, undone and redone saves and loads unchanged", "[UI][Map][editor][sqm]")
{
    const std::filesystem::path dir = TempDir("editor-screen-sqm");
    ArcadeTemplate t = MakeMission();
    EditorOps::UndoHistory h;
    h.Reset(t, &t);

    // what the screen does: place a template from the selection, turn the selection, undo, redo
    t.groups[0].Select(true);
    ArcadeTemplate sel;
    REQUIRE(EditorOps::ExtractSelection(t, sel));
    EditorOps::Place(t, sel, Vector3(3000, 0, 3000), 0.25f, -1, 0);
    REQUIRE(h.Commit(t));
    Vector3 sum = VZero;
    int n = 0;
    t.CalculateCenter(sum, n, true);
    REQUIRE(n > 0);
    t.Rotate(sum / (float)n, 0.3f, true);
    REQUIRE(h.Commit(t));
    const unsigned long long edited = EditorOps::Fingerprint(t);
    REQUIRE(h.Undo(t));
    REQUIRE(h.Redo(t));
    CHECK(EditorOps::Fingerprint(t) == edited);

    // mission.sqm text: save, load, save again - the same mission, the same text
    const std::string text = SaveText(t);
    ArcadeTemplate loaded;
    REQUIRE(LoadText(text, loaded, dir / "mission.sqm"));
    CHECK(EditorOps::Fingerprint(loaded) == edited);
    CHECK(SaveText(loaded) == text);
    CHECK(loaded.groups.Size() == t.groups.Size());
    // no key the stock editor does not know
    CHECK(text.find("tpl") == std::string::npos);
}

// The run of 2026-11-29: a unit placed with the editor screen, then a click on the right panel's
// tab. The tab opens the panel, the map shrinks under the cursor, and the button comes up over the
// panel - no longer over a widget on the map. The map was asked again at the release, took the click
// as one on the empty map and cleared the selection, so the inspector said "Nothing selected" and
// Settings... never opened the unit window. The press now stays the screen's to its click.
TEST_CASE("Editor screen: a click on the panel tab keeps the placed unit selected", "[UI][Map][editor]")
{
    ArcadeTemplate t = MakeMission();
    t.ClearSelection();
    // place one unit the way the screen does: the placed item is the selection
    ArcadeTemplate one;
    {
        const int k = one.groups.Add();
        one.groups[k].side = TWest;
        ArcadeUnitInfo u = MakeUnit(0, "SoldierWB", 0, 0);
        u.leader = true;
        one.groups[k].units.Add(u);
    }
    EditorOps::Place(t, one, Vector3(3000, 0, 3000), 0);
    int ig = -1, iu = -1;
    REQUIRE(EditorScreen::SelectionOpensUnitWindow(t, &ig, &iu));
    CHECK(ig == t.groups.Size() - 1);
    CHECK(iu == 0);

    // 1280 x 720: rail + browser on the left, right panel folded; its tab on the map's right edge
    const float ux = 720.0f / 1280.0f;
    const EditorScreen::ScreenRect mapFolded{(0.084f + 0.315f) * ux, 0.064f, 1 - (0.084f + 0.315f) * ux, 0.9f};
    const EditorScreen::ScreenRect tabFolded{1 - 0.016f * ux, 0.064f + 0.45f - 0.035f, 0.016f * ux, 0.07f};
    const float cx = 1 - 0.008f * ux, cy = 0.064f + 0.45f;

    EditorScreen::MapPressGate gate;
    // the press lands on the tab: the screen's
    gate.Press(EditorScreen::PointOverScreen(&tabFolded, 1, mapFolded, cx, cy));
    REQUIRE(gate.Blocked());

    // the release, after the panel opened: the map ends where the panel begins, the tab moved with it
    const EditorScreen::ScreenRect mapOpen{mapFolded.x, mapFolded.y, 1 - 0.37f * ux - mapFolded.x, mapFolded.h};
    const EditorScreen::ScreenRect tabOpen{mapOpen.x + mapOpen.w - 0.016f * ux, tabFolded.y, tabFolded.w, tabFolded.h};
    // the cursor is over the panel now: the screen's too (it was not a widget on the map)
    CHECK(EditorScreen::PointOverScreen(&tabOpen, 1, mapOpen, cx, cy));
    // and whatever the release point, the click belongs to the press
    const bool screensClick = gate.TakeClick();
    CHECK(screensClick);
    if (!screensClick)
        t.ClearSelection(); // what the map does with a click on its empty ground
    CHECK_FALSE(gate.Blocked());

    // the unit is still the selection: Settings... opens its unit window
    int ig2 = -1, iu2 = -1;
    REQUIRE(EditorScreen::SelectionOpensUnitWindow(t, &ig2, &iu2));
    CHECK(ig2 == ig);
    CHECK(iu2 == iu);
    CHECK(t.groups[ig2].units[iu2].selected);

    // the control: a press on the free map is the map's, and its click on empty ground deselects
    gate.Press(EditorScreen::PointOverScreen(&tabOpen, 1, mapOpen, 0.5f, 0.5f));
    CHECK_FALSE(gate.Blocked());
    if (!gate.TakeClick())
        t.ClearSelection();
    CHECK_FALSE(EditorScreen::SelectionOpensUnitWindow(t));
}
