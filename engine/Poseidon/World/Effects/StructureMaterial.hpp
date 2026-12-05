// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// BREAK-MAT-1 (MrDudeX, 2026-11-30: "Gebaeude aus CWA oder Addons ... alles was aus Beton, Ziegelsteinen, Holz usw.
// ist, soll man auch zerstoeren koennen. Wenn es aber aus Metall ist, soll es nicht so zerstoert werden koennen";
// decisions of the same day: "Unbekanntes Material gibt es nicht", "Explosionen duerfen Blech immer aufreissen",
// bullets only from a real penetration upwards).
//
// What a building face is made of, and what a round does to it. Pure functions over the standard library (like
// PillarFracture.hpp), so the whole decision is unit-tested without the game; StructureMaterial.cpp only feeds it
// the engine's inputs (texture, model, config) and the tables from the content pack.
//
// THE CHAIN -- the first link that knows wins; nothing is ever left "unknown":
//   1. ObjectConfig    CfgVehicles >> <class> >> opFracture = "metal" | "wood" | ...      (an addon's whole object)
//   2. TextureConfig   CfgOpMaterials >> <entry> >> fracture, with its textures[]          (an addon's texture)
//   3. Override        MrDudeX's correction list destruction-materials-mrdudex.json: per texture, then per model
//   4. Table           Oli's generated destruction-materials.json (read only, never edited); its "none" entries of
//                      confidence "low" are its own fallback and are passed on down the chain
//   5. NameRule        the texture's file name, in word pieces (NameRules below; MrDudeX's extra "rules" first)
//   6. ModelRule       the model's file name, then the object's config class name, by the same rules
//   7. Colour          the texture's average colour (never decides metal: a wrong guess must not make a wall
//                      indestructible)
//   8. Default         plastered brick (what most of CWA's houses are)
// Links 5-8 may be wrong; `sure` says so, and scripts/destruction/structure_material_report.py lists those
// textures for the correction list.
//
// WORD PIECES (audit 2.3: `kov` inside pis-kov-ec, `rez` inside nab-rez-i, `tra` inside tra-my): a texture stem is
// cut into runs of letters (`plot_beton_01_side` -> plot, beton, side); a rule matches a run that IS its word
// (Exact), that STARTS with it (Prefix), or -- only for long unambiguous words -- that contains it (Infix).
// The strong rules (a material word) come before the weak ones (an object word: plot, dum, hangar), so
// `plot_beton` is concrete. scripts/destruction/structure_material_report.py reads NameRules from this file:
// keep each rule on one line in the form below.

