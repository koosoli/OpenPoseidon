// SPDX-License-Identifier: GPL-3.0-or-later
// BREAK-MAT-1: the engine's side of the material chain (StructureMaterial.hpp has the rules and the reasons).
//
// Inputs, in the chain's order:
//   CfgVehicles >> <class> >> opFracture = "sheet_metal";                 the whole object (an addon's house)
//   class CfgOpMaterials { class X { textures[] = {...}; fracture = "wood"; }; };   per texture; `surface` (the
//                                                                          reflection class of EngineWgpuReflect)
//                                                                          may be left out for fracture only
//   op_ground_materials\destruction-materials-mrdudex.json                MrDudeX's correction list
//   op_ground_materials\destruction-materials.json                        Oli's table (read only)
// Both JSON files come from content/default-packs/visual/ through scripts/Build-DefaultContent.ps1 into
// op_ground_materials.pbo (assets\, rule 1c).
//
// Multiplayer: everything here is a function of data every machine has (texture path, model path, config, the
// pack's tables, the texture's average colour): no random numbers, no camera, no frame time. Two machines with
// the same packs reach the same class for the same face. See /home/claude/gebaeude-zerstoerung-stand.md for what
// that does and does not make equal yet (worn holes still follow the shooter's machine, BuildingBreach B5).

#include <Poseidon/World/Effects/StructureMaterialRuntime.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Scene/Object.hpp>