#include <Poseidon/World/Effects/PillarFracture.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Poseidon::StructureMaterial
{
// ---- classes -------------------------------------------------------------------------------------------------

enum class Class : uint8_t
{
    Concrete,       // concrete, reinforced concrete, panel blocks
    Brick,          // bare brick
    BrickPlastered, // rendered brick masonry (most CWA houses)
    Plaster,        // plastered thin walls, interior plaster
    Stone,          // natural stone (Naturstein): walls, sandstone, granite
    Tile,           // ceramic tiles (Fliese/Keramik), wall and floor coverings
    RoofTile,       // clay roof tiles
    Wood,
    Glass,
    SheetMetal,     // sheet and corrugated metal (Blech, Wellblech), ~1-3 mm
    Steel,          // solid steel: girders, hedgehogs, rails, gun parts (Stahltraeger)
    ArmorSteel,     // armour plate (Panzerstahl): tank wrecks
    Sandbag,
    Earth,          // earth walls and mounds
    None,           // not a building material: foliage, road, sign, net, cloth -- marks only
    Count,
};
inline constexpr int ClassCount = int(Class::Count);

/// How a class breaks (audit 2.6).
enum class Break : uint8_t
{
    Brittle,     // concrete, brick, stone, plaster, tile, roof tile: pieces like the concrete pillar
    Splintering, // wood
    Shatter,     // glass (WindowGlass)
    Bending,     // sheet metal: dents and bullet holes; a blast tears it
    Rigid,       // steel and armour: sparks and scars
    Granular,    // sandbags, earth: dust, no pieces
    MarksOnly,   // none
};

enum class Source : uint8_t
{
    ObjectConfig,
    TextureConfig,
    OverrideTexture,
    OverrideModel,
    Table,
    NameRule,
    ModelRule,
    ClassRule,
    Colour,
    Default,
};

enum class Confidence : uint8_t
{
    High,
    Medium,
    Low,
};

inline const char* ClassName(Class c)
{
    static constexpr const char* names[ClassCount] = {
        "concrete", "brick",       "brick_plastered", "plaster", "stone",   "tile",  "roof_tile", "wood",
        "glass",    "sheet_metal", "steel",           "armor_steel", "sandbag", "earth", "none"};
    const int i = int(c);
    return i >= 0 && i < ClassCount ? names[i] : "?";
}

inline const char* SourceName(Source s)
{
    switch (s)
    {
    case Source::ObjectConfig: return "opFracture";
    case Source::TextureConfig: return "CfgOpMaterials";
    case Source::OverrideTexture: return "mrdudex-texture";
    case Source::OverrideModel: return "mrdudex-model";
    case Source::Table: return "table";
    case Source::NameRule: return "name";
    case Source::ModelRule: return "model";
    case Source::ClassRule: return "class";
    case Source::Colour: return "colour";
    default: return "default";
    }
}

namespace Detail
{
inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
inline bool Letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
inline bool Same(std::string_view a, std::string_view b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (Lower(a[i]) != Lower(b[i])) return false;
    return true;
}
} // namespace Detail

/// A class from its table name (also the English spellings addon authors may use). False for anything unknown.
inline bool ClassFromName(std::string_view name, Class& out)
{
    static constexpr struct
    {
        const char* name;
        Class cls;
    } names[] = {
        {"concrete", Class::Concrete},  {"beton", Class::Concrete},          {"brick", Class::Brick},
        {"brick_plastered", Class::BrickPlastered}, {"masonry", Class::BrickPlastered}, {"plaster", Class::Plaster},
        {"stone", Class::Stone},        {"rock", Class::Stone},              {"tile", Class::Tile},
        {"ceramic", Class::Tile},       {"roof_tile", Class::RoofTile},      {"wood", Class::Wood},
        {"glass", Class::Glass},        {"sheet_metal", Class::SheetMetal},  {"metal", Class::SheetMetal},
        {"corrugated", Class::SheetMetal}, {"steel", Class::Steel},          {"armor_steel", Class::ArmorSteel},
        {"armour_steel", Class::ArmorSteel}, {"armor", Class::ArmorSteel},   {"sandbag", Class::Sandbag},
        {"earth", Class::Earth},        {"soil", Class::Earth},              {"none", Class::None},
    };
    for (const auto& n : names)
        if (Detail::Same(name, n.name))
        {
            out = n.cls;
            return true;
        }
    return false;
}

inline Break BreakOf(Class c)
{
    switch (c)
    {
    case Class::Wood: return Break::Splintering;
    case Class::Glass: return Break::Shatter;
    case Class::SheetMetal: return Break::Bending;
    case Class::Steel:
    case Class::ArmorSteel: return Break::Rigid;
    case Class::Sandbag:
    case Class::Earth: return Break::Granular;
    case Class::None: return Break::MarksOnly;
    default: return Break::Brittle;
    }
}

/// Breaks into pieces (masonry holes, worn holes, slabs): brittle and splintering classes only.
inline bool Fracturable(Class c)
{
    const Break b = BreakOf(c);
    return b == Break::Brittle || b == Break::Splintering;
}
inline bool IsMetal(Class c) { return c == Class::SheetMetal || c == Class::Steel || c == Class::ArmorSteel; }

/// A typical wall thickness when the table gives none (m): the table's wallTypes for its classes.
inline float DefaultThicknessM(Class c)
{
    switch (c)
    {
    case Class::Concrete: return 0.22f;
    case Class::Brick: return 0.315f;
    case Class::BrickPlastered: return 0.44f;
    case Class::Plaster: return 0.13f;
    case Class::Stone: return 0.52f;
    case Class::Tile: return 0.008f;
    case Class::RoofTile: return 0.06f;
    case Class::Wood: return 0.145f;
    case Class::Glass: return 0.004f;
    case Class::SheetMetal: return 0.002f;
    case Class::Steel: return 0.012f;
    case Class::ArmorSteel: return 0.045f;
    case Class::Sandbag: return 0.6f;
    case Class::Earth: return 1.0f;
    default: return 0.0f;
    }
}

// ---- name rules ------------------------------------------------------------------------------------------------

enum class Mode : uint8_t
{
    Exact,
    Prefix,
    Infix,
};
struct NameRule
{
    const char* word;
    Class cls;
    Mode mode;
    bool strong; // a material word (sure) or an object word (a guess)
};

// One rule per line, `{"word", Class::X, Mode::Y, strong},` -- the report script parses these lines.
// Czech: beton concrete, cihla brick, omitka render, kamen stone, piskovec sandstone, dlazdice/obklad/kachle tiles,
// tasky roof tiles, drevo/prkno/tram wood, sklo glass, plech/vlnity sheet metal, zelezo iron, rez rust, jezek
// hedgehog, pytel sack, hlina earth, strecha roof, dvere door, vrata gate, plot fence, stodola barn, dum house.
inline constexpr NameRule NameRules[] = {
    // strong: materials
    {"zelezobet", Class::Concrete, Mode::Prefix, true}, // reinforced concrete before iron
    {"sklo", Class::Glass, Mode::Prefix, true},
    {"skla", Class::Glass, Mode::Exact, true},
    {"skleni", Class::Glass, Mode::Prefix, true},
    {"glass", Class::Glass, Mode::Infix, true},
    {"beton", Class::Concrete, Mode::Infix, true},
    {"concrete", Class::Concrete, Mode::Infix, true},
    {"cement", Class::Concrete, Mode::Prefix, true},
    {"jezek", Class::Steel, Mode::Prefix, true},
    {"nosnik", Class::Steel, Mode::Prefix, true},
    {"traverz", Class::Steel, Mode::Prefix, true},
    {"girder", Class::Steel, Mode::Infix, true},
    {"steel", Class::Steel, Mode::Infix, true},
    {"pancir", Class::ArmorSteel, Mode::Prefix, true},
    {"armor", Class::ArmorSteel, Mode::Infix, true},
    {"armour", Class::ArmorSteel, Mode::Infix, true},
    {"plech", Class::SheetMetal, Mode::Infix, true},
    {"vlnit", Class::SheetMetal, Mode::Prefix, true},
    {"zelez", Class::SheetMetal, Mode::Prefix, true},
    {"kov", Class::SheetMetal, Mode::Prefix, true},
    {"rezav", Class::SheetMetal, Mode::Prefix, true},
    {"rez", Class::SheetMetal, Mode::Exact, true},
    {"rust", Class::SheetMetal, Mode::Prefix, true},
    {"metal", Class::SheetMetal, Mode::Infix, true},
    {"iron", Class::SheetMetal, Mode::Prefix, true},
    {"zink", Class::SheetMetal, Mode::Prefix, true},
    {"hlinik", Class::SheetMetal, Mode::Prefix, true},
    {"alu", Class::SheetMetal, Mode::Exact, true},
    {"pozink", Class::SheetMetal, Mode::Prefix, true},
    {"okap", Class::SheetMetal, Mode::Prefix, true},
    {"trubk", Class::SheetMetal, Mode::Prefix, true},
    {"roura", Class::SheetMetal, Mode::Prefix, true},
    {"drev", Class::Wood, Mode::Prefix, true},
    {"drv", Class::Wood, Mode::Exact, true},
    {"prkn", Class::Wood, Mode::Prefix, true},
    {"prkyn", Class::Wood, Mode::Prefix, true},
    {"plank", Class::Wood, Mode::Prefix, true},
    {"tram", Class::Wood, Mode::Prefix, true},
    {"trm", Class::Wood, Mode::Exact, true},
    {"wood", Class::Wood, Mode::Infix, true},
    {"dosk", Class::Wood, Mode::Prefix, true},
    {"letokruh", Class::Wood, Mode::Prefix, true},
    {"timber", Class::Wood, Mode::Infix, true},
    {"cihl", Class::Brick, Mode::Infix, true},
    {"cihel", Class::Brick, Mode::Prefix, true},
    {"brick", Class::Brick, Mode::Infix, true},
    {"zdivo", Class::Brick, Mode::Infix, true},
    {"kamen", Class::Stone, Mode::Prefix, true},
    {"kmn", Class::Stone, Mode::Exact, true},
    {"piskov", Class::Stone, Mode::Prefix, true},
    {"skal", Class::Stone, Mode::Prefix, true},
    {"zula", Class::Stone, Mode::Prefix, true},
    {"mramor", Class::Stone, Mode::Prefix, true},
    {"dlazb", Class::Stone, Mode::Prefix, true},
    {"podezdiv", Class::Stone, Mode::Prefix, true},
    {"zidk", Class::Stone, Mode::Prefix, true},
    {"hradb", Class::Stone, Mode::Prefix, true},
    {"cimbur", Class::Stone, Mode::Prefix, true},
    {"stone", Class::Stone, Mode::Infix, true},
    {"rock", Class::Stone, Mode::Exact, true},
    {"rocks", Class::Stone, Mode::Exact, true},
    {"marble", Class::Stone, Mode::Infix, true},
    {"granite", Class::Stone, Mode::Infix, true},
    {"kachl", Class::Tile, Mode::Prefix, true},
    {"dlazdic", Class::Tile, Mode::Prefix, true},
    {"obklad", Class::Tile, Mode::Prefix, true},
    {"keramik", Class::Tile, Mode::Prefix, true},
    {"ceramic", Class::Tile, Mode::Infix, true},
    {"tile", Class::Tile, Mode::Exact, true},
    {"tiles", Class::Tile, Mode::Exact, true},
    {"task", Class::RoofTile, Mode::Prefix, true},
    {"krytin", Class::RoofTile, Mode::Prefix, true},
    {"sindel", Class::RoofTile, Mode::Prefix, true},
    {"eternit", Class::RoofTile, Mode::Prefix, true},
    {"bobrovk", Class::RoofTile, Mode::Prefix, true},
    {"rooftile", Class::RoofTile, Mode::Infix, true},
    {"pytl", Class::Sandbag, Mode::Prefix, true},
    {"pytel", Class::Sandbag, Mode::Prefix, true},
    {"sandbag", Class::Sandbag, Mode::Infix, true},
    {"sand", Class::Sandbag, Mode::Exact, true},
    {"hlina", Class::Earth, Mode::Exact, true},
    {"hlinen", Class::Earth, Mode::Prefix, true},
    {"zemin", Class::Earth, Mode::Prefix, true},
    {"nasyp", Class::Earth, Mode::Prefix, true},
    {"earth", Class::Earth, Mode::Infix, true},
    {"dirt", Class::Earth, Mode::Exact, true},
    {"omit", Class::BrickPlastered, Mode::Prefix, true},
    {"fasad", Class::BrickPlastered, Mode::Prefix, true},
    {"stucco", Class::BrickPlastered, Mode::Infix, true},
    {"tapet", Class::Plaster, Mode::Prefix, true},
    {"strop", Class::Plaster, Mode::Prefix, true},
    {"interier", Class::Plaster, Mode::Prefix, true},
    {"stenain", Class::Plaster, Mode::Prefix, true},
    {"plaster", Class::Plaster, Mode::Infix, true},
    // weak: things that are not walls (foliage, roads, signs, wires, lamps, cloth)
    {"list", Class::None, Mode::Exact, false},
    {"jehl", Class::None, Mode::Prefix, false},
    {"krovi", Class::None, Mode::Prefix, false},
    {"bush", Class::None, Mode::Prefix, false},
    {"leaf", Class::None, Mode::Prefix, false},
    {"trav", Class::None, Mode::Prefix, false},
    {"grass", Class::None, Mode::Prefix, false},
    {"smrk", Class::None, Mode::Prefix, false},
    {"borov", Class::None, Mode::Prefix, false},
    {"strom", Class::None, Mode::Prefix, false},
    {"asfalt", Class::None, Mode::Prefix, false},
    {"asf", Class::None, Mode::Exact, false},
    {"silnic", Class::None, Mode::Prefix, false},
    {"sil", Class::None, Mode::Exact, false},
    {"cesta", Class::None, Mode::Prefix, false},
    {"ces", Class::None, Mode::Exact, false},
    {"road", Class::None, Mode::Prefix, false},
    {"pletiv", Class::None, Mode::Prefix, false},
    {"barbed", Class::None, Mode::Prefix, false},
    {"drat", Class::None, Mode::Prefix, false},
    {"ostnat", Class::None, Mode::Prefix, false},
    {"lampa", Class::None, Mode::Prefix, false},
    {"svetl", Class::None, Mode::Prefix, false},
    {"znack", Class::None, Mode::Prefix, false},
    {"cedul", Class::None, Mode::Prefix, false},
    {"sign", Class::None, Mode::Exact, false},
    {"stin", Class::None, Mode::Exact, false},
    {"shadow", Class::None, Mode::Infix, false},
    {"spina", Class::None, Mode::Prefix, false},
    {"vlajk", Class::None, Mode::Prefix, false},
    {"flag", Class::None, Mode::Prefix, false},
    {"latk", Class::None, Mode::Prefix, false},
    {"plachta", Class::None, Mode::Prefix, false},
    {"tarp", Class::None, Mode::Prefix, false},
    {"maskovac", Class::None, Mode::Prefix, false},
    {"sit", Class::None, Mode::Exact, false},
    {"zaclon", Class::None, Mode::Prefix, false},
    {"tabul", Class::None, Mode::Prefix, false},
    {"reklam", Class::None, Mode::Prefix, false},
    {"napis", Class::None, Mode::Prefix, false},
    {"cisla", Class::None, Mode::Prefix, false},
    {"obraz", Class::None, Mode::Prefix, false},
    {"krabic", Class::None, Mode::Prefix, false},
    {"pneu", Class::None, Mode::Prefix, false},
    // weak: doors, gates and their frames
    {"dvere", Class::Wood, Mode::Prefix, false},
    {"dver", Class::Wood, Mode::Prefix, false},
    {"futr", Class::Wood, Mode::Prefix, false},
    {"okenic", Class::Wood, Mode::Prefix, false},
    {"door", Class::Wood, Mode::Infix, false},
    {"brana", Class::SheetMetal, Mode::Prefix, false},
    {"branka", Class::SheetMetal, Mode::Prefix, false},
    // weak: metal objects
    {"hangar", Class::SheetMetal, Mode::Prefix, false},
    {"hang", Class::SheetMetal, Mode::Exact, false},
    {"hng", Class::SheetMetal, Mode::Exact, false},
    {"garaz", Class::SheetMetal, Mode::Prefix, false},
    {"kontejner", Class::SheetMetal, Mode::Prefix, false},
    {"container", Class::SheetMetal, Mode::Infix, false},
    {"cistern", Class::SheetMetal, Mode::Prefix, false},
    {"nadrz", Class::SheetMetal, Mode::Prefix, false},
    {"ndrz", Class::SheetMetal, Mode::Exact, false},
    {"barel", Class::SheetMetal, Mode::Infix, false},
    {"sud", Class::SheetMetal, Mode::Exact, false},
    {"fuel", Class::SheetMetal, Mode::Prefix, false},
    {"zabradl", Class::SheetMetal, Mode::Prefix, false},
    {"anten", Class::SheetMetal, Mode::Prefix, false},
    {"stozar", Class::SheetMetal, Mode::Prefix, false},
    {"hydrant", Class::SheetMetal, Mode::Prefix, false},
    {"jeep", Class::SheetMetal, Mode::Prefix, false},
    {"truck", Class::SheetMetal, Mode::Prefix, false},
    {"auto", Class::SheetMetal, Mode::Exact, false},
    {"vrak", Class::SheetMetal, Mode::Prefix, false},
    // weak: solid steel objects
    {"lafet", Class::Steel, Mode::Prefix, false},
    {"lauf", Class::Steel, Mode::Prefix, false},
    {"delo", Class::Steel, Mode::Exact, false},
    {"kanon", Class::Steel, Mode::Prefix, false},
    {"mriz", Class::Steel, Mode::Prefix, false},
    {"kolej", Class::Steel, Mode::Prefix, false},
    {"zebrik", Class::Steel, Mode::Prefix, false},
    {"tank", Class::ArmorSteel, Mode::Exact, false},
    // weak: wooden objects
    {"stodol", Class::Wood, Mode::Prefix, false},
    {"barabiz", Class::Wood, Mode::Prefix, false},
    {"bouda", Class::Wood, Mode::Prefix, false},
    {"kurnik", Class::Wood, Mode::Prefix, false},
    {"seno", Class::Wood, Mode::Prefix, false},
    {"stoh", Class::Wood, Mode::Prefix, false},
    {"chata", Class::Wood, Mode::Prefix, false},
    {"srub", Class::Wood, Mode::Prefix, false},
    {"posed", Class::Wood, Mode::Prefix, false},
    {"plot", Class::Wood, Mode::Infix, false},
    {"fence", Class::Wood, Mode::Infix, false},
    {"lavic", Class::Wood, Mode::Prefix, false},
    {"bedn", Class::Wood, Mode::Prefix, false},
    {"palet", Class::Wood, Mode::Prefix, false},
    {"telegraf", Class::Wood, Mode::Prefix, false},
    {"molo", Class::Wood, Mode::Prefix, false},
    {"strazni", Class::Wood, Mode::Prefix, false},
    {"hlask", Class::Wood, Mode::Prefix, false},
    {"deska", Class::Wood, Mode::Prefix, false},
    // weak: concrete objects
    {"panel", Class::Concrete, Mode::Prefix, false},
    {"blok", Class::Concrete, Mode::Prefix, false},
    {"bunkr", Class::Concrete, Mode::Prefix, false},
    {"bunker", Class::Concrete, Mode::Prefix, false},
    {"silo", Class::Concrete, Mode::Prefix, false},
    {"most", Class::Concrete, Mode::Prefix, false},
    {"patnik", Class::Concrete, Mode::Prefix, false},
    // weak: stone objects
    {"kasna", Class::Stone, Mode::Prefix, false},
    {"hrob", Class::Stone, Mode::Prefix, false},
    {"pomnik", Class::Stone, Mode::Prefix, false},
    {"bozi", Class::Stone, Mode::Exact, false},
    {"helfenbur", Class::Stone, Mode::Prefix, false},
    {"hrad", Class::Stone, Mode::Exact, false},
    {"zamek", Class::Stone, Mode::Prefix, false},
    {"nabrez", Class::Stone, Mode::Prefix, false},
    {"fortress", Class::Sandbag, Mode::Prefix, false},
    // weak: roofs and interiors
    {"strech", Class::RoofTile, Mode::Prefix, false},
    {"roof", Class::RoofTile, Mode::Prefix, false},
    {"krov", Class::RoofTile, Mode::Prefix, false},
    {"in", Class::Plaster, Mode::Exact, false},
    // weak: buildings (rendered brick)
    {"zed", Class::BrickPlastered, Mode::Prefix, false},
    {"stena", Class::BrickPlastered, Mode::Prefix, false},
    {"stit", Class::BrickPlastered, Mode::Prefix, false},
    {"dum", Class::BrickPlastered, Mode::Infix, false},
    {"domek", Class::BrickPlastered, Mode::Infix, false},
    {"domy", Class::BrickPlastered, Mode::Prefix, false},
    {"mesto", Class::BrickPlastered, Mode::Prefix, false},
    {"kostel", Class::BrickPlastered, Mode::Prefix, false},
    {"kaple", Class::BrickPlastered, Mode::Prefix, false},
    {"hospod", Class::BrickPlastered, Mode::Prefix, false},
    {"hospa", Class::BrickPlastered, Mode::Prefix, false},
    {"budov", Class::BrickPlastered, Mode::Prefix, false},
    {"majak", Class::BrickPlastered, Mode::Prefix, false},
    {"statek", Class::BrickPlastered, Mode::Prefix, false},
    {"kasarn", Class::BrickPlastered, Mode::Prefix, false},
    {"skola", Class::BrickPlastered, Mode::Prefix, false},
    {"nadrazi", Class::BrickPlastered, Mode::Prefix, false},
    {"stanice", Class::BrickPlastered, Mode::Prefix, false},
    {"radnice", Class::BrickPlastered, Mode::Prefix, false},
    {"celni", Class::BrickPlastered, Mode::Prefix, false},
    {"tovarn", Class::BrickPlastered, Mode::Prefix, false},
    {"fabrik", Class::BrickPlastered, Mode::Prefix, false},
    {"house", Class::BrickPlastered, Mode::Infix, false},
    {"wall", Class::BrickPlastered, Mode::Infix, false},
    {"building", Class::BrickPlastered, Mode::Infix, false},
};

/// The runs of letters of a path's file stem, lower case (`data\plot_beton_01_side.pac` -> plot, beton, side).
inline std::vector<std::string> Words(std::string_view path)
{
    size_t start = path.find_last_of("\\/");
    start = start == std::string_view::npos ? 0 : start + 1;
    size_t end = path.size();
    const size_t dot = path.find_last_of('.');
    if (dot != std::string_view::npos && dot > start) end = dot;
    std::vector<std::string> words;
    std::string cur;
    for (size_t i = start; i < end; ++i)
    {
        if (Detail::Letter(path[i]))
            cur += Detail::Lower(path[i]);
        else if (!cur.empty())
        {
            words.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) words.push_back(cur);
    return words;
}

inline bool WordMatches(const std::string& w, const char* rule, Mode mode)
{
    const size_t n = std::strlen(rule);
    switch (mode)
    {
    case Mode::Exact: return w == rule;
    case Mode::Prefix: return w.size() >= n && w.compare(0, n, rule) == 0;
    default: return w.find(rule) != std::string::npos;
    }
}

struct ExtraRule
{
    std::string word;
    Class cls;
    Mode mode;
};

struct RuleHit
{
    bool found = false;
    Class cls = Class::BrickPlastered;
    bool strong = false;
    std::string word;
};

/// The first rule (MrDudeX's extra rules, then NameRules in order) that any word of `path`'s stem matches.
inline RuleHit MatchName(std::string_view path, const std::vector<ExtraRule>* extra = nullptr)
{
    RuleHit hit;
    if (path.empty()) return hit;
    const std::vector<std::string> words = Words(path);
    if (words.empty()) return hit;
    if (extra)
        for (const ExtraRule& r : *extra)
            for (const std::string& w : words)
                if (WordMatches(w, r.word.c_str(), r.mode))
                {
                    hit.found = true;
                    hit.cls = r.cls;
                    hit.strong = true;
                    hit.word = r.word;
                    return hit;
                }
    for (const NameRule& r : NameRules)
        for (const std::string& w : words)
            if (WordMatches(w, r.word, r.mode))
            {
                hit.found = true;
                hit.cls = r.cls;
                hit.strong = r.strong;
                hit.word = r.word;
                return hit;
            }
    return hit;
}

/// The texture's average colour as a hint (sRGB 0..1). Never metal, glass or none: a guess may only decide
/// between materials that break, so that a wrong guess never makes a wall indestructible. False when it says
/// nothing clear.
inline bool ColourGuess(const float rgb[3], Class& out)
{
    const float r = rgb[0], g = rgb[1], b = rgb[2];
    if (!(std::isfinite(r) && std::isfinite(g) && std::isfinite(b))) return false;
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b});
    if (mx < 0.03f) return false;
    const float sat = (mx - mn) / mx, lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    float hue = 0.0f; // degrees
    if (mx > mn)
    {
        if (mx == r) hue = 60.0f * std::fmod((g - b) / (mx - mn), 6.0f);
        else if (mx == g) hue = 60.0f * ((b - r) / (mx - mn) + 2.0f);
        else hue = 60.0f * ((r - g) / (mx - mn) + 4.0f);
        if (hue < 0.0f) hue += 360.0f;
    }
    if (sat < 0.12f && lum >= 0.3f && lum <= 0.75f)
    {
        out = Class::Concrete; // neutral mid grey
        return true;
    }
    if (sat >= 0.35f && (hue <= 22.0f || hue >= 345.0f) && lum >= 0.12f && lum <= 0.5f)
    {
        out = Class::Brick; // brick red
        return true;
    }
    if (sat >= 0.25f && hue > 18.0f && hue <= 45.0f && lum < 0.35f)
    {
        out = Class::Wood; // dark brown
        return true;
    }
    return false;
}

// ---- tables ----------------------------------------------------------------------------------------------------

struct Rect
{
    float u0, v0, u1, v1;
};
struct Entry
{
    Class cls = Class::BrickPlastered;
    Confidence confidence = Confidence::High;
    float thicknessM = -1.0f;
    bool hasDust = false;
    float dustRgb[3] = {0.0f, 0.0f, 0.0f}; // sRGB 0..1
    bool atlas = false;
    std::vector<Rect> wallRects;
};

/// The key of a texture or model path: lower case, `\` separators, no leading separator, no extension (a
/// replacement `.paa` for a retail `.pac` keeps its entry).
inline std::string Key(std::string_view path)
{
    std::string k;
    k.reserve(path.size());
    for (char c : path) k += c == '/' ? '\\' : Detail::Lower(c);
    const size_t first = k.find_first_not_of('\\');
    k.erase(0, first == std::string::npos ? k.size() : first);
    const size_t dot = k.find_last_of('.'), sep = k.find_last_of('\\');
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep)) k.erase(dot);
    // a breached clone's model name
    const size_t hash = k.find('#');
    if (hash != std::string::npos) k.erase(hash);
    return k;
}

struct Tables
{
    std::unordered_map<std::string, Entry> table;            // Oli's destruction-materials.json
    std::unordered_map<std::string, std::string> aliases;    // its old -> new texture paths
    std::unordered_map<std::string, Entry> overrideTextures; // MrDudeX's correction list
    std::unordered_map<std::string, Entry> overrideModels;
    std::vector<ExtraRule> rules;                            // MrDudeX's extra name rules (before NameRules)
    std::unordered_map<std::string, Class> textureConfig;    // CfgOpMaterials >> fracture
};