#include <cstdlib>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace Poseidon::StructureMaterial
{
namespace
{
bool EnvOff(const char* name)
{
    const char* v = std::getenv(name);
    return v && v[0] == '0';
}
bool EnvOn(const char* name)
{
    const char* v = std::getenv(name);
    return v && v[0] == '1';
}

bool ReadPacked(const char* path, std::string& text)
{
    if (!QIFStreamB::AutoBank(path)) return false;
    QIFStreamB file;
    file.AutoOpen(path);
    const int length = file.rest();
    if (length <= 0 || length > (16 << 20)) return false;
    text.assign(static_cast<size_t>(length), '\0');
    file.read(text.data(), length);
    return true;
}

void LoadConfig(Tables& t, int& declared)
{
    const ParamEntry* root = Pars.FindEntry("CfgOpMaterials");
    if (!root || !root->IsClass()) return;
    for (int i = 0; i < root->GetEntryCount(); ++i)
    {
        const ParamEntry& entry = root->GetEntry(i);
        if (!entry.IsClass()) continue;
        const ParamEntry* fracture = entry.FindEntry("fracture");
        const ParamEntry* textures = entry.FindEntry("textures");
        if (!fracture || !textures || !textures->IsArray()) continue;
        Class cls{};
        const RStringB name = *fracture;
        if (!ClassFromName(name.Data(), cls))
        {
            LOG_WARN(World, "STRUCTMAT: CfgOpMaterials {}: unknown fracture class '{}'", entry.GetName().Data(), name.Data());
            continue;
        }
        for (int k = 0; k < textures->GetSize(); ++k)
        {
            t.textureConfig[Key((*textures)[k].GetValue().Data())] = cls;
            ++declared;
        }
    }
}

Tables& Storage()
{
    static Tables* tables = new Tables; // never destroyed (static destruction after the engine's shutdown)
    return *tables;
}

std::string ObjectConfig(const Object* object, std::string& className)
{
    const EntityType* type = object ? object->GetVehicleType() : nullptr;
    if (!type) return {};
    className = type->GetName().Data();
    const ParamEntry& par = type->GetParamEntry();
    if (const ParamEntry* fracture = par.FindEntry("opFracture"))
    {
        const RStringB value = *fracture;
        return value.Data();
    }
    return {};
}
} // namespace

bool Enabled()
{
    static const bool on = !EnvOff("OP_BUILDING_MATERIALS");
    return on;
}

bool Trace()
{
    static const bool on = EnvOn("OP_FRACTURE_TRACE");
    return on;
}

const Tables& Loaded()
{
    static std::once_flag once;
    std::call_once(once,
                   []
                   {
                       Tables& t = Storage();
                       std::string text;
                       LoadReport oli, dudex;
                       constexpr const char* olisPath = "op_ground_materials\\destruction-materials.json";
                       constexpr const char* dudexPath = "op_ground_materials\\destruction-materials-mrdudex.json";
                       if (ReadPacked(olisPath, text)) oli = LoadTable(text, t);
                       if (ReadPacked(dudexPath, text)) dudex = LoadOverrides(text, t);
                       int declared = 0;
                       LoadConfig(t, declared);
                       if (!oli.parsed)
                           LOG_WARN(World, "STRUCTMAT: {} {}; name rules only", olisPath,
                                    oli.firstError.empty() ? "not in the pack" : oli.firstError);
                       if (!dudex.parsed)
                           LOG_WARN(World, "STRUCTMAT: {} {}", dudexPath,
                                    dudex.firstError.empty() ? "not in the pack" : dudex.firstError);
                       if (oli.rejected + dudex.rejected > 0)
                           LOG_WARN(World, "STRUCTMAT: {} table entries rejected (first: {})", oli.rejected + dudex.rejected,
                                    !oli.firstError.empty() ? oli.firstError : dudex.firstError);
                       LOG_INFO(World,
                                "STRUCTMAT: tables loaded -- Oli {} textures ({} aliases), MrDudeX {} textures + {} models + "
                                "{} rules, CfgOpMaterials {} textures, {} built-in name rules{}",
                                oli.entries, oli.aliases, dudex.entries, dudex.models, dudex.rules, declared,
                                sizeof(NameRules) / sizeof(NameRules[0]), Enabled() ? "" : " (OP_BUILDING_MATERIALS=0: unused)");
                   });
    return Storage();
}

Info ResolveFace(const Object* object, Texture* texture, float u, float v)
{
    const Tables& tables = Loaded();
    const LODShapeWithShadow* shape = object ? object->GetShape() : nullptr;
    const char* model = shape ? shape->Name() : "";
    const char* tex = texture ? texture->Name() : "";
    std::string className;
    const std::string config = ObjectConfig(object, className);

    Query q;
    q.texture = tex ? tex : "";
    q.model = model ? model : "";
    q.objectClass = className;
    q.objectConfig = config;
    q.u = u;
    q.v = v;
    if (texture)
    {
        const Color c = texture->GetColor();
        if (std::isfinite(c.R()) && c.R() + c.G() + c.B() > 0.01f)
        {
            q.hasColour = true;
            q.rgb[0] = c.R();
            q.rgb[1] = c.G();
            q.rgb[2] = c.B();
        }
    }
    // the UV only matters for atlases; the rest is cached per (texture, model, class)
    struct Cached
    {
        Info info;
    };
    static auto& cache = *new std::unordered_map<std::string, Cached>;
    std::string key = Key(q.texture);
    key += '|';
    key += Key(q.model);
    key += '|';
    key += className;
    if (u < 0.0f || v < 0.0f)
        if (auto it = cache.find(key); it != cache.end()) return it->second.info;
    Info info = Resolve(q, &tables);
    if (cache.size() > 8192) cache.clear();
    if (u < 0.0f || v < 0.0f || !info.atlas) cache[key] = {info};
    // once per texture (and model, for faces without a texture)
    static auto& logged = *new std::unordered_set<std::string>;
    const std::string logKey = q.texture.empty() ? "model:" + Key(q.model) : Key(q.texture);
    if (logged.size() < 4096 && logged.insert(logKey).second)
        LOG_INFO(World, "STRUCTMAT {} -> {} ({}{}{}) model {}", q.texture.empty() ? "<no texture>" : tex,
                 ClassName(info.cls), SourceName(info.source), info.rule.empty() ? "" : ": " + info.rule,
                 info.sure ? "" : ", unsure", q.model.empty() ? "?" : model);
    return info;
}

ImpactDebris::Material ToImpact(Class c)
{
    using M = ImpactDebris::Material;
    switch (c)
    {
    case Class::Concrete: return M::Concrete;
    case Class::Brick: return M::Brick;
    case Class::Plaster: return M::Plaster;
    case Class::Tile:
    case Class::RoofTile: return M::Tile;
    case Class::Wood: return M::Wood;
    case Class::Glass: return M::Glass;
    case Class::SheetMetal:
    case Class::Steel:
    case Class::ArmorSteel: return M::Metal;
    case Class::Sandbag: return M::Sand;
    case Class::Earth: return M::Soil;
    // rendered brick, stone and "none" keep the tuned masonry look (stone has no wall material of its own in the
    // impact model; its Rock is the ground's and never wears). "none" never wears: BuildingBreach gates it.
    default: return M::Masonry;
    }
}
} // namespace Poseidon::StructureMaterial