// ---- the chain -------------------------------------------------------------------------------------------------

struct Query
{
    std::string_view texture;     // the visible face's texture path
    std::string_view model;       // the model path (a breached clone's `#breach` is ignored)
    std::string_view objectClass; // the CfgVehicles class, empty for a map object without one
    std::string_view objectConfig;// its opFracture, empty if none
    float u = -1.0f, v = -1.0f;   // UV at the hit (<0: unknown)
    bool hasColour = false;
    float rgb[3] = {0.0f, 0.0f, 0.0f};
};

struct Info
{
    Class cls = Class::BrickPlastered;
    Break brk = Break::Brittle;
    Source source = Source::Default;
    bool sure = false;          // from config, the correction list, the table (not "low") or a material word
    float thicknessM = 0.0f;
    bool hasDust = false;
    float dustRgb[3] = {0.0f, 0.0f, 0.0f};
    bool atlas = false;
    bool onWall = true;         // the UV lies on the atlas's wall region (or is not known)
    std::string rule;           // the word or entry that decided, for the log
};

namespace Detail
{
inline void FromEntry(const Entry& e, Info& out)
{
    out.cls = e.cls;
    out.thicknessM = e.thicknessM > 0.0f ? e.thicknessM : DefaultThicknessM(e.cls);
    out.hasDust = e.hasDust;
    for (int i = 0; i < 3; ++i) out.dustRgb[i] = e.dustRgb[i];
    out.atlas = e.atlas;
}
inline void Finish(Info& out)
{
    out.brk = BreakOf(out.cls);
    if (out.thicknessM <= 0.0f) out.thicknessM = DefaultThicknessM(out.cls);
}
} // namespace Detail

/// The material of a face. Never fails: the last link is plastered brick.
inline Info Resolve(const Query& q, const Tables* t)
{
    Info out;
    Class c{};
    // 1. the object's config
    if (!q.objectConfig.empty() && ClassFromName(q.objectConfig, c))
    {
        out.cls = c;
        out.source = Source::ObjectConfig;
        out.sure = true;
        out.rule = std::string(q.objectConfig);
        Detail::Finish(out);
        return out;
    }
    const std::string texKey = q.texture.empty() ? std::string() : Key(q.texture);
    const std::string modelKey = q.model.empty() ? std::string() : Key(q.model);
    if (t && !texKey.empty())
    {
        // 2. the texture's config
        if (auto it = t->textureConfig.find(texKey); it != t->textureConfig.end())
        {
            out.cls = it->second;
            out.source = Source::TextureConfig;
            out.sure = true;
            out.rule = texKey;
            Detail::Finish(out);
            return out;
        }
        // 3. MrDudeX's corrections
        if (auto it = t->overrideTextures.find(texKey); it != t->overrideTextures.end())
        {
            Detail::FromEntry(it->second, out);
            out.source = Source::OverrideTexture;
            out.sure = true;
            out.rule = texKey;
            Detail::Finish(out);
            return out;
        }
    }
    if (t && !modelKey.empty())
        if (auto it = t->overrideModels.find(modelKey); it != t->overrideModels.end())
        {
            Detail::FromEntry(it->second, out);
            out.source = Source::OverrideModel;
            out.sure = true;
            out.rule = modelKey;
            Detail::Finish(out);
            return out;
        }
    // 4. Oli's table
    if (t && !texKey.empty())
    {
        std::string key = texKey;
        if (auto a = t->aliases.find(key); a != t->aliases.end()) key = a->second;
        if (auto it = t->table.find(key); it != t->table.end())
        {
            const Entry& e = it->second;
            // its "none, low" is its own "could not tell": the chain goes on
            if (!(e.cls == Class::None && e.confidence == Confidence::Low))
            {
                Detail::FromEntry(e, out);
                out.source = Source::Table;
                out.sure = e.confidence != Confidence::Low;
                out.rule = key;
                if (e.atlas && q.u >= 0.0f && q.v >= 0.0f && !e.wallRects.empty())
                {
                    const float u = q.u - std::floor(q.u), v = q.v - std::floor(q.v);
                    out.onWall = false;
                    for (const Rect& r : e.wallRects)
                        if (u >= r.u0 && u <= r.u1 && v >= r.v0 && v <= r.v1) out.onWall = true;
                }
                Detail::Finish(out);
                return out;
            }
        }
    }
    // 5. the texture's name
    if (!q.texture.empty())
    {
        const RuleHit hit = MatchName(q.texture, t ? &t->rules : nullptr);
        if (hit.found)
        {
            out.cls = hit.cls;
            out.source = Source::NameRule;
            out.sure = hit.strong;
            out.rule = hit.word;
            Detail::Finish(out);
            return out;
        }
    }
    // 6. the model's name, the config class's name
    if (!q.model.empty())
    {
        const RuleHit hit = MatchName(q.model, t ? &t->rules : nullptr);
        if (hit.found)
        {
            out.cls = hit.cls;
            out.source = Source::ModelRule;
            out.sure = false;
            out.rule = hit.word;
            Detail::Finish(out);
            return out;
        }
    }
    if (!q.objectClass.empty())
    {
        const RuleHit hit = MatchName(q.objectClass, t ? &t->rules : nullptr);
        if (hit.found)
        {
            out.cls = hit.cls;
            out.source = Source::ClassRule;
            out.sure = false;
            out.rule = hit.word;
            Detail::Finish(out);
            return out;
        }
    }
    // 7. the colour
    if (q.hasColour && ColourGuess(q.rgb, c))
    {
        out.cls = c;
        out.source = Source::Colour;
        out.sure = false;
        out.rule = "colour";
        Detail::Finish(out);
        return out;
    }
    // 8. plastered brick
    out.cls = Class::BrickPlastered;
    out.source = Source::Default;
    out.sure = false;
    out.rule = "default";
    Detail::Finish(out);
    return out;
}

// ---- a small JSON reader for the two tables (no dependency, so the tests read the real files) --------------------

namespace Json
{
struct Value
{
    enum class Kind : uint8_t { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    bool b = false;
    double num = 0.0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::string> keys; // an object's member names, in order ...
    std::vector<Value> obj;        // ... and their values
    const Value* Get(std::string_view key) const
    {
        for (size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == key) return &obj[i];
        return nullptr;
    }
};

struct Parser
{
    const char* p;
    const char* end;
    bool ok = true;
    void Ws()
    {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }
    bool Eat(char c)
    {
        Ws();
        if (p < end && *p == c)
        {
            ++p;
            return true;
        }
        return false;
    }
    std::string String()
    {
        std::string s;
        if (!Eat('"'))
        {
            ok = false;
            return s;
        }
        while (p < end && *p != '"')
        {
            char c = *p++;
            if (c == '\\' && p < end)
            {
                const char e = *p++;
                switch (e)
                {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;
                case 'u':
                {
                    unsigned code = 0;
                    for (int i = 0; i < 4 && p < end; ++i, ++p)
                    {
                        const char h = *p;
                        code = code * 16 + unsigned(h >= '0' && h <= '9' ? h - '0' : (Lower(h) - 'a' + 10) & 15);
                    }
                    // UTF-8 (the tables are ASCII; enough for names)
                    if (code < 0x80) c = char(code);
                    else if (code < 0x800)
                    {
                        s += char(0xC0 | (code >> 6));
                        c = char(0x80 | (code & 0x3F));
                    }
                    else
                    {
                        s += char(0xE0 | (code >> 12));
                        s += char(0x80 | ((code >> 6) & 0x3F));
                        c = char(0x80 | (code & 0x3F));
                    }
                    break;
                }
                default: c = e; break;
                }
            }
            s += c;
        }
        if (p >= end) ok = false;
        else ++p;
        return s;
    }
    static char Lower(char c) { return Detail::Lower(c); }
    Value Parse(int depth = 0)
    {
        Value v;
        Ws();
        if (p >= end || depth > 64)
        {
            ok = false;
            return v;
        }
        if (*p == '{')
        {
            ++p;
            v.kind = Value::Kind::Object;
            if (Eat('}')) return v;
            do
            {
                std::string k = String();
                if (!ok || !Eat(':'))
                {
                    ok = false;
                    return v;
                }
                v.keys.push_back(std::move(k));
                v.obj.push_back(Parse(depth + 1));
                if (!ok) return v;
            } while (Eat(','));
            if (!Eat('}')) ok = false;
        }
        else if (*p == '[')
        {
            ++p;
            v.kind = Value::Kind::Array;
            if (Eat(']')) return v;
            do
            {
                v.arr.push_back(Parse(depth + 1));
                if (!ok) return v;
            } while (Eat(','));
            if (!Eat(']')) ok = false;
        }
        else if (*p == '"')
        {
            v.kind = Value::Kind::String;
            v.str = String();
        }
        else if (end - p >= 4 && std::strncmp(p, "true", 4) == 0)
        {
            v.kind = Value::Kind::Bool;
            v.b = true;
            p += 4;
        }
        else if (end - p >= 5 && std::strncmp(p, "false", 5) == 0)
        {
            v.kind = Value::Kind::Bool;
            p += 5;
        }
        else if (end - p >= 4 && std::strncmp(p, "null", 4) == 0)
            p += 4;
        else
        {
            std::string num;
            while (p < end && (std::strchr("+-0123456789.eE", *p) != nullptr)) num += *p++;
            if (num.empty())
            {
                ok = false;
                return v;
            }
            v.kind = Value::Kind::Number;
            v.num = std::strtod(num.c_str(), nullptr);
        }
        return v;
    }
};

inline bool Parse(std::string_view text, Value& out)
{
    Parser parser{text.data(), text.data() + text.size()};
    out = parser.Parse();
    parser.Ws();
    return parser.ok && parser.p == parser.end;
}
} // namespace Json

namespace Detail
{
inline bool ReadEntry(const Json::Value& v, Entry& e, std::string* error)
{
    const Json::Value* cls = v.Get("class");
    if (!cls || cls->kind != Json::Value::Kind::String || !ClassFromName(cls->str, e.cls))
    {
        if (error) *error = cls && cls->kind == Json::Value::Kind::String ? "unknown class " + cls->str : "no class";
        return false;
    }
    if (const Json::Value* c = v.Get("confidence"); c && c->kind == Json::Value::Kind::String)
        e.confidence = c->str == "low" ? Confidence::Low : c->str == "medium" ? Confidence::Medium : Confidence::High;
    if (const Json::Value* th = v.Get("wallThicknessM"); th && th->kind == Json::Value::Kind::Number)
        e.thicknessM = float(th->num);
    if (const Json::Value* d = v.Get("dustRgb"); d && d->kind == Json::Value::Kind::Array && d->arr.size() == 3)
    {
        e.hasDust = true;
        for (int i = 0; i < 3; ++i) e.dustRgb[i] = float(std::clamp(d->arr[size_t(i)].num / 255.0, 0.0, 1.0));
    }
    if (const Json::Value* a = v.Get("atlas"); a && a->kind == Json::Value::Kind::Bool) e.atlas = a->b;
    if (const Json::Value* rects = v.Get("wallRects"); rects && rects->kind == Json::Value::Kind::Array)
        for (const Json::Value& r : rects->arr)
            if (r.kind == Json::Value::Kind::Array && r.arr.size() == 4)
                e.wallRects.push_back({float(r.arr[0].num), float(r.arr[1].num), float(r.arr[2].num), float(r.arr[3].num)});
    return true;
}
} // namespace Detail

struct LoadReport
{
    bool parsed = false;
    int entries = 0;  // textures (table) or texture corrections (list)
    int models = 0;   // model corrections (list)
    int rules = 0;    // extra name rules (list)
    int aliases = 0;
    int rejected = 0; // entries with a missing or unknown class
    std::string firstError;
};

/// Oli's destruction-materials.json: {"aliases": {old: new}, "textures": [{"path", "class", ...}]}.
inline LoadReport LoadTable(std::string_view text, Tables& t)
{
    LoadReport r;
    Json::Value root;
    if (!Json::Parse(text, root) || root.kind != Json::Value::Kind::Object)
    {
        r.firstError = "does not parse";
        return r;
    }
    r.parsed = true;
    if (const Json::Value* al = root.Get("aliases"); al && al->kind == Json::Value::Kind::Object)
        for (size_t i = 0; i < al->keys.size(); ++i)
            if (const Json::Value& to = al->obj[i]; to.kind == Json::Value::Kind::String)
            {
                t.aliases[Key(al->keys[i])] = Key(to.str);
                ++r.aliases;
            }
    if (const Json::Value* tex = root.Get("textures"); tex && tex->kind == Json::Value::Kind::Array)
        for (const Json::Value& v : tex->arr)
        {
            const Json::Value* path = v.Get("path");
            Entry e;
            std::string error;
            if (!path || path->kind != Json::Value::Kind::String || !Detail::ReadEntry(v, e, &error))
            {
                ++r.rejected;
                if (r.firstError.empty()) r.firstError = error.empty() ? "entry without path" : error;
                continue;
            }
            t.table.emplace(Key(path->str), std::move(e)); // a .pac and its .paa: the first stays
            ++r.entries;
        }
    return r;
}

/// MrDudeX's correction list destruction-materials-mrdudex.json:
///   {"textures": {"data\\x.pac": {"class": "stone", "why": "..."}},
///    "models":   {"data3d\\y.p3d": {"class": "sheet_metal", "why": "..."}},
///    "rules":    [{"word": "pytl", "class": "sandbag", "mode": "prefix"}]}
inline LoadReport LoadOverrides(std::string_view text, Tables& t)
{
    LoadReport r;
    Json::Value root;
    if (!Json::Parse(text, root) || root.kind != Json::Value::Kind::Object)
    {
        r.firstError = "does not parse";
        return r;
    }
    r.parsed = true;
    auto readMap = [&](const char* name, std::unordered_map<std::string, Entry>& into, int& count)
    {
        const Json::Value* m = root.Get(name);
        if (!m || m->kind != Json::Value::Kind::Object) return;
        for (size_t i = 0; i < m->keys.size(); ++i)
        {
            const std::string& path = m->keys[i];
            const Json::Value& v = m->obj[i];
            Entry e;
            std::string error;
            if (!Detail::ReadEntry(v, e, &error))
            {
                ++r.rejected;
                if (r.firstError.empty()) r.firstError = path + ": " + error;
                continue;
            }
            into[Key(path)] = std::move(e);
            ++count;
        }
    };
    readMap("textures", t.overrideTextures, r.entries);
    readMap("models", t.overrideModels, r.models);
    if (const Json::Value* rules = root.Get("rules"); rules && rules->kind == Json::Value::Kind::Array)
        for (const Json::Value& v : rules->arr)
        {
            const Json::Value* word = v.Get("word");
            const Json::Value* cls = v.Get("class");
            ExtraRule rule;
            if (!word || word->kind != Json::Value::Kind::String || word->str.empty() || !cls ||
                cls->kind != Json::Value::Kind::String || !ClassFromName(cls->str, rule.cls))
            {
                ++r.rejected;
                continue;
            }
            for (char c : word->str) rule.word += Detail::Lower(c);
            rule.mode = Mode::Prefix;
            if (const Json::Value* m = v.Get("mode"); m && m->kind == Json::Value::Kind::String)
                rule.mode = m->str == "exact" ? Mode::Exact : m->str == "infix" ? Mode::Infix : Mode::Prefix;
            t.rules.push_back(std::move(rule));
            ++r.rules;
        }
    return r;
}

// ---- metal against rounds and blasts (BREAK-MAT-1 item 3) ---------------------------------------------------------
//
// MrDudeX, 2026-11-30: blasts may always tear sheet metal open; bullets go through metal only from a real calibre
// and penetration upwards (12.7 / 14.5 mm, 20-30 mm cannon, tank rounds); small arms leave dents, sparks and
// bullet marks.
//
// What a round does to a plate is the ratio of its penetration to the plate's thickness (both in mm of steel):
//   below 1                 DENT      the round does not get through: a dent, a bright scar, sparks
//   1 .. TearRatio, or a
//   calibre under 12 mm     PUNCTURE  a hole of the round's own size: shown as a dark bullet mark (no geometry),
//                                     which is also what a 5.56 through 1 mm corrugated iron really leaves
//   from TearRatio and 12 mm TEAR     the plate is torn open: a small hole in the model (a worn hole)
// TearRatio 4: a round needs several times what just gets it through before it rips rather than punches -- a
// .50 through 2 mm sheet tears it, the same round through a 12 mm girder flange only punches.
//
// Plate thickness (mm, steel):
//   SheetMetal  2   corrugated iron 0.5-1 mm, garage doors and ISO container sides 1.6-2 mm (ISO 1496-1 boxes
//                   use 1.6 mm Corten panels), oil drums ~1-1.2 mm (ISO 15750 / 200 l drums): 2 is the thick end
//   Steel       12  rolled girders: IPE 200 flange 8.5 mm, HEB 200 flange 15 mm (EN 10365); a Czech hedgehog is
//                   three L-profiles of ~10-14 mm
//   ArmorSteel  45  the thinner parts of a tank hull (T-55 sides 79 mm, M60 sides 51-76 mm; APC hulls 10-20 mm)
//
// Penetration (mm of rolled steel near 100 m; public figures, rounded):
//   9x19 ball ~2: does not defeat NATO CRISAT (1.6 mm titanium + 20 Kevlar layers), which 4.6/5.7 mm PDW AP do
//     (NATO AC/225 PDW requirement, 1989)
//   5.56x45 SS109/M855 ~5: designed to perforate 3.5 mm mild steel at 1300 m (FN SS109 / STANAG 4172 requirement)
//   5.45x39 7N6 ~5, 7.62x39 57-N-231 ~6 (steel core; Soviet manuals: 6 mm steel at 300 m)
//   7.62x51 M80 / 7.62x54R LPS ~7 (ball with mild-steel core)
//   12.7x99 M2 AP ~22 at 100 m (TM 9-1305-201-20: 0.875 in at 100 yd), 12.7x108 B-32 ~20 at 100 m
//   14.5x114 B-32 ~32 at 500 m (KPV, the commonly cited figure)
//   20 mm (M53/M61 API, M56 HEI) ~25-30; 23x152 BZT ~25 at 500 m; 30 mm 3UBR6 APDS ~35 at 1500 m,
//     GAU-8 PGU-14 API ~69 at 500 m -> 55
//   shells and rockets: HEAT 66 mm M72 LAW ~300, RPG-7 PG-7V ~260-330, 73 mm PG-15V ~300, 125 mm APFSDS 400+;
//     these are explosive and act through BuildingBreach / BlastImpact instead
struct RoundPenetration
{
    const char* ammo; // CfgAmmo class, compared without regard to case
    float mm;         // steel penetrated near 100 m
};
inline constexpr RoundPenetration RoundPenetrations[] = {
    {"BulletSingle", 5.0f},   {"BulletBurst", 5.0f},    {"BulletFullAuto", 5.0f},  {"BulletSingleW", 5.0f},
    {"BulletBurstW", 5.0f},   {"BulletFullAutoW", 5.0f}, {"BulletSingleE", 5.0f},  {"BulletBurstE", 5.0f},
    {"BulletFullAutoE", 5.0f}, {"BulletSingleG", 6.0f}, {"BulletBurstG", 6.0f},    {"BulletFullAutoG", 6.0f},
    {"BulletSniper", 7.0f},   {"Bullet7_6", 7.0f},      {"Bullet7_6W", 7.0f},      {"Bullet7_6E", 7.0f},
    {"Bullet7_6G", 7.0f},     {"Bullet12_7", 20.0f},    {"Bullet12_7W", 22.0f},    {"Bullet12_7E", 20.0f},
    {"Bullet12_7G", 20.0f},   {"Bullet14_5", 32.0f},    {"Bullet4x20", 28.0f},     {"Bullet4x23", 25.0f},
    {"Bullet30", 55.0f},      {"KozliceBall", 3.0f},    {"KozliceShell", 0.5f},
};

/// Penetration by calibre when the ammo is not in the table (mm of steel).
inline float PenetrationByCalibre(const PillarFracture::Calibre& c)
{
    switch (c.weapon)
    {
    case PillarFracture::Weapon::Pistol: return 2.0f;
    case PillarFracture::Weapon::Rifle: return c.mm >= 7.0f ? 6.0f : 5.0f;
    case PillarFracture::Weapon::MachineGun: return 7.0f;
    case PillarFracture::Weapon::HeavyMG: return c.mm >= 14.0f ? 32.0f : 20.0f;
    case PillarFracture::Weapon::Cannon: return c.mm >= 27.0f ? 55.0f : 27.0f;
    default: return 300.0f; // solid shot of 40 mm and more
    }
}

inline float PenetrationMm(const char* ammo, float hit)
{
    if (ammo && *ammo)
        for (const RoundPenetration& r : RoundPenetrations)
            if (PillarFracture::Detail::SameName(ammo, r.ammo)) return r.mm;
    return PenetrationByCalibre(PillarFracture::CalibreOf(ammo, hit));
}

inline float PlateMm(Class c)
{
    switch (c)
    {
    case Class::SheetMetal: return 2.0f;
    case Class::Steel: return 12.0f;
    case Class::ArmorSteel: return 45.0f;
    default: return 0.0f;
    }
}

inline constexpr float TearRatio = 4.0f;
inline constexpr float TearFromMm = 12.0f;

enum class MetalHit : uint8_t
{
    Dent,
    Puncture,
    Tear,
};
inline const char* MetalHitName(MetalHit m)
{
    return m == MetalHit::Dent ? "dent" : m == MetalHit::Puncture ? "puncture" : "tear";
}

struct MetalOutcome
{
    MetalHit hit = MetalHit::Dent;
    float penetrationMm = 0.0f;
    float calibreMm = 0.0f;
    int hitsToTear = 0;    // rounds on one 0.35 m patch before it tears open (Tear only)
    float holeRadius = 0;  // m, the torn hole (Tear only)
};

/// What a bullet (not an explosive) does to a metal class.
inline MetalOutcome BulletOnMetal(Class c, const char* ammo, float hit)
{
    MetalOutcome o;
    const PillarFracture::Calibre cal = PillarFracture::CalibreOf(ammo, hit);
    o.calibreMm = cal.mm > 0.0f ? cal.mm
                  : cal.weapon == PillarFracture::Weapon::HeavyMG ? 12.7f
                  : cal.weapon == PillarFracture::Weapon::Cannon  ? 20.0f
                  : cal.weapon == PillarFracture::Weapon::Shell   ? 40.0f
                                                                  : 7.62f;
    o.penetrationMm = PenetrationMm(ammo, hit);
    const float plate = PlateMm(c);
    if (plate <= 0.0f) return o;
    const float ratio = o.penetrationMm / plate;
    if (ratio < 1.0f) o.hit = MetalHit::Dent;
    else if (ratio < TearRatio || o.calibreMm < TearFromMm) o.hit = MetalHit::Puncture;
    else
    {
        o.hit = MetalHit::Tear;
        // a heavy machine gun tears a patch on the second round, a cannon on the first
        o.hitsToTear = o.calibreMm >= 20.0f ? 1 : 2;
        o.holeRadius = std::clamp(0.007f * o.calibreMm, 0.08f, 0.25f);
    }
    return o;
}

/// Whether a blast (config indirectHit) opens a hole in a class through BuildingBreach. Masonry and wood as
/// before; sheet metal always (owner's decision); solid steel, armour, sandbags, earth, glass and none never
/// (they keep the mark, the soot and the sparks).
inline bool BlastOpens(Class c) { return Fracturable(c) || c == Class::SheetMetal; }

/// The radius a blast too small to breach (hand grenade, 20-40 mm HE) tears into sheet metal (m).
inline float SmallBlastTearRadius(float indirectHit)
{
    if (!(indirectHit > 0.0f)) return 0.0f;
    return std::clamp(0.25f * std::cbrt(indirectHit / 20.0f), 0.15f, 0.4f);
}
} // namespace Poseidon::StructureMaterial
