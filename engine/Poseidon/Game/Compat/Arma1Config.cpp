// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 1 configuration, read into its own tree.
//
// The binarized Arma 1 configs (`\0raP`) are decoded here by an original reader,
// turned into config text and parsed with the engine's own ParamFile into a
// separate tree (`Arma1Pars`). That tree is never merged into Pars wholesale: CWA
// stays the source of gameplay. What it is used for:
//   - sound/radio/SFX/environment classes the mission scripts name (fallback after
//     mission, campaign and CWA config),
//   - Arma 1 stringtables (a separate, lowest-priority table),
//   - generated CfgVehicles classes that keep a CWA unit's simulation but draw the
//     Arma 1 model, and for soldiers the Arma 1 move set (CfgMovesMaleSdr, imported
//     under the private name A1_CfgMovesMaleSdr).

#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/World/Entities/Weapons/Countermeasures.hpp>
#include <Poseidon/Core/DynEnum.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace Poseidon
{
// Weapons.cpp: every muzzle already built that takes baseMagazine also takes magazine.
void AddMagazineToMuzzlesTaking(const char* baseMagazine, const char* magazine);
// SoldierOldSimProxy.cpp: the vehicle actions ("ManAct<name>") crew seats name.
extern DynEnum GActionVehNames;
} // namespace Poseidon

namespace Poseidon::Arma1Compat
{
const std::vector<std::string>& BankPrefixes(); // Arma1Compat.cpp
std::string RootFolder();                       // Arma1Compat.cpp
std::vector<std::string> DtaFolders();          // Arma1Compat.cpp

namespace
{
std::string Lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

ParamFile& Arma1Pars()
{
    static ParamFile pars;
    return pars;
}

bool& ConfigLoaded()
{
    static bool loaded = false;
    return loaded;
}

// ---------------------------------------------------------------------------
// raP -> config text
// ---------------------------------------------------------------------------

// Arma 1 keeps ManPos* as enum names; CWA's config evaluates them to these numbers
// (SoldierOld.hpp, enum ManPos).
int ManPosValue(const std::string& name)
{
    static const char* names[] = {"ManPosDead",       "ManPosWeapon",        "ManPosBinocLying", "ManPosLyingNoWeapon",
                                  "ManPosLying",      "ManPosHandGunLying",  "ManPosCrouch",     "ManPosHandGunCrouch",
                                  "ManPosCombat",     "ManPosHandGunStand",  "ManPosStand",      "ManPosNoWeapon",
                                  "ManPosBinoc",      "ManPosBinocStand"};
    for (int i = 0; i < static_cast<int>(sizeof(names) / sizeof(names[0])); i++)
        if (_stricmp(names[i], name.c_str()) == 0)
            return i;
    if (_stricmp(name.c_str(), "ManPosSwimming") == 0)
        return 10; // no swimming pose in CWA's enum: treat as standing
    return -1000;
}

constexpr const char* kDeleteMarker = "__a1delete_";

// Carries out the "delete X;" markers RapToText wrote: X goes from the class that holds the
// marker, then the marker itself. Run after every merge step, so a later addon's delete removes
// what the configs before it defined.
int ApplyArmaDeletes(ParamClass& cls)
{
    int removed = 0;
    const size_t prefix = std::strlen(kDeleteMarker);
    std::vector<RStringB> markers;
    for (int i = 0; i < cls.GetEntryCount(); i++)
    {
        const ParamEntry& e = cls.GetEntry(i);
        if (e.IsClass())
        {
            if (ParamEntry* own = cls.FindEntryNoInheritance(e.GetName()); own && own->IsClass())
                removed += ApplyArmaDeletes(*own->GetClassInterface());
        }
        else if (strncmp((const char*)e.GetName(), kDeleteMarker, prefix) == 0)
            markers.push_back(e.GetName());
    }
    for (const RStringB& marker : markers)
    {
        const RStringB target = (const char*)marker + prefix;
        if (cls.FindEntryNoInheritance(target))
        {
            cls.Delete(target);
            removed++;
        }
        cls.Delete(marker);
    }
    return removed;
}

class RapToText
{
    const std::vector<uint8_t>& _bytes;
    std::string _out;

    void Need(size_t at, size_t n) const
    {
        if (at + n > _bytes.size())
            throw std::runtime_error("truncated raP");
    }
    uint8_t Byte(size_t& at) const
    {
        Need(at, 1);
        return _bytes[at++];
    }
    uint32_t U32(size_t& at) const
    {
        Need(at, 4);
        const uint32_t v = uint32_t(_bytes[at]) | (uint32_t(_bytes[at + 1]) << 8) | (uint32_t(_bytes[at + 2]) << 16) |
                           (uint32_t(_bytes[at + 3]) << 24);
        at += 4;
        return v;
    }
    float F32(size_t& at) const
    {
        const uint32_t bits = U32(at);
        float f;
        std::memcpy(&f, &bits, sizeof(f));
        return f;
    }
    // Arma 3 stores a few very large numbers as 64-bit integers (value / array element
    // type 6: armour 1e18 on ship hulls, transportFuel 1e12, move speeds 1e10). The
    // engine's config numbers are 32-bit, so they are written as floats.
    std::string I64(size_t& at) const
    {
        const uint64_t lo = U32(at);
        const uint64_t hi = U32(at);
        const int64_t v = static_cast<int64_t>(lo | (hi << 32));
        return Float(static_cast<float>(v));
    }
    std::string Str(size_t& at) const
    {
        const size_t start = at;
        while (true)
        {
            if (Byte(at) == 0)
                break;
        }
        return std::string(reinterpret_cast<const char*>(_bytes.data() + start), at - start - 1);
    }
    uint32_t Count(size_t& at) const
    {
        uint32_t v = 0;
        for (unsigned shift = 0; shift <= 28; shift += 7)
        {
            const uint8_t b = Byte(at);
            v |= uint32_t(b & 0x7f) << shift;
            if (!(b & 0x80))
                return v;
        }
        throw std::runtime_error("bad raP count");
    }

    static std::string Quote(const std::string& s)
    {
        std::string q = "\"";
        for (char c : s)
        {
            if (c == '"')
                q += "\"\"";
            else if (c == '\r' || c == '\n')
                q += ' ';
            else
                q += c;
        }
        q += '"';
        return q;
    }
    static std::string Float(float f)
    {
        char buf[64];
        snprintf(buf, sizeof(buf), "%.9g", f);
        if (strchr(buf, 'e') || strchr(buf, 'E') || strstr(buf, "inf") || strstr(buf, "nan"))
            snprintf(buf, sizeof(buf), "%.6f", static_cast<double>(f));
        return buf;
    }
    std::string ScalarString(const std::string& s) const
    {
        if (s.rfind("ManPos", 0) == 0)
        {
            const int v = ManPosValue(s);
            if (v != -1000)
                return std::to_string(v);
        }
        return Quote(s);
    }

    std::string Array(size_t& at, int depth)
    {
        if (depth > 32)
            throw std::runtime_error("raP array too deep");
        const uint32_t n = Count(at);
        std::string out = "{";
        for (uint32_t i = 0; i < n; i++)
        {
            if (i)
                out += ",";
            const uint8_t t = Byte(at);
            if (t == 0 || t == 4)
                out += ScalarString(Str(at));
            else if (t == 1)
                out += Float(F32(at));
            else if (t == 2)
                out += std::to_string(static_cast<int32_t>(U32(at)));
            else if (t == 3)
                out += Array(at, depth + 1);
            else if (t == 6)
                out += I64(at);
            else
                throw std::runtime_error("bad raP array element");
        }
        return out + "}";
    }

    void Body(size_t at, int depth)
    {
        if (depth > 64)
            throw std::runtime_error("raP class too deep");
        (void)Str(at); // parent name, written by the caller with the class header
        const uint32_t n = Count(at);
        const std::string indent(depth, '\t');
        for (uint32_t i = 0; i < n; i++)
        {
            const uint8_t type = Byte(at);
            if (type == 0)
            {
                const std::string name = Str(at);
                size_t body = U32(at);
                size_t peek = body;
                const std::string base = Str(peek);
                _out += indent + "class " + name + (base.empty() ? "" : " : " + base) + "\n" + indent + "{\n";
                Body(body, depth + 1);
                _out += indent + "};\n";
            }
            else if (type == 1)
            {
                const uint8_t sub = Byte(at);
                const std::string name = Str(at);
                std::string value;
                if (sub == 0 || sub == 4)
                    value = ScalarString(Str(at));
                else if (sub == 1)
                    value = Float(F32(at));
                else if (sub == 2)
                    value = std::to_string(static_cast<int32_t>(U32(at)));
                else if (sub == 6)
                    value = I64(at);
                else
                    throw std::runtime_error("bad raP value");
                _out += indent + name + "=" + value + ";\n";
            }
            else if (type == 2)
            {
                const std::string name = Str(at);
                _out += indent + name + "[]=" + Array(at, 0) + ";\n";
            }
            else if (type == 3)
                _out += indent + "class " + Str(at) + ";\n";
            else if (type == 4)
                // "delete X;" -- the CWA config grammar has no delete: written as a marker value
                // that ApplyArmaDeletes carries out on the merged config. Dropping it left Arma 1's
                // 1.0 main-menu buttons (B_Campaign, B_SingleMission, ... which ui.pbo deletes) on
                // top of its picture menu with the original UI (owner, 2026-11-05).
                _out += indent + kDeleteMarker + Str(at) + "=1;\n";
            else if (type == 5)
            {
                (void)U32(at); // array-append flag
                const std::string name = Str(at);
                _out += indent + name + "[]=" + Array(at, 0) + ";\n";
            }
            else
                throw std::runtime_error("bad raP entry");
        }
    }

  public:
    explicit RapToText(const std::vector<uint8_t>& bytes) : _bytes(bytes) {}
    std::string Convert()
    {
        if (_bytes.size() < 16 || std::memcmp(_bytes.data(), "\0raP", 4) != 0)
            throw std::runtime_error("not a raP config");
        Body(16, 0);
        return _out;
    }
};

// ---------------------------------------------------------------------------
// raP -> tree, merged across every addon before it is parsed (Arma 2)
// ---------------------------------------------------------------------------
//
// Arma 2 configs name base classes that the same file does not declare (a world's
// Lighting classes derive from CfgWorlds' DayLighting* defined by another addon). The
// engine's parser resolves a base while it reads, so such a file cannot be parsed on
// its own. Instead every config.bin is read into this tree, the trees are merged in
// requiredAddons order the way the game merges them, and the merged whole is written
// out as one config text whose classes come after the classes they derive from.

struct RapNode
{
    std::string name;  // original case
    std::string base;  // for classes
    bool isClass = false;
    bool isExtern = false;      // "class X;" -- names a class, defines nothing
    std::string text;           // for values: "name=value;" / "name[]={...};"
    std::vector<std::string> strings; // array values: the top-level string items
    std::vector<std::unique_ptr<RapNode>> children;
    std::map<std::string, size_t> index; // lower-case name -> children slot

    RapNode* Find(const std::string& lowerName) const
    {
        const auto it = index.find(lowerName);
        return it == index.end() ? nullptr : children[it->second].get();
    }
    void Put(std::unique_ptr<RapNode> node)
    {
        const std::string key = Lower(node->name);
        const auto it = index.find(key);
        if (it != index.end())
            children[it->second] = std::move(node);
        else
        {
            index[key] = children.size();
            children.push_back(std::move(node));
        }
    }
    void Remove(const std::string& lowerName)
    {
        const auto it = index.find(lowerName);
        if (it == index.end())
            return;
        children.erase(children.begin() + static_cast<long>(it->second));
        index.clear();
        for (size_t i = 0; i < children.size(); i++)
            index[Lower(children[i]->name)] = i;
    }
    std::unique_ptr<RapNode> Clone() const
    {
        auto n = std::make_unique<RapNode>();
        n->name = name;
        n->base = base;
        n->isClass = isClass;
        n->isExtern = isExtern;
        n->text = text;
        n->strings = strings;
        for (const auto& c : children)
            n->Put(c->Clone());
        return n;
    }
};

class RapTree
{
    const std::vector<uint8_t>& _bytes;

    void Need(size_t at, size_t n) const
    {
        if (at + n > _bytes.size())
            throw std::runtime_error("truncated raP");
    }
    uint8_t Byte(size_t& at) const
    {
        Need(at, 1);
        return _bytes[at++];
    }
    uint32_t U32(size_t& at) const
    {
        Need(at, 4);
        const uint32_t v = uint32_t(_bytes[at]) | (uint32_t(_bytes[at + 1]) << 8) | (uint32_t(_bytes[at + 2]) << 16) |
                           (uint32_t(_bytes[at + 3]) << 24);
        at += 4;
        return v;
    }
    float F32(size_t& at) const
    {
        const uint32_t bits = U32(at);
        float f;
        std::memcpy(&f, &bits, sizeof(f));
        return f;
    }
    // Arma 3 stores a few very large numbers as 64-bit integers (value / array element
    // type 6: armour 1e18 on ship hulls, transportFuel 1e12, move speeds 1e10). The
    // engine's config numbers are 32-bit, so they are written as floats.
    std::string I64(size_t& at) const
    {
        const uint64_t lo = U32(at);
        const uint64_t hi = U32(at);
        const int64_t v = static_cast<int64_t>(lo | (hi << 32));
        return Float(static_cast<float>(v));
    }
    std::string Str(size_t& at) const
    {
        const size_t start = at;
        while (Byte(at) != 0)
        {
        }
        return std::string(reinterpret_cast<const char*>(_bytes.data() + start), at - start - 1);
    }
    uint32_t Count(size_t& at) const
    {
        uint32_t v = 0;
        for (unsigned shift = 0; shift <= 28; shift += 7)
        {
            const uint8_t b = Byte(at);
            v |= uint32_t(b & 0x7f) << shift;
            if (!(b & 0x80))
                return v;
        }
        throw std::runtime_error("bad raP count");
    }
    static std::string Quote(const std::string& s)
    {
        std::string q = "\"";
        for (char c : s)
        {
            if (c == '"')
                q += "\"\"";
            else if (c == '\r' || c == '\n')
                q += ' ';
            else
                q += c;
        }
        return q + "\"";
    }
    static std::string Float(float f)
    {
        char buf[64];
        snprintf(buf, sizeof(buf), "%.9g", f);
        if (strchr(buf, 'e') || strchr(buf, 'E') || strstr(buf, "inf") || strstr(buf, "nan"))
            snprintf(buf, sizeof(buf), "%.6f", static_cast<double>(f));
        return buf;
    }
    static std::string Scalar(const std::string& s)
    {
        if (s.rfind("ManPos", 0) == 0)
        {
            const int v = ManPosValue(s);
            if (v != -1000)
                return std::to_string(v);
        }
        return Quote(s);
    }
    std::string Array(size_t& at, int depth, std::vector<std::string>* strings)
    {
        if (depth > 32)
            throw std::runtime_error("raP array too deep");
        const uint32_t n = Count(at);
        std::string out = "{";
        for (uint32_t i = 0; i < n; i++)
        {
            if (i)
                out += ",";
            const uint8_t t = Byte(at);
            if (t == 0 || t == 4)
            {
                const std::string v = Str(at);
                if (strings)
                    strings->push_back(v);
                out += Scalar(v);
            }
            else if (t == 1)
                out += Float(F32(at));
            else if (t == 2)
                out += std::to_string(static_cast<int32_t>(U32(at)));
            else if (t == 3)
                out += Array(at, depth + 1, nullptr);
            else if (t == 6)
                out += I64(at);
            else
                throw std::runtime_error("bad raP array element");
        }
        return out + "}";
    }
    void Body(size_t at, RapNode& node, int depth)
    {
        if (depth > 64)
            throw std::runtime_error("raP class too deep");
        (void)Str(at); // parent name, read with the class header
        const uint32_t n = Count(at);
        for (uint32_t i = 0; i < n; i++)
        {
            const uint8_t type = Byte(at);
            auto child = std::make_unique<RapNode>();
            if (type == 0)
            {
                child->name = Str(at);
                child->isClass = true;
                size_t body = U32(at);
                size_t peek = body;
                child->base = Str(peek);
                Body(body, *child, depth + 1);
                node.Put(std::move(child));
            }
            else if (type == 1)
            {
                const uint8_t sub = Byte(at);
                child->name = Str(at);
                std::string value;
                if (sub == 0 || sub == 4)
                    value = Scalar(Str(at));
                else if (sub == 1)
                    value = Float(F32(at));
                else if (sub == 2)
                    value = std::to_string(static_cast<int32_t>(U32(at)));
                else if (sub == 6)
                    value = I64(at);
                else
                    throw std::runtime_error("bad raP value");
                child->text = child->name + "=" + value + ";";
                node.Put(std::move(child));
            }
            else if (type == 2 || type == 5)
            {
                if (type == 5)
                    (void)U32(at); // "+=" flag: appended arrays are taken whole
                child->name = Str(at);
                child->text = child->name + "[]=" + Array(at, 0, &child->strings) + ";";
                node.Put(std::move(child));
            }
            else if (type == 3)
            {
                child->name = Str(at);
                child->isClass = true;
                child->isExtern = true;
                if (!node.Find(Lower(child->name)))
                    node.Put(std::move(child));
            }
            else if (type == 4)
            {
                // "delete X;" -- kept as a marker the merge applies to the destination
                child->name = Str(at);
                child->text = "\x01" "delete";
                node.Put(std::move(child));
            }
            else
                throw std::runtime_error("bad raP entry");
        }
    }

  public:
    explicit RapTree(const std::vector<uint8_t>& bytes) : _bytes(bytes) {}
    std::unique_ptr<RapNode> Read()
    {
        if (_bytes.size() < 16 || std::memcmp(_bytes.data(), "\0raP", 4) != 0)
            throw std::runtime_error("not a raP config");
        auto root = std::make_unique<RapNode>();
        root->isClass = true;
        Body(16, *root, 0);
        return root;
    }
};

// Merges `src` into `dst` like an addon config updating the config before it.
void MergeRap(RapNode& dst, const RapNode& src)
{
    for (const auto& child : src.children)
    {
        const std::string key = Lower(child->name);
        if (child->text == "\x01" "delete")
        {
            dst.Remove(key);
            continue;
        }
        RapNode* existing = dst.Find(key);
        if (child->isClass)
        {
            if (existing && existing->isClass)
            {
                if (child->isExtern)
                    continue;
                if (!child->base.empty() || existing->isExtern)
                    existing->base = child->base;
                existing->isExtern = false;
                MergeRap(*existing, *child);
            }
            else if (!child->isExtern)
            {
                // An extern ("class Sounds;") names a class the scope inherits or that
                // another addon defines: adding it as an empty class would shadow the
                // inherited one (LandVehicle >> Sounds hiding AllVehicles >> Sounds).
                dst.Put(child->Clone());
            }
        }
        else
        {
            dst.Put(child->Clone());
        }
    }
}

void CollectRapBases(const RapNode& node, std::set<std::string>& names)
{
    if (node.isClass && !node.base.empty())
        names.insert(Lower(node.base));
    for (const auto& c : node.children)
        if (c->isClass)
            CollectRapBases(*c, names);
}

// Writes the merged tree as config text. Within a class, values come first, then the
// classes, each after the siblings its subtree derives from.
void WriteRap(const RapNode& node, std::string& out, int depth)
{
    const std::string pad(static_cast<size_t>(depth), '\t');
    for (const auto& c : node.children)
        if (!c->isClass && (c->text.empty() || c->text[0] != '\x01')) // not a pending "delete"
            out += pad + c->text + "\r\n";
    std::vector<int> state(node.children.size(), 0);
    std::function<void(size_t)> visit = [&](size_t i)
    {
        if (state[i])
            return;
        state[i] = 1;
        const RapNode& c = *node.children[i];
        std::set<std::string> bases;
        CollectRapBases(c, bases);
        for (const std::string& b : bases)
        {
            const auto it = node.index.find(b);
            if (it != node.index.end() && it->second != i && !node.children[it->second]->isExtern)
                visit(it->second);
        }
        out += pad + "class " + c.name;
        if (!c.base.empty())
            out += ": " + c.base;
        out += "\r\n" + pad + "{\r\n";
        WriteRap(c, out, depth + 1);
        out += pad + "};\r\n";
        state[i] = 2;
    };
    for (size_t i = 0; i < node.children.size(); i++)
        if (node.children[i]->isClass && !node.children[i]->isExtern)
            visit(i);
}

std::vector<uint8_t> ReadArchiveFile(const std::string& name)
{
    std::vector<uint8_t> bytes;
    QIFStreamB in;
    in.AutoOpen(name.c_str());
    while (!in.fail())
    {
        const int c = in.get();
        if (in.eof() || c < 0)
            break;
        bytes.push_back(static_cast<uint8_t>(c));
    }
    return bytes;
}

QFBank* FindBank(const std::string& prefix)
{
    for (int i = 0; i < GFileBanks.Size(); i++)
    {
        if (_stricmp((const char*)GFileBanks[i].GetPrefix(), prefix.c_str()) == 0)
            return &GFileBanks[i];
    }
    return nullptr;
}

std::vector<std::string> BankFiles(QFBank& bank, bool (*want)(const std::string& lowerName))
{
    struct Ctx
    {
        std::vector<std::string> names;
        bool (*want)(const std::string&);
    } ctx{{}, want};
    bank.ForEach(
        [](const FileInfoO& fi, const FileBankType*, void* context)
        {
            auto* c = static_cast<Ctx*>(context);
            const std::string name = (const char*)fi.name;
            if (c->want(Lower(name)))
                c->names.push_back(name);
        },
        &ctx);
    std::sort(ctx.names.begin(), ctx.names.end());
    return ctx.names;
}

bool IsConfigBin(const std::string& n)
{
    return n == "config.bin" || (n.size() > 11 && n.compare(n.size() - 11, 11, "\\config.bin") == 0) ||
           (n.size() > 11 && n.compare(n.size() - 11, 11, "/config.bin") == 0);
}

bool IsStringtable(const std::string& n)
{
    const size_t slash = n.find_last_of("\\/");
    const std::string leaf = slash == std::string::npos ? n : n.substr(slash + 1);
    return leaf.rfind("stringtable", 0) == 0 && leaf.size() > 4 &&
           (leaf.compare(leaf.size() - 4, 4, ".csv") == 0 || leaf.compare(leaf.size() - 4, 4, ".xml") == 0);
}

struct LoadedConfig
{
    std::string source;
    std::unique_ptr<ParamFile> file;
    std::unique_ptr<RapNode> tree; // Arma 2: merged as raP trees, parsed once (RapTree)
    std::vector<std::string> patches;
    std::vector<std::string> requiredAddons;
    bool isBase = false;
    bool hasDeletes = false; // its text carries "delete X;" markers (ApplyArmaDeletes)
};

void ImportIntoPars(const std::string& text, const char* what)
{
    ParamFile tmp;
    QIStream in(text.data(), static_cast<int>(text.size()));
    tmp.Parse(in);
    const ParamAccessMode access = Pars.GetAccessMode();
    Pars.SetAccessMode(PAReadAndWrite);
    for (int i = 0; i < tmp.GetEntryCount(); i++)
    {
        if (ParamEntry* top = Pars.FindEntryNoInheritance(tmp.GetEntry(i).GetName()))
            top->SetAccessMode(PAReadAndWrite);
    }
    Pars.Update(tmp);
    Pars.SetAccessMode(access);
    Pars.SetFile(&Pars);
    LOG_INFO(Mission, "{}: imported {} ({} bytes of config)", Label(), what, text.size());
}

// Config text for a class of the merged Arma 1 tree. Not ParamEntry::Save: a merged
// tree keeps members in merge order, so a class can precede the sibling it derives
// from (bin defines DefaultDie, the anims addon adds Default later) and the text would
// not parse back. Here every class is written after the siblings its subtree derives
// from.
void QuoteConfigString(std::string& out, const char* value)
{
    out += '"';
    for (const char* c = value ? value : ""; *c; c++)
    {
        if (*c == '"')
            out += "\"\"";
        else if (*c == '\n' || *c == '\r')
            out += ' ';
        else
            out += *c;
    }
    out += '"';
}

void AppendFloat(std::string& out, float value)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.9g", value);
    if (!std::strpbrk(buf, ".eEnN"))
        std::strcat(buf, ".0");
    out += buf;
}

void AppendArrayValue(std::string& out, const IParamArrayValue& v)
{
    if (v.IsArrayValue())
    {
        out += '{';
        for (int i = 0; i < v.GetItemCount(); i++)
        {
            if (i)
                out += ',';
            AppendArrayValue(out, *v.GetItem(i));
        }
        out += '}';
    }
    else if (v.IsFloatValue())
        AppendFloat(out, v.GetFloat());
    else if (v.IsIntValue())
        out += std::to_string(v.GetInt());
    else
        QuoteConfigString(out, (const char*)v.GetValueRaw());
}

void CollectBaseNames(const ParamEntry& cls, std::set<std::string>& names)
{
    if (const ParamClass* c = cls.GetClassInterface())
        if (const char* base = c->GetBaseName(); base && *base)
            names.insert(Lower(base));
    for (int i = 0; i < cls.GetEntryCount(); i++)
        if (cls.GetEntry(i).IsClass())
            CollectBaseNames(cls.GetEntry(i), names);
}

void AppendEntry(std::string& out, const ParamEntry& e, int indent);

void AppendMembers(std::string& out, const ParamEntry& cls, int indent)
{
    const int n = cls.GetEntryCount();
    for (int i = 0; i < n; i++)
        if (!cls.GetEntry(i).IsClass())
            AppendEntry(out, cls.GetEntry(i), indent);
    std::map<std::string, int> byName;
    for (int i = 0; i < n; i++)
        if (cls.GetEntry(i).IsClass())
            byName[Lower((const char*)cls.GetEntry(i).GetName())] = i;
    std::vector<int> state(n, 0); // 0 todo, 1 in progress, 2 written
    std::function<void(int)> visit = [&](int i)
    {
        if (state[i])
            return;
        state[i] = 1;
        std::set<std::string> bases;
        CollectBaseNames(cls.GetEntry(i), bases);
        const std::string self = Lower((const char*)cls.GetEntry(i).GetName());
        for (const std::string& b : bases)
        {
            auto it = byName.find(b);
            if (it != byName.end() && b != self)
                visit(it->second);
        }
        AppendEntry(out, cls.GetEntry(i), indent);
        state[i] = 2;
    };
    for (int i = 0; i < n; i++)
        if (cls.GetEntry(i).IsClass())
            visit(i);
}

void AppendEntry(std::string& out, const ParamEntry& e, int indent)
{
    const std::string pad(static_cast<size_t>(indent), '\t');
    const std::string name = (const char*)e.GetName();
    if (e.IsClass())
    {
        out += pad + "class " + name;
        if (const ParamClass* c = e.GetClassInterface())
            if (const char* base = c->GetBaseName(); base && *base)
                out += std::string(": ") + base;
        out += "\r\n" + pad + "{\r\n";
        AppendMembers(out, e, indent + 1);
        out += pad + "};\r\n";
    }
    else if (e.IsArray())
    {
        out += pad + name + "[]={";
        for (int i = 0; i < e.GetSize(); i++)
        {
            if (i)
                out += ',';
            AppendArrayValue(out, e[i]);
        }
        out += "};\r\n";
    }
    else
    {
        out += pad + name + "=";
        if (e.IsFloatValue())
            AppendFloat(out, (float)e);
        else if (e.IsIntValue())
            out += std::to_string(e.GetInt());
        else
            QuoteConfigString(out, (const char*)e.GetValueRaw());
        out += ";\r\n";
    }
}

std::string SaveText(const ParamEntry& entry)
{
    std::string out;
    AppendEntry(out, entry, 0);
    return out;
}

void ReplaceFirst(std::string& text, const std::string& from, const std::string& to)
{
    const size_t at = text.find(from);
    if (at != std::string::npos)
        text.replace(at, from.size(), to);
}

void RegisterCrewActions(const ParamEntry& states, std::string& actions); // below

bool MovesImported()
{
    static int state = 0; // 0 untried, 1 ok, -1 failed
    if (state != 0)
        return state > 0;
    state = -1;
    const ParamEntry* basic = Arma1Pars().FindEntryNoInheritance("CfgMovesBasic");
    const ParamEntry* male = Arma1Pars().FindEntryNoInheritance("CfgMovesMaleSdr");
    if (!basic || !male || !male->FindEntry("States"))
    {
        LOG_WARN(Mission, "{}: CfgMovesMaleSdr not found, soldiers keep CWA models", Label());
        return false;
    }
    std::string basicText = SaveText(*basic);
    std::string maleText = SaveText(*male);
    ReplaceFirst(basicText, "class CfgMovesBasic", "class A1_CfgMovesBasic");
    ReplaceFirst(maleText, "class CfgMovesMaleSdr: CfgMovesBasic", "class A1_CfgMovesMaleSdr: A1_CfgMovesBasic");
    ReplaceFirst(maleText, "class CfgMovesMaleSdr", "class A1_CfgMovesMaleSdr");
    // CWA vehicles name their crew poses through CfgVehicleActions (vehicleActions).
    const size_t open = maleText.find('{');
    if (open == std::string::npos)
        return false;
    maleText.insert(open + 1, "\r\nvehicleActions=\"A1_CfgVehicleActions\";\r\n");

    // A1_CfgVehicleActions: every CWA vehicle action -> the closest Arma 1 crew state.
    const ParamEntry& states = (*male) >> "States";
    const auto has = [&](const char* s) { return states.FindEntry(s) != nullptr; };
    std::string actions = "class A1_CfgVehicleActions\r\n{\r\n";
    if (const ParamEntry* cwa = Pars.FindEntry("CfgVehicleActions"))
    {
        for (int i = 0; i < cwa->GetEntryCount(); i++)
        {
            const ParamEntry& e = cwa->GetEntry(i);
            const std::string name = (const char*)e.GetName();
            const std::string value = e.IsClass() ? std::string() : std::string((const char*)(RStringB)e);
            const std::string n = Lower(name + " " + value);
            const auto any = [&](std::initializer_list<const char*> words)
            {
                for (const char* w : words)
                    if (n.find(w) != std::string::npos)
                        return true;
                return false;
            };
            const bool out = any({"out"});
            const bool cargo = any({"cargo", "codriver", "passenger"});
            const bool gunner = !cargo && any({"gunner"});
            const bool commander = !cargo && any({"commander"});
            const bool pilot = any({"pilot"});
            std::string pick;
            if (has(name.c_str()))
                pick = name;
            else if (!value.empty() && has(value.c_str()))
                pick = value;
            else if (any({"cobra", "ah1", "uh60", "mi17", "mi24", "heli", "ch47", "oh58", "kiowa", "hind", "hip"}))
                pick = cargo ? "UH60_Cargo01" : gunner ? "UH60_Gunner" : "UH60_Pilot";
            else if (any({"a10", "su25", "plane", "cessna", "camel", "harrier", "mig"}))
                pick = "A10_Pilot";
            else if (any({"boat", "zodiac", "pbr", "rhib"}))
                pick = cargo ? "Zodiac_Cargo01" : "Zodiac_Driver";
            else if (any({"tank", "t72", "t80", "t55", "m1a", "m60", "abrams", "bmp", "m113", "m2a2", "bradley",
                          "brdm", "zsu", "vulcan", "apc", "bmd", "shilka"}))
            {
                if (cargo)
                    pick = "BMP2_Cargo04";
                else if (commander)
                    pick = out ? "T72_CommanderOut" : "T72_Commander";
                else if (gunner)
                    pick = out ? "T72_GunnerOut" : "T72_Gunner";
                else
                    pick = out ? "T72_DriverOut" : "T72_Driver";
            }
            else if (any({"truck", "ural", "5t", "bus", "tractor"}))
                pick = cargo ? "Truck_Cargo01" : gunner ? "Truck_Gunner" : "Truck_Driver";
            else if (any({"static", "m2", "dshk", "mg", "d30", "mortar", "nest"}))
                pick = "M2_Gunner";
            else if (any({"bike", "motorcycle"}))
                pick = cargo ? "Bike_Cargo" : "Bike_Driver";
            else if (cargo)
                pick = "UAZ_Cargo01";
            else if (gunner)
                pick = "UAZ_Gunner01";
            else if (commander)
                pick = "T72_Commander";
            else if (pilot || any({"driver", "jeep", "uaz", "car", "skoda", "hmmwv", "hummer"}))
                pick = "UAZ_Driver";
            else
                pick = "Crew";
            if (!has(pick.c_str()))
                pick = gunner ? "BasicSittingGunner" : (cargo ? "Crew" : "BasicDriver");
            actions += name + "=\"" + pick + "\";\r\n";
        }
    }
    if (Arma1CrewActions())
        RegisterCrewActions(states, actions);
    actions += "};\r\n";

    ImportIntoPars(basicText + maleText + actions, "CfgMovesMaleSdr as A1_CfgMovesMaleSdr");
    if (!Pars.FindEntry("A1_CfgMovesMaleSdr"))
        return false;
    state = 1;
    return true;
}

// An Arma 2 animal's moves (CfgMovesCow, CfgMovesDog, ... on CfgMovesAnimalsBase), imported
// under the private names A1_CfgMovesCow on A1_CfgMovesAnimalsBase like the soldiers'.
// They are a man's moves of their own (the same Actions: Stop, WalkF, FastF, Die, ...).
bool AnimalMovesImported(const std::string& moves)
{
    // All of them at once, in one text with their base: the states' bases (StandBase,
    // Default, DefaultDie) and the action maps' (ManActions) live in CfgMovesAnimalsBase,
    // and a base named in another import is not found ("Undefined base class 'StandBase'").
    // Arma 3 names the base CfgMovesAnimal_Base_F (goats, sheep, dogs, hens, rabbits, snakes,
    // fish and turtles all derive their moves from it directly).
    static std::set<std::string> imported;
    static bool tried = false;
    const std::string base = Generation() >= 3 ? "CfgMovesAnimal_Base_F" : "CfgMovesAnimalsBase";
    if (!tried)
    {
        tried = true;
        const ParamEntry& root = Arma1Pars();
        const ParamEntry* b = root.FindEntryNoInheritance(base.c_str());
        if (!b || !b->IsClass())
        {
            LOG_WARN(Mission, "{}: {} not found, animals are left out", Label(), base);
            return false;
        }
        std::string text = SaveText(*b);
        ReplaceFirst(text, "class " + base, "class A1_" + base);
        // CWA's moves loader names the vehicle actions table; animals board nothing.
        const size_t open = text.find('{');
        if (open == std::string::npos)
            return false;
        text.insert(open + 1, "\r\nvehicleActions=\"CfgVehicleActions\";\r\n");
        std::vector<std::string> names;
        for (int i = 0; i < root.GetEntryCount(); i++)
        {
            const ParamEntry& m = root.GetEntry(i);
            const std::string name = (const char*)m.GetName();
            if (!m.IsClass() || _strnicmp(name.c_str(), "CfgMoves", 8) != 0 || !m.FindEntry("States"))
                continue;
            std::string mt = SaveText(m);
            const std::string head = "class " + name + ": " + base;
            if (mt.compare(0, head.size(), head) != 0 && mt.find(head) == std::string::npos)
                continue;
            ReplaceFirst(mt, head, "class A1_" + name + ": A1_" + base);
            text += mt;
            names.push_back(name);
        }
        ImportIntoPars(text, (base + " and the animals' moves as A1_").c_str());
        for (const std::string& n : names)
            if (Pars.FindEntry(("A1_" + n).c_str()))
                imported.insert(Lower(n));
        LOG_INFO(Mission, "{}: {} animal move sets imported", Label(), imported.size());
    }
    if (imported.count(Lower(moves)))
        return true;
    static std::set<std::string> reported;
    if (reported.insert(Lower(moves)).second)
        LOG_WARN(Mission, "{}: animal moves '{}' not found", Label(), moves);
    return false;
}

// Values an Arma 1 man class carries for engine-facing names (bones, memory
// points, selections, hit points). Copied verbatim into the generated class; the
// engine reads them where present and keeps OFP's names otherwise.
const char* const kManNameKeys[] = {
    "boneHead", "weaponBone", "memoryPointLStep", "memoryPointRStep", "memoryPointAim", "memoryPointCameraTarget",
    "memoryPointAimingAxis", "memoryPointHeadAxis", "selectionHeadWound", "selectionBodyWound",
    "selectionLArmWound", "selectionRArmWound", "selectionLLegWound", "selectionRLegWound", "selectionHeadHide",
    "selectionNeckHide"};

std::string StringValue(const ParamEntry& cls, const char* key)
{
    const ParamEntry* e = cls.FindEntry(key);
    if (!e || e->IsClass() || e->IsArray())
        return {};
    return (const char*)(RStringB)*e;
}

// An Arma 1 config text as Arma 1 shows it: "$STR_DN_AIR" / "@STR..." looked up in the
// Arma 1 stringtables first ("Luft" in a German Arma 1 -- through the usual order CWA's own
// STR_DN_AIR came first and gave "Air"), anything else verbatim.
std::string Arma1Text(const std::string& raw)
{
    const char* key = nullptr;
    if (raw.size() > 1 && raw[0] == '@')
        key = raw.c_str() + 1;
    else if (raw.size() > 4 && raw[0] == '$' && _strnicmp(raw.c_str() + 1, "STR", 3) == 0)
        key = raw.c_str() + 1;
    if (!key)
        return raw;
    const RString text = LocalizeArma1String(key);
    // a key no table has stays as it was (the config reader resolves it, or shows it)
    if (text.GetLength() == 0 || strncmp(text.Data(), "!!!", 3) == 0)
    {
        static std::set<std::string> reported;
        if (reported.insert(key).second)
            LOG_INFO(Mission, "{}: text '{}' not in the stringtables (global lookup gives '{}', language {})", Label(),
                     key, (const char*)LocalizeString(key), (const char*)GLanguage);
        return raw;
    }
    return text.Data();
}

// The mission editor's heading for an Arma 1 vehicleClass, named as Arma 1 names it with
// the game marked after it: CfgVehicleClasses >> Car >> displayName ("$STR_DN_CARS",
// "Autos" in a German Arma 1) gives "Autos (Arma 1)". The editor shows a vehicleClass as
// its label, so the label is the class. Without a CfgVehicleClasses entry the class name
// stands ("Car (Arma 1)"). Quotes are dropped -- the label is written into config text.
std::string EditorClassLabel(const std::string& a1Class)
{
    std::string label = a1Class;
    if (const ParamEntry* classes = Arma1Pars().FindEntryNoInheritance("CfgVehicleClasses"))
        if (const ParamEntry* cls = classes->FindEntry(a1Class.c_str()); cls && cls->IsClass())
            if (const ParamEntry* name = cls->FindEntry("displayName"); name && !name->IsClass() && !name->IsArray())
            {
                const std::string text = Arma1Text(name->GetValueRaw().Data());
                if (!text.empty())
                    label = text;
            }
    label.erase(std::remove(label.begin(), label.end(), '"'), label.end());
    // Arma 2 (and Arrowhead): the owner's form, 2026-10-26 -- "Cars (Arma2)"
    return label + (Generation() == 2 ? " (Arma2)" : " (Arma 1)");
}

// Whether an Arma 2 vehicle class carries a real weapon, on itself or on any turret.
// Horns, smoke and flare launchers do not count.
bool Arma2VehicleArmed(const ParamEntry& cls)
{
    const auto real = [](const ParamEntry* weapons) {
        if (!weapons || !weapons->IsArray())
            return false;
        for (int i = 0; i < weapons->GetSize(); i++)
        {
            const std::string w = Lower((const char*)(RStringB)(*weapons)[i]);
            if (w.empty() || w.find("horn") != std::string::npos || w.find("smoke") != std::string::npos ||
                w.find("flare") != std::string::npos)
                continue;
            // Arma 3: a laser designator (Darter, SDV, Nyx scout) or the FakeWeapon of radars and pods
            // shoots nothing; counted as a gun they kept their CWA carrier's rockets or Browning
            if (Generation() == 3 && (w.find("laserdesignator") != std::string::npos || w == "fakeweapon"))
                continue;
            return true;
        }
        return false;
    };
    if (real(cls.FindEntry("weapons")))
        return true;
    std::function<bool(const ParamEntry&, int)> turrets = [&](const ParamEntry& c, int depth) {
        const ParamEntry* t = depth < 4 ? c.FindEntry("Turrets") : nullptr;
        if (!t || !t->IsClass())
            return false;
        for (int i = 0; i < t->GetEntryCount(); i++)
        {
            const ParamEntry& turret = t->GetEntry(i);
            if (turret.IsClass() && (real(turret.FindEntry("weapons")) || turrets(turret, depth + 1)))
                return true;
        }
        return false;
    };
    return turrets(cls, 0);
}

bool IsKindOf(const ParamEntry* cls, const char* base)
{
    const ParamEntry* vehicles = Arma1Pars().FindEntry("CfgVehicles");
    const ParamEntry* baseEntry = vehicles ? vehicles->FindEntry(base) : nullptr;
    const ParamClass* c = cls ? cls->GetClassInterface() : nullptr;
    const ParamClass* b = baseEntry ? baseEntry->GetClassInterface() : nullptr;
    return c && b && (c == b || c->IsDerivedFrom(*b));
}

// The Arma 1 crew poses of a vehicle class, seat by seat: driverAction, cargoAction[],
// and from its turrets the gunner's (MainTurret) and the commander's (a turret with
// primaryObserver=1, or one named like a commander) gunnerAction. Empty where it names none.
struct CrewPoses
{
    std::string driver, driverIn, gunner, gunnerIn, commander, commanderIn;
    std::vector<std::string> cargo;
};

const ParamEntry* CommanderTurret(const ParamEntry& turrets, int depth)
{
    for (int i = 0; i < turrets.GetEntryCount(); i++)
    {
        const ParamEntry& t = turrets.GetEntry(i);
        if (!t.IsClass())
            continue;
        const ParamEntry* observer = t.FindEntry("primaryObserver");
        if ((observer && !observer->IsClass() && !observer->IsArray() && (int)*observer == 1) ||
            Lower((const char*)t.GetName()).find("commander") != std::string::npos)
            return &t;
        if (depth < 2)
            if (const ParamEntry* sub = t.FindEntry("Turrets"); sub && sub->IsClass())
                if (const ParamEntry* found = CommanderTurret(*sub, depth + 1))
                    return found;
    }
    return nullptr;
}

CrewPoses CrewPosesOf(const ParamEntry& cls)
{
    CrewPoses p;
    p.driver = StringValue(cls, "driverAction");
    p.driverIn = StringValue(cls, "driverInAction");
    if (const ParamEntry* cargo = cls.FindEntry("cargoAction"); cargo && cargo->IsArray())
        for (int i = 0; i < cargo->GetSize(); i++)
            p.cargo.push_back((const char*)(RStringB)(*cargo)[i]);
    const ParamEntry* turrets = cls.FindEntry("Turrets");
    if (!turrets || !turrets->IsClass())
        return p;
    const ParamEntry* main = turrets->FindEntry("MainTurret");
    if (main && !main->IsClass())
        main = nullptr;
    if (main)
    {
        p.gunner = StringValue(*main, "gunnerAction");
        p.gunnerIn = StringValue(*main, "gunnerInAction");
    }
    if (const ParamEntry* commander = CommanderTurret(*turrets, 0); commander && commander != main)
    {
        p.commander = StringValue(*commander, "gunnerAction");
        p.commanderIn = StringValue(*commander, "gunnerInAction");
    }
    return p;
}

std::map<int, int>& CrewActionFallbacks()
{
    static std::map<int, int> fallbacks;
    return fallbacks;
}

// The first CWA vehicle action whose name holds `role` ("Cargo", "Gunner", ...), among the
// `cwaCount` CWA defines; -1 when none.
int CwaRoleAction(const char* role, int cwaCount)
{
    const std::string want = Lower(role);
    for (int i = 0; i < cwaCount; i++)
        if (Lower((const char*)GActionVehNames.GetName(i)).find(want) != std::string::npos)
            return i;
    return -1;
}

// Every crew pose an Arma 1 vehicle names and A1_CfgMovesMaleSdr has becomes a vehicle
// action "ManActA1_<state>" played as that state (`actions` is A1_CfgVehicleActions' body).
// Called once, before any Arma 1 man loads his moves (ActionVehMap sizes itself by the
// actions registered so far).
void RegisterCrewActions(const ParamEntry& states, std::string& actions)
{
    const ParamEntry* vehicles = Arma1Pars().FindEntryNoInheritance("CfgVehicles");
    if (!vehicles)
        return;
    const int cwaCount = GActionVehNames.FirstInvalidValue();
    const int roles[4] = {CwaRoleAction("Driver", cwaCount), CwaRoleAction("Gunner", cwaCount),
                          CwaRoleAction("Commander", cwaCount), CwaRoleAction("Cargo", cwaCount)};
    int added = 0;
    const auto add = [&](const std::string& state, int role) {
        if (state.empty() || !states.FindEntry(state.c_str()))
            return;
        const std::string action = "ManActA1_" + state;
        if (GActionVehNames.GetValue(action.c_str()) >= 0)
            return;
        const int id = GActionVehNames.AddValue(action.c_str());
        actions += "A1_" + state + "=\"" + state + "\";\r\n";
        CrewActionFallbacks()[id] = roles[role];
        added++;
    };
    for (int i = 0; i < vehicles->GetEntryCount(); i++)
    {
        const ParamEntry& cls = vehicles->GetEntry(i);
        if (!cls.IsClass())
            continue;
        const CrewPoses p = CrewPosesOf(cls);
        add(p.driver, 0);
        add(p.driverIn, 0);
        add(p.gunner, 1);
        add(p.gunnerIn, 1);
        add(p.commander, 2);
        add(p.commanderIn, 2);
        for (const std::string& c : p.cargo)
            add(c, 3);
    }
    LOG_INFO(Mission, "{}: {} Arma 1 crew poses registered as vehicle actions (ManActA1_<state>)", Label(), added);
}

// A crew pose as the vehicle action RegisterCrewActions made of it; empty when it made none.
std::string CrewActionName(const std::string& state)
{
    if (state.empty())
        return {};
    const std::string action = "ManActA1_" + state;
    return GActionVehNames.GetValue(action.c_str()) >= 0 ? action : std::string();
}

// The generated vehicle class's crew actions: its own Arma 1 poses, seat by seat. A seat
// whose pose is not registered keeps the CWA carrier's action; cargo only as a whole.
std::string CrewActionsText(const ParamEntry& a1, std::string& summary)
{
    const CrewPoses p = CrewPosesOf(a1);
    std::string text;
    const auto one = [&](const char* key, const std::string& state) {
        const std::string action = CrewActionName(state);
        if (action.empty())
            return;
        text += std::string("\t\t") + key + "=\"" + action + "\";\r\n";
        summary += std::string(" ") + key + "=" + state;
    };
    one("driverAction", p.driver);
    one("driverInAction", p.driverIn);
    one("gunnerAction", p.gunner);
    one("gunnerInAction", p.gunnerIn);
    one("commanderAction", p.commander);
    one("commanderInAction", p.commanderIn);
    if (!p.cargo.empty())
    {
        std::string list;
        bool all = true;
        for (size_t i = 0; i < p.cargo.size() && all; i++)
        {
            const std::string action = CrewActionName(p.cargo[i]);
            all = !action.empty();
            list += std::string(i ? "," : "") + "\"" + action + "\"";
        }
        if (all)
        {
            text += "\t\tcargoAction[]={" + list + "};\r\n";
            summary += " cargo=" + std::to_string(p.cargo.size()) + "x" + p.cargo[0];
        }
    }
    return text;
}

// An Arma 1 vehicle's main gun: the first real weapon on one of its turrets, else on the
// vehicle itself (horns, smoke and flare launchers, FakeWeapon and the searchlight are no
// weapons), in `weaponName`, and the lower-case simulation of the ammunition its first
// magazine holds: "shotbullet" for a machine gun (M2, DShKM, PK), "shotshell" for a grenade
// launcher or a cannon (MK19, AGS-30, D-30), "shotmissile" for a missile (TOW). Empty with
// an empty weaponName when there is no real weapon; empty with the name when its ammunition
// does not resolve.
std::string Arma1MainGunAmmo(const ParamEntry& vehicle, std::string& weaponName)
{
    weaponName.clear();
    const auto real = [](const std::string& lower) {
        return !lower.empty() && lower.find("horn") == std::string::npos && lower.find("smoke") == std::string::npos &&
               lower.find("flare") == std::string::npos && lower.find("fake") == std::string::npos &&
               lower.find("searchlight") == std::string::npos;
    };
    const auto firstReal = [&](const ParamEntry* weapons) -> std::string {
        if (!weapons || !weapons->IsArray())
            return {};
        for (int i = 0; i < weapons->GetSize(); i++)
        {
            const std::string w = (const char*)(RStringB)(*weapons)[i];
            if (real(Lower(w)))
                return w;
        }
        return {};
    };
    std::function<std::string(const ParamEntry&, int)> turrets = [&](const ParamEntry& c, int depth) -> std::string {
        const ParamEntry* t = depth < 4 ? c.FindEntry("Turrets") : nullptr;
        if (!t || !t->IsClass())
            return {};
        for (int i = 0; i < t->GetEntryCount(); i++)
        {
            const ParamEntry& turret = t->GetEntry(i);
            if (!turret.IsClass())
                continue;
            if (std::string w = firstReal(turret.FindEntry("weapons")); !w.empty())
                return w;
            if (std::string w = turrets(turret, depth + 1); !w.empty())
                return w;
        }
        return {};
    };
    weaponName = turrets(vehicle, 0);
    if (weaponName.empty())
        weaponName = firstReal(vehicle.FindEntry("weapons"));
    if (weaponName.empty())
        return {};
    const ParamEntry* weapon = FindConfigClass("CfgWeapons", weaponName.c_str());
    const ParamEntry* magazines = weapon ? weapon->FindEntry("magazines") : nullptr;
    if (!magazines || !magazines->IsArray() || magazines->GetSize() == 0)
        return {};
    const std::string magazine = (const char*)(RStringB)(*magazines)[0];
    const ParamEntry* mag = FindConfigClass("CfgMagazines", magazine.c_str());
    const std::string ammo = mag ? StringValue(*mag, "ammo") : std::string();
    const ParamEntry* ammoClass = ammo.empty() ? nullptr : FindConfigClass("CfgAmmo", ammo.c_str());
    return ammoClass ? Lower(StringValue(*ammoClass, "simulation")) : std::string();
}

// A number of an Arma 1 weapon, looked up on its first fire mode first (Arma 1 keeps
// reloadTime, autoFire and sound in modes such as "manual"), then on the weapon itself.
const ParamEntry* Arma1WeaponModeEntry(const ParamEntry& weapon, const char* key)
{
    if (const ParamEntry* modes = weapon.FindEntry("modes"); modes && modes->IsArray() && modes->GetSize() > 0)
    {
        const std::string mode = (const char*)(RStringB)(*modes)[0];
        if (_stricmp(mode.c_str(), "this") != 0)
            if (const ParamEntry* m = weapon.FindEntry(mode.c_str()); m && m->IsClass())
                if (const ParamEntry* e = m->FindEntry(key))
                    return e;
    }
    return weapon.FindEntry(key);
}

// Arma 1 ballistics (OP_A1_BALLISTICS=0: CWA's). The owner's decision of 2026-10-15: Arma 1
// armour only together with Arma 1 ammunition, so both go on and off together.
bool Arma1BallisticsOn()
{
    static const bool on = [] {
        const char* e = std::getenv(Generation() == 2 ? "OP_A2_BALLISTICS" : "OP_A1_BALLISTICS");
        return !(e && *e == '0');
    }();
    return on && (Generation() == 1 || Generation() == 2);
}

// Arma 3 ammunition for the infantry's magazines (OP_A3_BALLISTICS=0: the CWA carrier's).
// Vehicle weapons keep CWA's rounds: their armour is still the CWA carrier's (decision 3).
bool Arma3BallisticsOn()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_BALLISTICS");
        return !(e && *e == '0');
    }();
    return on && Generation() == 3;
}

// A generated CfgAmmo class A1a_<ammo> on the CWA ammunition `cwaAmmo` of the same kind
// (simulation, model, sounds, guidance), with the damage of the Arma 1 ammunition: hit,
// indirectHit, indirectHitRange. Returns cwaAmmo when ballistics are off or the Arma 1
// ammunition does not resolve.
// Arma 3 (`infantry`, a soldier's magazine): also its flight -- airFriction, coefGravity,
// timeToLive of a bullet, shell or grenade, the fuse of a thrown grenade, thrust and top speed of
// a rocket or missile -- and typicalSpeed (a3TypicalSpeed, ShotShell::SpeedHitScale).
std::string Arma1AmmoClass(const std::string& a1Ammo, const std::string& cwaAmmo, bool infantry = false)
{
    const bool arma3 = infantry && Arma3BallisticsOn();
    // Arma 3: its own sounds where the round lands and passes the listener, also with its
    // ballistics off (OP_A3_WEAPON_SOUNDS=0: the carrier's)
    static const bool a3Sounds = [] {
        const char* e = std::getenv("OP_A3_WEAPON_SOUNDS");
        return !(e && *e == '0');
    }();
    const bool arma3Sounds = infantry && a3Sounds && Generation() == 3;
    if ((!Arma1BallisticsOn() && !arma3 && !arma3Sounds) || a1Ammo.empty() || cwaAmmo.empty())
        return cwaAmmo;
    const ParamEntry* a1 = FindConfigClass("CfgAmmo", a1Ammo.c_str());
    const ParamEntry* cwaRoot = Pars.FindEntry("CfgAmmo");
    if (!a1 || !a1->IsClass() || !cwaRoot || !cwaRoot->FindEntry(cwaAmmo.c_str()))
        return cwaAmmo;
    const std::string generated = "A1a_" + a1Ammo;
    if (cwaRoot->FindEntry(generated.c_str()))
        return generated;
    std::string text = "class CfgAmmo\r\n{\r\n\tclass " + cwaAmmo + ";\r\n\tclass " + generated + ": " + cwaAmmo +
                       "\r\n\t{\r\n";
    int values = 0;
    for (const char* key : {"hit", "indirectHit", "indirectHitRange"})
    {
        const ParamEntry* e = Arma1BallisticsOn() || arma3 ? a1->FindEntry(key) : nullptr;
        if (!e || e->IsClass() || e->IsArray())
            continue;
        const float v = (float)*e;
        if (v < 0.0f || v > 100000.0f)
            continue;
        char line[96];
        std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, v);
        text += line;
        values++;
    }
    if (arma3)
    {
        // what the CWA carrier is decides what of Arma 3's flight applies: the engine flies a
        // missile by thrust and top speed, a bullet, shell or grenade by air friction and gravity
        const std::string cwaSim = Lower(StringValue(*cwaRoot->FindEntry(cwaAmmo.c_str()), "simulation"));
        const std::string a3Sim = Lower(StringValue(*a1, "simulation"));
        const bool missile = cwaSim == "shotmissile" || cwaSim == "shotrocket";
        const bool ballistic = cwaSim == "shotshell" || cwaSim == "shotbullet";
        const auto number = [&](const char* key, float& out) {
            const ParamEntry* e = a1->FindEntry(key);
            if (!e || e->IsClass() || e->IsArray())
                return false;
            out = (float)*e;
            return std::isfinite(out);
        };
        const auto write = [&](const char* key, float v) {
            char line[96];
            std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, v);
            text += line;
            values++;
        };
        float v = 0;
        if (ballistic)
        {
            // Arma 3 writes a bullet's drag negative, as this engine reads it (accel = v|v| airFriction);
            // a rocket's positive airFriction means something else and is never taken
            if (number("airFriction", v) && v < 0.0f && v > -0.1f)
                write("airFriction", v);
            if (number("coefGravity", v) && v > 0.0f && v < 10.0f)
                write("coefGravity", v);
            if (number("timeToLive", v) && v > 0.0f && v < 1000.0f)
                write("timeToLive", v);
            // the hand grenade's fuse (GrenadeHand: 5 s); a 40 mm grenade or a bullet goes off on contact
            if (a3Sim == "shotgrenade" && number("explosionTime", v) && v > 0.0f && v < 60.0f)
                write("explosionTime", v);
            if (a3Sim == "shotbullet" && number("typicalSpeed", v) && v > 0.0f && v < 5000.0f)
                write("a3TypicalSpeed", v);
        }
        if (missile)
        {
            for (const char* key : {"maxSpeed", "thrust", "thrustTime", "initTime"})
                if (number(key, v) && v >= 0.0f && v < 10000.0f)
                    write(key, v);
        }
    }
    // Arma 3: where the round lands (hit lists by surface) and passes the listener (fly-by,
    // supersonic crack) -- for rounds the carrier fires as bullets; rockets, shells and grenades
    // keep the carrier's explosion
    if (arma3Sounds)
    {
        const std::string sim = Lower(StringValue(*cwaRoot->FindEntry(cwaAmmo.c_str()), "simulation"));
        if (sim == "shotbullet" || sim == "shotspread")
            text += Arma3AmmoSoundsText(*a1, values);
    }
    // Arma 2: where a round lands it sounds like Arma 2's -- earth, buildings, a man, armour --
    // instead of CWA's ricochets. Arma 2 names more surfaces than CWA's four; each CWA list
    // takes its nearest (hitGround: hitGroundSoft), with the samples and probabilities Arma 2
    // gives them. OP_A2_WEAPON_SOUNDS=0 keeps CWA's.
    static const bool a2HitSounds = [] {
        const char* e = std::getenv("OP_A2_WEAPON_SOUNDS");
        return !(e && *e == '0');
    }();
    if (Generation() == 2 && a2HitSounds)
    {
        static const char* const lists[][2] = {
            {"hitGround", "hitGroundSoft"}, {"hitMan", "hitMan"}, {"hitArmor", "hitArmor"}, {"hitBuilding", "hitBuilding"}};
        std::set<std::string> written; // a sample several lists name is written once (run 46: "soundHit: Member already defined")
        for (const auto& [cwaKey, a2Key] : lists)
        {
            const ParamEntry* list = a1->FindEntry(a2Key);
            if (!list || !list->IsArray())
                continue;
            std::string samples, entries;
            int n = 0;
            for (int i = 0; i + 1 < list->GetSize(); i += 2)
            {
                const std::string sample = (const char*)(*list)[i].GetValue();
                const std::string triple = Arma2SoundTriple(a1->FindEntry(sample.c_str()));
                if (triple.empty())
                    continue;
                const std::string own = "a2_" + sample;
                if (written.insert(Lower(own)).second)
                    samples += "\t\t" + own + "[]={" + triple + "};\r\n";
                char prob[32];
                std::snprintf(prob, sizeof(prob), ",%g", (float)(*list)[i + 1]);
                entries += std::string(n++ ? "," : "") + "\"" + own + "\"" + prob;
            }
            if (n == 0)
                continue;
            text += samples + "\t\t" + cwaKey + "[]={" + entries + "};\r\n";
            values++;
        }
    }
    text += "\t};\r\n};\r\n";
    if (values == 0)
        return cwaAmmo;
    ImportIntoPars(text, generated.c_str());
    if (!(Pars >> "CfgAmmo").FindEntry(generated.c_str()))
        return cwaAmmo;
    return generated;
}

// Arma 1 vehicle weapons rebuilt on CWA ones (OP_A1_VEHICLE_WEAPONS=0: the CWA carrier's).
// For the gunner's weapons (the first turret that has a real one) a generated CfgWeapons
// class A1v_<weapon> per Arma 1 weapon: its Arma 1 name, rounds per magazine, rate of fire,
// muzzle velocity and sound, on the CWA weapon and ammunition of its kind -- bullets on
// CWA's 7.62 / 12.7 / 30 mm machine guns, 30/40 mm grenades on the M203 grenade, shells on
// CWA's tank shells, rockets on the Zuni or 57 mm rocket, anti-armour missiles on the AT-3
// (aircraft: the Hellfire), bombs on the laser-guided bomb, anti-aircraft missiles on CWA's AA
// launcher. Returns the vehicle's weapons[]/magazines[]
// lines (empty when there is nothing to rebuild) and what was done in `summary`.
std::string Arma1VehicleWeaponsText(const ParamEntry& vehicle, std::string& summary, bool air)
{
    summary.clear();
    const ParamEntry* turret = nullptr;
    std::function<const ParamEntry*(const ParamEntry&, int)> find = [&](const ParamEntry& c,
                                                                        int depth) -> const ParamEntry* {
        const ParamEntry* t = depth < 4 ? c.FindEntry("Turrets") : nullptr;
        if (!t || !t->IsClass())
            return nullptr;
        for (int i = 0; i < t->GetEntryCount(); i++)
        {
            const ParamEntry& tr = t->GetEntry(i);
            if (!tr.IsClass())
                continue;
            std::string w;
            if (const ParamEntry* ws = tr.FindEntry("weapons"); ws && ws->IsArray())
                for (int k = 0; k < ws->GetSize() && w.empty(); k++)
                {
                    const std::string name = Lower((const char*)(RStringB)(*ws)[k]);
                    if (name.find("horn") == std::string::npos && name.find("smoke") == std::string::npos &&
                        name.find("flare") == std::string::npos && name.find("fake") == std::string::npos &&
                        name.find("searchlight") == std::string::npos)
                        w = name;
                }
            if (!w.empty())
                return &tr;
            if (const ParamEntry* inner = find(tr, depth + 1))
                return inner;
        }
        return nullptr;
    };
    turret = find(vehicle, 0);
    // An aircraft's own weapons are its pilot's (the A-10's GAU-8, the UH-60's FFAR); a turret
    // with weapons is its gunner's (the AH-1W's M197). CWA has one weapons list per vehicle, so
    // an aircraft carries both; a ground vehicle the turret's.
    std::vector<std::pair<const ParamEntry*, const ParamEntry*>> sources;
    if (air)
        sources.emplace_back(vehicle.FindEntry("weapons"), vehicle.FindEntry("magazines"));
    if (turret)
        sources.emplace_back(turret->FindEntry("weapons"), turret->FindEntry("magazines"));
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    const ParamEntry* cwaAmmoRoot = Pars.FindEntry("CfgAmmo");
    if (!cwaWeapons || !cwaAmmoRoot)
        return {};

    std::string weaponList, magazineList;
    for (const auto& [weapons, turretMags] : sources)
    for (int i = 0; weapons && weapons->IsArray() && i < weapons->GetSize(); i++)
    {
        const std::string name = (const char*)(RStringB)(*weapons)[i];
        const std::string lower = Lower(name);
        if (lower.find("horn") != std::string::npos || lower.find("smoke") != std::string::npos ||
            lower.find("flare") != std::string::npos || lower.find("fake") != std::string::npos ||
            lower.find("searchlight") != std::string::npos)
            continue;
        const ParamEntry* weapon = FindConfigClass("CfgWeapons", name.c_str());
        if (!weapon || !weapon->IsClass())
            continue;
        // the turret's magazines this weapon takes; else the weapon's own first one
        std::vector<std::string> mags;
        const ParamEntry* own = weapon->FindEntry("magazines");
        const auto takes = [&](const std::string& mag) {
            for (int k = 0; own && own->IsArray() && k < own->GetSize(); k++)
                if (_stricmp((const char*)(RStringB)(*own)[k], mag.c_str()) == 0)
                    return true;
            return false;
        };
        for (int k = 0; turretMags && turretMags->IsArray() && k < turretMags->GetSize(); k++)
        {
            const std::string mag = (const char*)(RStringB)(*turretMags)[k];
            if (takes(mag))
                mags.push_back(mag);
        }
        if (mags.empty() && own && own->IsArray() && own->GetSize() > 0)
            mags.push_back((const char*)(RStringB)(*own)[0]);
        if (mags.empty())
            continue;
        const ParamEntry* mag = FindConfigClass("CfgMagazines", mags[0].c_str());
        if (!mag)
            continue;
        const std::string ammoName = StringValue(*mag, "ammo");
        const ParamEntry* ammo = ammoName.empty() ? nullptr : FindConfigClass("CfgAmmo", ammoName.c_str());
        const std::string sim = ammo ? Lower(StringValue(*ammo, "simulation")) : std::string();
        const std::string a = Lower(ammoName) + " " + Lower(mags[0]);
        const auto has = [&](const char* w) { return a.find(w) != std::string::npos; };

        // A cannon (D-81, M256, 2A28 ...) keeps its magazines apart: Arma 1 loads SABOT and HE
        // into one gun. Rebuilt the way CWA builds Gun120 -- a gun class whose magazines[] name
        // generated magazine classes A1m_<magazine>, each on CWA's anti-armour (Heat120/73) or
        // high-explosive (Shell120/73) round of its calibre, with the Arma 1 name, rounds,
        // muzzle velocity, reload time, sound and damage.
        const bool grenadeShell = sim == "shotshell" &&
                                  (Lower(ammoName).rfind("g_", 0) == 0 || has("grenade") || has("40mm") || has("30mm"));
        if (sim == "shotshell" && !grenadeShell)
        {
            const bool big = has("120") || has("122") || has("125");
            const std::string cwaGun = big ? "Gun120" : "Gun73";
            if (!cwaWeapons->FindEntry(cwaGun.c_str()))
            {
                summary += " '" + name + "' (cannon: no " + cwaGun + ")";
                continue;
            }
            std::vector<std::string> distinct;
            for (const std::string& m : mags)
            {
                bool dup = false;
                for (const std::string& d : distinct)
                    dup = dup || _stricmp(d.c_str(), m.c_str()) == 0;
                if (!dup)
                    distinct.push_back(m);
            }
            std::string magNames, kinds;
            for (const std::string& m : distinct)
            {
                const ParamEntry* mc = FindConfigClass("CfgMagazines", m.c_str());
                if (!mc)
                    continue;
                const std::string am = StringValue(*mc, "ammo");
                const std::string l = Lower(am + " " + m);
                const bool antiArmour = l.find("sabot") != std::string::npos || l.find("heat") != std::string::npos ||
                                        l.find("_ap") != std::string::npos || l.find("apds") != std::string::npos;
                const std::string cwaMag = std::string(antiArmour ? "Heat" : "Shell") + (big ? "120" : "73");
                if (!cwaWeapons->FindEntry(cwaMag.c_str()))
                    continue;
                const std::string genMag = "A1m_" + m;
                if (!cwaWeapons->FindEntry(genMag.c_str()))
                {
                    std::string mt = "class CfgWeapons\r\n{\r\n\tclass " + cwaMag + ";\r\n\tclass " + genMag + ": " +
                                     cwaMag + "\r\n\t{\r\n\t\tscopeWeapon=0;\r\n\t\tscopeMagazine=2;\r\n";
                    const std::string md = StringValue(*mc, "displayName");
                    for (const char* key : {"displayName", "displayNameMagazine", "shortNameMagazine"})
                    {
                        mt += std::string("\t\t") + key + "=";
                        QuoteConfigString(mt, md.empty() ? m.c_str() : md.c_str());
                        mt += ";\r\n";
                    }
                    mt += "\t\tammo=\"" + Arma1AmmoClass(am, cwaMag) + "\";\r\n";
                    char line[128];
                    if (const ParamEntry* count = mc->FindEntry("count"); count && !count->IsClass() && !count->IsArray())
                    {
                        std::snprintf(line, sizeof(line), "\t\tcount=%d;\r\n", std::max(1, (int)*count));
                        mt += line;
                    }
                    if (const ParamEntry* v = mc->FindEntry("initSpeed"); v && !v->IsClass() && !v->IsArray() && (float)*v > 0)
                    {
                        std::snprintf(line, sizeof(line), "\t\tinitSpeed=%g;\r\n", (float)*v);
                        mt += line;
                    }
                    if (const ParamEntry* r = Arma1WeaponModeEntry(*weapon, "reloadTime");
                        r && !r->IsClass() && !r->IsArray() && (float)*r > 0)
                    {
                        std::snprintf(line, sizeof(line), "\t\treloadTime=%g;\r\n", (float)*r);
                        mt += line;
                    }
                    if (Generation() == 3)
                    {
                        // Arma 3: the weapon's own shot (its sound set's first sample)
                        if (const std::string shot = Arma3WeaponShotSound(*weapon); !shot.empty())
                        {
                            mt += "\t\tsound[]={";
                            QuoteConfigString(mt, shot.c_str());
                            mt += ",1,1};\r\n";
                        }
                    }
                    else if (Generation() == 2)
                    {
                        if (const std::string shot = Arma2WeaponShot(*weapon); !shot.empty())
                            mt += "\t\tsound[]={" + shot + "};\r\n";
                    }
                    else if (const ParamEntry* snd = Arma1WeaponModeEntry(*weapon, "sound"); snd && snd->IsArray() && snd->GetSize() >= 3)
                    {
                        const std::string file = (const char*)(RStringB)(*snd)[0];
                        if (!file.empty())
                        {
                            mt += "\t\tsound[]={";
                            QuoteConfigString(mt, file.c_str());
                            std::snprintf(line, sizeof(line), ",%g,%g};\r\n", (float)(*snd)[1], (float)(*snd)[2]);
                            mt += line;
                        }
                    }
                    mt += "\t};\r\n};\r\n";
                    ImportIntoPars(mt, genMag.c_str());
                }
                if (!cwaWeapons->FindEntry(genMag.c_str()))
                    continue;
                magNames += (magNames.empty() ? "\"" : ",\"") + genMag + "\"";
                kinds += " " + m + "->" + cwaMag;
            }
            if (magNames.empty())
            {
                summary += " '" + name + "' (cannon: no magazine)";
                continue;
            }
            const std::string generated = "A1v_" + name;
            if (!cwaWeapons->FindEntry(generated.c_str()))
            {
                std::string text = "class CfgWeapons\r\n{\r\n\tclass " + cwaGun + ";\r\n\tclass " + generated + ": " +
                                   cwaGun + "\r\n\t{\r\n\t\tscopeWeapon=2;\r\n\t\tdisplayName=";
                const std::string display = StringValue(*weapon, "displayName");
                QuoteConfigString(text, display.empty() ? name.c_str() : display.c_str());
                text += ";\r\n\t\tmagazines[]={" + magNames + "};\r\n\t};\r\n};\r\n";
                ImportIntoPars(text, generated.c_str());
            }
            if (!cwaWeapons->FindEntry(generated.c_str()))
                continue;
            weaponList += (weaponList.empty() ? "\"" : ",\"") + generated + "\"";
            for (const std::string& m : mags)
                if (cwaWeapons->FindEntry(("A1m_" + m).c_str()))
                    magazineList += std::string(magazineList.empty() ? "\"" : ",\"") + "A1m_" + m + "\"";
            summary += " '" + name + "' -> " + cwaGun + kinds + " x" + std::to_string(mags.size());
            continue;
        }

        const char* base = nullptr;
        const char* cwaAmmo = nullptr;
        if (sim == "shotbullet")
        {
            if (has("20mm") || has("23mm") || has("25mm") || has("30mm") || has("_30") || has("2a42") ||
                has("35mm") || has("_35") || has("40mm")) // Arma 3: the Cheetah's 35 mm, the 40 mm cannons
                base = "MachineGun30", cwaAmmo = "Bullet30";
            else if (has("127") || has("12_7") || has("145") || has("14_5"))
                base = "MachineGun12_7", cwaAmmo = "Bullet12_7";
            else
                base = "MachineGun7_6", cwaAmmo = "Bullet7_6";
        }
        else if (sim == "shotshell")
        {
            const bool grenade = Lower(ammoName).rfind("g_", 0) == 0 || has("grenade") || has("40mm") || has("30mm");
            if (grenade)
                base = "MachineGun7_6", cwaAmmo = "Grenade";
            else
                base = "MachineGun7_6", cwaAmmo = (has("120") || has("122") || has("125")) ? "Shell120" : "Shell73";
        }
        else if (sim == "shotrocket")
        {
            // unguided rockets: 57 mm on CWA's Rocket57x64, FFAR (70 mm) and S-8 (80 mm) on the
            // Zuni; the Camel's dropped grenades have no CWA kind
            if (Lower(ammoName).rfind("g_", 0) != 0)
            {
                if (has("57mm") || has("_57"))
                    base = "Rocket57x64", cwaAmmo = "Rocket57";
                else
                    base = "ZuniLauncher38", cwaAmmo = "Zuni";
            }
        }
        else if (sim == "shotmissile")
        {
            const ParamEntry* lock = ammo ? ammo->FindEntry("airLock") : nullptr;
            // Arma 1/2: airLock 1 locks on aircraft; Arma 3: 2 is air only (Titan AA, ASRAAM),
            // 1 air and ground
            const int lockValue = lock && !lock->IsClass() && !lock->IsArray() ? (int)*lock : 0;
            const bool antiAir = Generation() >= 3 ? lockValue >= 2 : lockValue == 1;
            if (antiAir)
            {
                // Sidewinder, R-73, Stinger: CWA's own anti-aircraft launcher, not an AT missile
                for (const auto& [w, am] : {std::pair<const char*, const char*>{"AALauncher", "AA"},
                                            std::pair<const char*, const char*>{"9K32Launcher", "AA"},
                                            std::pair<const char*, const char*>{"StingerLauncher", "Stinger"}})
                    if (cwaWeapons->FindEntry(w) && cwaAmmoRoot->FindEntry(am))
                    {
                        base = w, cwaAmmo = am;
                        break;
                    }
            }
            else if (Lower(ammoName).rfind("bo_", 0) == 0)
                base = "LaserGuidedBombLauncher", cwaAmmo = "LaserGuidedBomb"; // GBU-12
            else if (air)
                base = "HellfireLauncherCobra", cwaAmmo = "Hellfire"; // Hellfire, Maverick, Vikhr, Ch-29
            else
                base = "AT3Launcher", cwaAmmo = "AT3";
        }
        if (base && !cwaAmmoRoot->FindEntry(cwaAmmo))
            base = nullptr;
        if (!base || !cwaWeapons->FindEntry(base))
        {
            summary += " '" + name + "' (" + (sim.empty() ? "unknown" : sim) + ": no CWA kind)";
            continue;
        }
        const std::string generated = "A1v_" + name;
        if (!cwaWeapons->FindEntry(generated.c_str()))
        {
            std::string text = "class CfgWeapons\r\n{\r\n\tclass " + std::string(base) + ";\r\n\tclass " + generated +
                               ": " + base + "\r\n\t{\r\n\t\tscopeWeapon=2;\r\n\t\tscopeMagazine=2;\r\n";
            // hard mounted (weaponType, which WeaponType reads): AALauncher is the CWA soldier's AA launcher (a secondary weapon), which
            // no aircraft has a slot for -- the AV-8B (AA)'s Sidewinders and the Su-34's R-73s were
            // dropped at AddWeapon and both flew with the cannon only (owner, 2026-10-25)
            text += "\t\tweaponType=65536;\r\n";
            // its round's sound for each round (EntityAI::FireWeaponEffects), not CWA's MG loop:
            // the HMMWV's M2 sounded like single shots, the AH-1Z's M197 like a looping triple
            text += "\t\ta1SoundPerRound=1;\r\n\t\tsoundContinuous=0;\r\n";
            const std::string display = StringValue(*weapon, "displayName");
            const std::string magDisplay = StringValue(*mag, "displayName");
            text += "\t\tdisplayName=";
            QuoteConfigString(text, display.empty() ? name.c_str() : display.c_str());
            text += ";\r\n\t\tdisplayNameMagazine=";
            QuoteConfigString(text, magDisplay.empty() ? mags[0].c_str() : magDisplay.c_str());
            text += ";\r\n\t\tshortNameMagazine=";
            QuoteConfigString(text, magDisplay.empty() ? mags[0].c_str() : magDisplay.c_str());
            text += ";\r\n\t\tammo=\"" + Arma1AmmoClass(ammoName, cwaAmmo) + "\";\r\n";
            char line[128];
            if (const ParamEntry* count = mag->FindEntry("count"); count && !count->IsClass() && !count->IsArray())
            {
                std::snprintf(line, sizeof(line), "\t\tcount=%d;\r\n", std::max(1, (int)*count));
                text += line;
            }
            if (const ParamEntry* v = mag->FindEntry("initSpeed"); v && !v->IsClass() && !v->IsArray() && (float)*v > 0)
            {
                std::snprintf(line, sizeof(line), "\t\tinitSpeed=%g;\r\n", (float)*v);
                text += line;
            }
            if (const ParamEntry* r = Arma1WeaponModeEntry(*weapon, "reloadTime");
                r && !r->IsClass() && !r->IsArray() && (float)*r > 0)
            {
                std::snprintf(line, sizeof(line), "\t\treloadTime=%g;\r\n", (float)*r);
                text += line;
            }
            if (const ParamEntry* af = Arma1WeaponModeEntry(*weapon, "autoFire"); af && !af->IsClass() && !af->IsArray())
            {
                std::snprintf(line, sizeof(line), "\t\tautoFire=%d;\r\n", (int)*af ? 1 : 0);
                text += line;
            }
            if (Generation() == 3)
            {
                // Arma 3: the weapon's own shot (its sound set's first sample)
                if (const std::string shot = Arma3WeaponShotSound(*weapon); !shot.empty())
                {
                    text += "\t\tsound[]={";
                    QuoteConfigString(text, shot.c_str());
                    text += ",1,1};\r\n";
                }
            }
            else if (Generation() == 2)
            {
                // Arma 2's soundBegin/begin1 (or sound[] before 1.05), at its own volume and pitch
                if (const std::string shot = Arma2WeaponShot(*weapon); !shot.empty())
                    text += "\t\tsound[]={" + shot + "};\r\n";
            }
            else if (const ParamEntry* s = Arma1WeaponModeEntry(*weapon, "sound"); s && s->IsArray() && s->GetSize() >= 3)
            {
                std::string file = (const char*)(RStringB)(*s)[0];
                if (!file.empty())
                {
                    text += "\t\tsound[]={";
                    QuoteConfigString(text, file.c_str());
                    std::snprintf(line, sizeof(line), ",%g,%g};\r\n", (float)(*s)[1], (float)(*s)[2]);
                    text += line;
                }
            }
            text += "\t};\r\n};\r\n";
            ImportIntoPars(text, generated.c_str());
        }
        if (!cwaWeapons->FindEntry(generated.c_str()))
            continue;
        weaponList += (weaponList.empty() ? "\"" : ",\"") + generated + "\"";
        for (size_t k = 0; k < mags.size(); k++)
            magazineList += (magazineList.empty() ? "\"" : ",\"") + generated + "\"";
        summary += " '" + name + "' -> " + base + "/" + cwaAmmo + " x" + std::to_string(mags.size());
    }
    if (weaponList.empty())
        return {};
    return "\t\tweapons[]={" + weaponList + "};\r\n\t\tmagazines[]={" + magazineList + "};\r\n";
}

// The smoke launchers and flare dispensers an Arma 1/2/3 vehicle declares (a SmokeLauncher or CMFlareLauncher
// weapon in the vehicle's or one of its turrets' weapons[], and the magazines[] it takes), as the two keys the
// engine's countermeasures read (World/Entities/Vehicles/Ground/VehicleSmoke.cpp): opSmokeSalvos (a SmokeLauncherMag's
// count is salvos) and opFlares (a flare magazine's count is cartridges).
// Arma1VehicleWeaponsText leaves these weapons out (they are not guns), so without this an Arma tank threw no smoke
// and an Arma helicopter dropped no flares (work package 4, FABLE-AUDIT-SI-VBS1R-20261130; the idea is the VBS1R
// fork's TankSmoke / Decoys). OP_VEHICLE_SMOKE=0 (or POSEIDON_VEHICLE_SMOKE=0) leaves them out.
std::string CountermeasuresText(const ParamEntry& vehicle)
{
    using namespace Poseidon::Countermeasures;
    for (const char* name : {"POSEIDON_VEHICLE_SMOKE", "OP_VEHICLE_SMOKE"})
        if (const char* v = std::getenv(name); v && *v == '0')
            return {};
    int smoke = 0, flares = 0;
    bool smokeWeapon = false, flareWeapon = false;
    const auto magazineCount = [](const std::string& name) {
        int n = 0;
        if (const ParamEntry* mag = FindConfigClass("CfgMagazines", name.c_str()))
            if (const ParamEntry* c = mag->FindEntry("count"); c && !c->IsClass() && !c->IsArray())
                n = (int)*c;
        return n > 0 ? n : LeadingCount(name.c_str());
    };
    const auto scan = [&](const ParamEntry& scope) {
        const ParamEntry* weapons = scope.FindEntry("weapons");
        const ParamEntry* magazines = scope.FindEntry("magazines");
        for (int i = 0; weapons && weapons->IsArray() && i < weapons->GetSize(); i++)
        {
            const std::string weaponName = (const char*)(RStringB)(*weapons)[i];
            const bool isSmoke = IsSmokeLauncherWeapon(weaponName.c_str());
            const bool isFlare = IsFlareDispenserWeapon(weaponName.c_str());
            if (!isSmoke && !isFlare)
                continue;
            (isSmoke ? smokeWeapon : flareWeapon) = true;
            const ParamEntry* weapon = FindConfigClass("CfgWeapons", weaponName.c_str());
            const ParamEntry* takes = weapon ? weapon->FindEntry("magazines") : nullptr;
            for (int k = 0; magazines && magazines->IsArray() && k < magazines->GetSize(); k++)
            {
                const std::string mag = (const char*)(RStringB)(*magazines)[k];
                bool accepted = false;
                for (int m = 0; takes && takes->IsArray() && m < takes->GetSize(); m++)
                    if (_stricmp((const char*)(RStringB)(*takes)[m], mag.c_str()) == 0)
                        accepted = true;
                if (!accepted)
                    accepted = isSmoke ? IsSmokeLauncherMagazine(mag.c_str()) : IsFlareMagazine(mag.c_str());
                if (accepted)
                    (isSmoke ? smoke : flares) += magazineCount(mag);
            }
        }
    };
    std::function<void(const ParamEntry&, int)> walk = [&](const ParamEntry& cls, int depth) {
        scan(cls);
        const ParamEntry* turrets = depth < 4 ? cls.FindEntry("Turrets") : nullptr;
        for (int i = 0; turrets && turrets->IsClass() && i < turrets->GetEntryCount(); i++)
            if (const ParamEntry& t = turrets->GetEntry(i); t.IsClass())
                walk(t, depth + 1);
    };
    walk(vehicle, 0);
    // a launcher the config names without a countable magazine: the usual two salvos / thirty cartridges
    if (smokeWeapon && smoke <= 0)
        smoke = 2;
    if (flareWeapon && flares <= 0)
        flares = 30;
    // Always both keys: an Arma vehicle that declares none carries none, whatever stock CWA vehicle it is built on
    std::string text;
    char line[64];
    std::snprintf(line, sizeof(line), "\t\topSmokeSalvos=%d;\r\n", std::min(smoke, 12));
    text += line;
    std::snprintf(line, sizeof(line), "\t\topFlares=%d;\r\n", std::min(flares, 480));
    text += line;
    return text;
}
} // namespace

void LoadConfig()
{
    if (!Active() || ConfigLoaded())
        return;
    ConfigLoaded() = true;

    std::vector<LoadedConfig> configs;
    int stringtables = 0;

    // Dta\bin.pbo: the base config and global stringtable (Arma 2 keeps its global
    // strings in Dta\languagecore.pbo; Operation Arrowhead adds Expansion\Dta). Opened
    // as private banks, never added to GFileBanks, so CWA's own bin\ keeps answering
    // CWA's lookups. Later Dta folders override earlier ones.
    int baseConfigs = 0;
    for (const std::string& dtaFolder : DtaFolders())
    {
        // Arma 3 keeps only bin.pbo (and core.pbo) in Dta; its stringtables are in Addons.
        for (const char* archive : {"bin", "languagecore", "languagecore_f"})
        {
            const std::string binPath = dtaFolder + "\\" + archive;
            std::error_code missing;
            if (std::string(archive) != "bin" && !std::filesystem::is_regular_file(binPath + ".pbo", missing))
                continue; // an absent archive is no error (opening it logs a critical one)
            QFBank dta;
            if (!dta.open(RString(binPath.c_str())))
            {
                if (std::string(archive) == "bin")
                    LOG_WARN(Mission, "{}: {}.pbo not readable, base config missing", Label(), binPath);
                continue;
            }
            dta.Lock();
            const auto readPrivate = [&](const std::string& name)
            {
                std::vector<uint8_t> bytes;
                Ref<IFileBuffer> buf = dta.Read(name.c_str());
                if (buf && buf->GetSize() > 0)
                    bytes.assign(reinterpret_cast<const uint8_t*>(buf->GetData()),
                                 reinterpret_cast<const uint8_t*>(buf->GetData()) + buf->GetSize());
                return bytes;
            };
            for (const std::string& name : BankFiles(dta, IsStringtable))
            {
                const std::vector<uint8_t> bytes = readPrivate(name);
                if (bytes.empty())
                    continue;
                LoadArma1StringtableFromMemory(("dta:" + binPath + "\\" + name).c_str(),
                                               reinterpret_cast<const char*>(bytes.data()), bytes.size());
                stringtables++;
            }
            for (const std::string& name : BankFiles(dta, IsConfigBin))
            {
                const std::string path = binPath + ".pbo:" + name;
                try
                {
                    LoadedConfig cfg;
                    cfg.source = path;
                    cfg.isBase = true;
                    if (Generation() >= 2)
                    {
                        cfg.tree = RapTree(readPrivate(name)).Read();
                        LOG_INFO(Mission, "{}: read {}", Label(), path);
                    }
                    else
                    {
                        const std::string text = RapToText(readPrivate(name)).Convert();
                        cfg.hasDeletes = text.find(kDeleteMarker) != std::string::npos;
                        LOG_INFO(Mission, "{}: parsing {} ({} bytes)", Label(), path, text.size());
                        cfg.file = std::make_unique<ParamFile>();
                        QIStream in(text.data(), static_cast<int>(text.size()));
                        cfg.file->Parse(in);
                    }
                    configs.insert(configs.begin() + baseConfigs, std::move(cfg));
                    baseConfigs++;
                }
                catch (const std::exception& e)
                {
                    LOG_WARN(Mission, "{}: config {} not read: {}", Label(), path, e.what());
                }
            }
            dta.close();
        }
    }
    for (const std::string& prefix : BankPrefixes())
    {
        QFBank* bank = FindBank(prefix);
        if (!bank)
            continue;
        for (const std::string& name : BankFiles(*bank, IsStringtable))
        {
            LoadStringtable("Arma1", RString((prefix + name).c_str()), 0, false);
            stringtables++;
        }
        for (const std::string& name : BankFiles(*bank, IsConfigBin))
        {
            const std::string path = prefix + name;
            try
            {
                LoadedConfig cfg;
                cfg.source = path;
                if (Generation() >= 2)
                {
                    cfg.tree = RapTree(ReadArchiveFile(path)).Read();
                    if (const RapNode* patches = cfg.tree->Find("cfgpatches"))
                    {
                        for (const auto& patch : patches->children)
                        {
                            if (!patch->isClass || patch->isExtern)
                                continue;
                            cfg.patches.push_back(Lower(patch->name));
                            if (const RapNode* req = patch->Find("requiredaddons"))
                                for (const std::string& r : req->strings)
                                    cfg.requiredAddons.push_back(Lower(r));
                        }
                    }
                    configs.push_back(std::move(cfg));
                    continue;
                }
                const std::string text = RapToText(ReadArchiveFile(path)).Convert();
                cfg.hasDeletes = text.find(kDeleteMarker) != std::string::npos;
                LOG_INFO(Mission, "{}: parsing {} ({} bytes)", Label(), path, text.size());
                cfg.file = std::make_unique<ParamFile>();
                QIStream in(text.data(), static_cast<int>(text.size()));
                cfg.file->Parse(in);
                if (const ParamEntry* patches = cfg.file->FindEntry("CfgPatches"))
                {
                    for (int i = 0; i < patches->GetEntryCount(); i++)
                    {
                        const ParamEntry& patch = patches->GetEntry(i);
                        if (!patch.IsClass())
                            continue;
                        cfg.patches.push_back(Lower((const char*)patch.GetName()));
                        if (const ParamEntry* req = patch.FindEntry("requiredAddons"))
                            for (int k = 0; k < req->GetSize(); k++)
                                cfg.requiredAddons.push_back(Lower((const char*)(RStringB)(*req)[k]));
                    }
                }
                configs.push_back(std::move(cfg));
            }
            catch (const std::exception& e)
            {
                LOG_WARN(Mission, "{}: config {} not read: {}", Label(), path, e.what());
            }
        }
    }

    auto mergedTree = std::make_unique<RapNode>();
    mergedTree->isClass = true;
    // requiredAddons order (Kahn), bin first; unknown requirements are ignored.
    std::set<std::string> known;
    for (const auto& c : configs)
        known.insert(c.patches.begin(), c.patches.end());
    std::set<std::string> done;
    std::vector<bool> merged(configs.size(), false);
    size_t mergedCount = 0;
    while (mergedCount < configs.size())
    {
        bool progress = false;
        for (size_t i = 0; i < configs.size(); i++)
        {
            if (merged[i])
                continue;
            bool ready = true;
            for (const std::string& r : configs[i].requiredAddons)
                if (known.count(r) && !done.count(r) &&
                    std::find(configs[i].patches.begin(), configs[i].patches.end(), r) == configs[i].patches.end())
                    ready = false;
            if (!ready)
                continue;
            LOG_DEBUG(Mission, "{}: merging {}", Label(), configs[i].source);
            if (configs[i].tree)
                MergeRap(*mergedTree, *configs[i].tree);
            else
            {
                Arma1Pars().Update(*configs[i].file);
                if (configs[i].hasDeletes)
                    ApplyArmaDeletes(Arma1Pars());
            }
            done.insert(configs[i].patches.begin(), configs[i].patches.end());
            merged[i] = true;
            mergedCount++;
            progress = true;
        }
        if (!progress)
        {
            for (size_t i = 0; i < configs.size(); i++)
                if (!merged[i])
                {
                    LOG_WARN(Mission, "{}: dependency cycle, merging {} anyway", Label(), configs[i].source);
                    if (configs[i].tree)
                        MergeRap(*mergedTree, *configs[i].tree);
                    else
                    {
                        Arma1Pars().Update(*configs[i].file);
                        if (configs[i].hasDeletes)
                            ApplyArmaDeletes(Arma1Pars());
                    }
                    merged[i] = true;
                    mergedCount++;
                }
        }
    }
    if (!mergedTree->children.empty())
    {
        // Arma 2: the merged tree, written once with every base ahead of its users.
        std::string text;
        WriteRap(*mergedTree, text, 0);
        LOG_INFO(Mission, "{}: parsing the merged config ({} bytes of text)", Label(), text.size());
        QIStream in(text.data(), static_cast<int>(text.size()));
        Arma1Pars().Parse(in);
    }
    Arma1Pars().SetFile(&Arma1Pars());
    const ParamEntry* vehicles = Arma1Pars().FindEntry("CfgVehicles");
    LOG_INFO(Mission, "{}: config read from {} archives ({} CfgVehicles classes, {} stringtables)", Label(),
             configs.size(), vehicles ? vehicles->GetEntryCount() : 0, stringtables);
    // OP_A1_EDITOR_DUMP=1 (tests): build and log the editor's Arma 1 list right away
    if (const char* e = std::getenv("OP_A1_EDITOR_DUMP"); e && *e == '1')
        PrepareEditorClasses();
}

namespace
{
bool IsMissionSqm(const std::string& n)
{
    return n == "mission.sqm" || (n.size() > 12 && n.compare(n.size() - 12, 12, "\\mission.sqm") == 0);
}
} // namespace

std::vector<std::string> MissionFiles()
{
    std::vector<std::string> out;
    if (!Active())
        return out;
    std::set<std::string> seen;
    for (const std::string& prefix : BankPrefixes())
    {
        if (!seen.insert(Lower(prefix)).second)
            continue;
        QFBank* bank = FindBank(prefix);
        if (!bank)
            continue;
        for (const std::string& name : BankFiles(*bank, IsMissionSqm))
            out.push_back(prefix + name);
    }
    return out;
}

const ParamEntry* ConfigRoot()
{
    return Active() && ConfigLoaded() ? &Arma1Pars() : nullptr;
}

const ParamEntry* FindConfigClass(const char* root, const char* name)
{
    if (!Active() || !ConfigLoaded() || !root || !name || !*name)
        return nullptr;
    const ParamEntry* cls = Arma1Pars().FindEntry(root);
    return cls ? cls->FindEntry(name) : nullptr;
}

namespace
{
const ParamEntry* CwaVehicle(const char* name)
{
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    const ParamEntry* e = vehicles && name && *name ? vehicles->FindEntryNoInheritance(name) : nullptr;
    return e && e->IsClass() ? e : nullptr;
}

bool UsableCwaBase(const char* name, const std::string& sim, int side, bool needScope)
{
    const ParamEntry* c = CwaVehicle(name);
    if (!c)
        return false;
    if (needScope)
    {
        const ParamEntry* scope = c->FindEntry("scope");
        if (!scope || (int)*scope < 1)
            return false;
    }
    if (SimKind(StringValue(*c, "simulation")) != SimKind(sim))
        return false;
    const bool sided = sim == "soldier" || sim == "car" || sim == "tank" || sim == "helicopter" ||
                       sim == "airplane" || sim == "ship" || sim == "motorcycle";
    if (sided && side >= 0)
    {
        const ParamEntry* s = c->FindEntry("side");
        if (s && (int)*s != side)
            return false;
    }
    return true;
}

// A concrete CWA class derived from abstract `base` (scope >= 2, else >= 1) with the same
// simulation: the one that adds the fewest entries of its own, i.e. the plainest one, so
// that as little as possible of its own character (ladders, animations, destruction)
// rides along under the Arma 1 model. Cached per base; "" when there is none.
RString ConcreteCwaDescendant(const char* base)
{
    static std::map<std::string, RString> cache;
    const std::string key = Lower(base);
    if (const auto it = cache.find(key); it != cache.end())
        return it->second;
    RString found;
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    const ParamEntry* baseEntry = CwaVehicle(base);
    const ParamClass* b = baseEntry ? baseEntry->GetClassInterface() : nullptr;
    if (vehicles && b)
    {
        const std::string sim = Lower(StringValue(*baseEntry, "simulation"));
        int fewest = 0;
        for (int want = 2; want >= 1 && found.GetLength() == 0; want--)
        {
            for (int i = 0; i < vehicles->GetEntryCount(); i++)
            {
                const ParamEntry& e = vehicles->GetEntry(i);
                if (!e.IsClass())
                    continue;
                const ParamClass* c = e.GetClassInterface();
                if (!c || c == b || !c->IsDerivedFrom(*b))
                    continue;
                const ParamEntry* scope = e.FindEntry("scope");
                if (!scope || (int)*scope < want || Lower(StringValue(e, "simulation")) != sim)
                    continue;
                if (_strnicmp((const char*)e.GetName(), "A1x_", 4) == 0)
                    continue;
                if (found.GetLength() == 0 || e.GetEntryCount() < fewest)
                {
                    found = RString((const char*)e.GetName());
                    fewest = e.GetEntryCount();
                }
            }
        }
    }
    cache[key] = found;
    return found;
}
} // namespace

bool RapBytesToText(const std::vector<uint8_t>& bytes, std::string& text)
{
    try
    {
        text = RapToText(bytes).Convert();
        return true;
    }
    catch (const std::exception& e)
    {
        LOG_WARN(Mission, "{}: binarised config not readable: {}", Label(), e.what());
        return false;
    }
}

bool Arma1RapFileToText(const char* fileName, std::string& text)
{
    if (!fileName || !*fileName)
        return false;
    // Arma 3 missions (Eden or Arma 2 layout, binarised or not) have their own reader.
    if (Arma3MissionFileToText(fileName, text))
        return true;
    if (!QIFStreamB::FileExist(fileName))
        return false;
    QIFStreamB in;
    in.AutoOpen(fileName);
    const int size = in.rest();
    if (in.fail() || size < 16)
        return false;
    // Arma 1 layout: "\0raP" followed by a zero word (OFP's carries version 2..4).
    // Only the header is read for every other file (this sits on the text parse path).
    uint8_t head[8] = {};
    in.read(head, sizeof(head));
    if (std::memcmp(head, "\0raP", 4) != 0 || head[4] || head[5] || head[6] || head[7])
        return false;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    std::memcpy(bytes.data(), head, sizeof(head));
    in.read(bytes.data() + sizeof(head), size - static_cast<int>(sizeof(head)));
    try
    {
        text = RapToText(bytes).Convert();
    }
    catch (const std::exception& e)
    {
        LOG_WARN(Mission, "{}: binarised {} not readable: {}", Label(), fileName, e.what());
        return false;
    }
    return true;
}

RString FallbackCwaClass(const RString& a1Name)
{
    if (!Active() || !ConfigLoaded())
        return RString();
    const ParamEntry* a1 = FindConfigClass("CfgVehicles", a1Name);
    if (!a1 || !a1->IsClass())
        return RString();
    const std::string sim = SimKind(StringValue(*a1, "simulation"));
    int side = -1;
    if (const ParamEntry* s = a1->FindEntry("side"); s && !s->IsClass() && !s->IsArray())
        side = (int)*s;
    // 1. the nearest Arma 1 ancestor that CWA defines as a usable class of the same kind
    //    (Civilian13 -> Civilian, hilux1_civil_3_open -> ... -> Car)
    for (int pass = 0; pass < 2; pass++)
    {
        const ParamClass* c = a1->GetClassInterface();
        for (int guard = 0; c && guard < 40; guard++)
        {
            const char* base = c->GetBaseName();
            if (!base || !*base)
                break;
            if (UsableCwaBase(base, sim, pass == 0 ? side : -1, true))
                return RString(base);
            const ParamEntry* next = FindConfigClass("CfgVehicles", base);
            c = next ? next->GetClassInterface() : nullptr;
        }
    }
    // Arma 1 static weapons are simulation "tank", so the defaults below made the AGS-30 a
    // T-72 and the searchlight an M1A1, both with an engine and a main gun (131-mission run,
    // 79badd0). They stand on CWA's static machine gun of their side instead.
    if (Generation() == 1 && IsKindOf(a1, "StaticWeapon"))
    {
        const char* staticGun = side == 0 && CwaVehicle("M2StaticMGE") ? "M2StaticMGE" : "M2StaticMG";
        if (CwaVehicle(staticGun))
            return RString(staticGun);
    }
    // 2. a CWA class by simulation and side
    struct Default
    {
        const char* sim;
        const char* bySide[4]; // east, west, resistance, civilian
    };
    static const Default defaults[] = {
        {"soldier", {"SoldierEB", "SoldierWB", "SoldierGB", "Civilian"}},
        {"car", {"UAZ", "Jeep", "GJeep", "Skoda"}},
        {"tank", {"T72", "M1Abrams", "T72", "T72"}},
        {"helicopter", {"Mi17", "UH60", "UH60", "UH60"}},
        {"airplane", {"Su25", "A10", "A10", "Cessna"}},
        {"ship", {"BoatE", "BoatW", "BoatW", "BoatW"}},
        // motorbikes on CWA's Jawa, not its bicycle: on the Kolo (tuned for 20 km/h) the M1030's
        // own maxSpeed 120 meant six times the push, and it reared up at full throttle
        {"motorcycle", {"Jawa", "Jawa", "Jawa", "Jawa"}},
        {"parachute", {"ParachuteEast", "ParachuteWest", "ParachuteG", "ParachuteC"}},
    };
    const int s = side >= 0 && side <= 3 ? side : 3;
    for (const Default& d : defaults)
        if (sim == d.sim && CwaVehicle(d.bySide[s]))
            return RString(d.bySide[s]);
    // 3. the nearest CWA ancestor at all (houses, things, fires, flags ...). An abstract
    //    one (Strategic, ReammoBox, Fence: scope 0) is never instantiated by CWA itself and
    //    lacks entries concrete classes carry -- creating it crashed Building's constructor
    //    and tripped "Size: not an array" -- so it stands for its first concrete descendant.
    const ParamClass* c = a1->GetClassInterface();
    for (int guard = 0; c && guard < 40; guard++)
    {
        const char* base = c->GetBaseName();
        if (!base || !*base)
            break;
        if (const ParamEntry* cwa = CwaVehicle(base))
        {
            const ParamEntry* scope = cwa->FindEntry("scope");
            if (scope && (int)*scope >= 1)
                return RString(base);
            if (const RString concrete = ConcreteCwaDescendant(base); concrete.GetLength() > 0)
                return concrete;
        }
        const ParamEntry* next = FindConfigClass("CfgVehicles", base);
        c = next ? next->GetClassInterface() : nullptr;
    }
    return RString();
}

RString Arma1ArmedCarCarrier(const RString& a1Name, const RString& cwaClass)
{
    if (!Active() || Generation() != 1 || !ConfigLoaded())
        return cwaClass;
    static const bool enabled = [] {
        const char* e = std::getenv("OP_A1_ARMED_CARS");
        return !(e && *e == '0');
    }();
    // With its own weapons rebuilt (Arma1VehicleWeapons), every armed Arma 1 car needs CWA's
    // only car with a gunner, JeepMG -- the gun truck and the BRDM-2 too; seats and speed
    // are its own (OP_A1_VEHICLE_VALUES). Without, only CWA's unarmed light cars are swapped.
    const bool ownWeapons = Arma1VehicleWeapons();
    static const char* const lightCars[] = {"HMMWV", "Jeep", "UAZ", "UAZG", "GJeep",
                                            "Skoda", "SkodaBlue", "SkodaRed", "SkodaGreen"};
    static const char* const otherCars[] = {"BRDM", "Truck5t", "Truck5tOpen", "Ural", "TruckV3SG"};
    bool light = false;
    for (const char* car : lightCars)
        light = light || _stricmp(cwaClass.Data(), car) == 0;
    for (const char* car : otherCars)
        light = light || (ownWeapons && _stricmp(cwaClass.Data(), car) == 0);
    if (!enabled || !light || !CwaVehicle("JeepMG"))
        return cwaClass;
    const ParamEntry* a1 = FindConfigClass("CfgVehicles", a1Name);
    if (!a1 || !a1->IsClass() || Lower(StringValue(*a1, "simulation")) != "car" ||
        (!ownWeapons && IsKindOf(a1, "Truck")))
        return cwaClass;
    std::string weapon;
    const std::string ammo = Arma1MainGunAmmo(*a1, weapon);
    if (weapon.empty())
        return cwaClass;
    static std::set<std::string> reported;
    const bool first = reported.insert(Lower(a1Name.Data())).second;
    if (ammo != "shotbullet" && !ownWeapons)
    {
        // A grenade launcher (MK19, AGS-30) or a missile (TOW) has no CWA car to carry it;
        // swapping it for the M2 would be a different vehicle. Left for the owner to decide.
        if (first)
            LOG_INFO(Mission, "{}: '{}' mounts '{}' ({}); no CWA car carries that, it stays on the unarmed CWA '{}'",
                     Label(), a1Name.Data(), weapon, ammo.empty() ? "ammunition not resolved" : ammo.c_str(),
                     cwaClass.Data());
        return cwaClass;
    }
    if (first)
        LOG_INFO(Mission, "{}: '{}' mounts '{}' ({}): carried by CWA 'JeepMG' instead of the unarmed '{}'", Label(),
                 a1Name.Data(), weapon, ammo.empty() ? "ammunition not resolved" : ammo.c_str(), cwaClass.Data());
    return RString("JeepMG");
}

bool Arma1VehicleWeapons()
{
    static const bool on = [] {
        const char* e = std::getenv(Generation() == 3   ? "OP_A3_VEHICLE_WEAPONS"
                                    : Generation() == 2 ? "OP_A2_VEHICLE_WEAPONS"
                                                        : "OP_A1_VEHICLE_WEAPONS");
        return !(e && *e == '0');
    }();
    return on && Generation() >= 1 && Generation() <= 3;
}

bool Arma1CrewActions()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A1_CREW_ACTIONS");
        return !(e && *e == '0');
    }();
    return on && Generation() == 1;
}

void PrepareEditorClasses()
{
    static bool done = false;
    if (done || !Active() || (Generation() != 1 && Generation() != 2))
        return;
    done = true;
    LoadConfig();
    if (!ConfigLoaded())
        return;
    const ParamEntry* vehicles = Arma1Pars().FindEntryNoInheritance("CfgVehicles");
    if (!vehicles)
        return;
    int listed = 0, generated = 0;
    static const bool dump = [] {
        const char* e = std::getenv("OP_A1_EDITOR_DUMP");
        return e && *e == '1';
    }();
    for (int i = 0; i < vehicles->GetEntryCount(); i++)
    {
        const ParamEntry& cls = vehicles->GetEntry(i);
        if (!cls.IsClass())
            continue;
        const ParamEntry* scope = cls.FindEntry("scope");
        if (!scope || scope->IsClass() || scope->IsArray() || (int)*scope != 2)
            continue;
        listed++;
        const RString resolved = ResolveVehicleClass(RString((const char*)cls.GetName()));
        if (_strnicmp(resolved.Data(), "A1x_", 4) == 0)
            generated++;
        // OP_A1_EDITOR_DUMP=1: the editor's list, heading > name (class), for checking it
        if (dump)
            if (const ParamEntry* cwa = Pars.FindEntry("CfgVehicles"); cwa && cwa->FindEntry(resolved))
            {
                const ParamEntry& entry = *cwa->FindEntry(resolved);
                const ParamEntry* scopeOut = entry.FindEntry("scope");
                LOG_INFO(Mission, "Editor list: {} > {} ({}{}){}", StringValue(entry, "vehicleClass"),
                         StringValue(entry, "displayName"), (const char*)cls.GetName(),
                         _strnicmp(resolved.Data(), "A1x_", 4) == 0 ? "" : std::string(" -> ") + resolved.Data(),
                         scopeOut && !scopeOut->IsClass() && (int)*scopeOut == 2 ? "" : " [not listed]");
            }
    }
    LOG_INFO(Mission, "{}: editor -- {} classes listed by the game itself, {} generated with their own model", Label(),
             listed, generated);
}

int Arma1CrewActionFallback(int action)
{
    const auto& fallbacks = CrewActionFallbacks();
    const auto it = fallbacks.find(action);
    return it == fallbacks.end() ? -1 : it->second;
}

// Arma 1 soldiers carry their own weapons with the Arma 1 models unless OP_A1_WEAPONS=0.
bool Arma1OwnWeapons()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A1_WEAPONS");
        return !(e && *e == '0');
    }();
    return on;
}

namespace
{
bool A2Derives(const ParamEntry* cls, const char* base)
{
    const ParamEntry* b = FindConfigClass("CfgWeapons", base);
    const ParamClass* c = cls ? cls->GetClassInterface() : nullptr;
    const ParamClass* bc = b ? b->GetClassInterface() : nullptr;
    return c && bc && (c == bc || c->IsDerivedFrom(*bc));
}

// The CWA weapon for an Arma 2 weapon class, by ancestry and ammunition.
std::string A2Calibre(const ParamEntry* weapon)
{
    // first magazine -> its ammo name ("B_545x39_Ball", "R_PG7V_AT", ...)
    const ParamEntry* mags = weapon ? weapon->FindEntry("magazines") : nullptr;
    if (!mags || !mags->IsArray() || mags->GetSize() == 0)
        return {};
    const ParamEntry* mag = FindConfigClass("CfgMagazines", (const char*)(RStringB)(*mags)[0]);
    return Lower(mag ? StringValue(*mag, "ammo") + " " + std::string((const char*)(RStringB)(*mags)[0])
                     : std::string((const char*)(RStringB)(*mags)[0]));
}

// Arma 3 weapon names and calibres: 6.5 mm caseless (MX, Katiba), 5.8 mm (CAR-95, Type
// 115), 5.56 (TRG, Mk20, SPAR), 7.62 (Mk18, SPAR-17, Zafir), 9.3 mm (Navid, Cyrus),
// .338 (Mk-1 EMR, SPMG), 12.7 / .408 (Lynx, M320), 9 mm (P07, Rook, Sting), .45 (ACP-C2,
// Vermin), 5.7 (ADR-97); launchers by name (Titan, NLAW, RPG-42/7, MAAWS, Vorona).
const char* CwaWeaponForArma3(const std::string& lowerName, const ParamEntry* weapon, const std::string& calibre)
{
    const auto has = [&](const char* w) { return calibre.find(w) != std::string::npos || lowerName.find(w) != std::string::npos; };
    if (has("binocular") || has("rangefinder") || has("laserdesignator"))
        return "Binocular";
    if (has("nvgoggles") || has("_nvg"))
        return "NVGoggles";
    // a launcher, or a launcher's rocket (Titan_AA, NLAW_F, RPG32_F, MRAWS_HEAT_F ...)
    const bool rocket = !weapon && (has("titan") || has("nlaw") || has("rpg") || has("mraws") || has("maaws") ||
                                    has("vorona") || has("pg7"));
    if (rocket || lowerName.rfind("launch_", 0) == 0 || A2Derives(weapon, "LauncherCore"))
    {
        // CWA's AA launchers are AALauncher (Stinger) and 9K32Launcher (Strela).
        if ((has("titan") && !has("short") && !has("_at")) || has("_aa"))
            return has("o_") ? "9K32Launcher" : "AALauncher";
        if (has("rpg") || has("vorona") || has("pg7"))
            return "RPGLauncher";
        if (has("nlaw") || has("m72") || has("law"))
            return "LAWLauncher";
        return "CarlGustavLauncher";
    }
    if (lowerName.rfind("hgun_", 0) == 0 || A2Derives(weapon, "PistolCore"))
    {
        if (has("pdw") || has("sting") || has("vermin") || has("smg") || has("adr"))
            return "HK";
        return has("45acp") || has("acpc2") || has("pistol_heavy") ? "Revolver" : "Beretta";
    }
    if (lowerName.rfind("smg_", 0) == 0 || has("9x21") || has("45acp") || has("570x28") || has("57x28"))
        return "HK";
    const bool mgun = lowerName.rfind("lmg_", 0) == 0 || lowerName.rfind("mmg_", 0) == 0 || has("_sw_") ||
                      has("_sw_f") || has("zafir") || has("mk200") || has("200rnd") || has("150rnd") || has("100rnd") ||
                      has("130rnd") || has("belt");
    const bool sniper = lowerName.rfind("srifle_", 0) == 0 || has("dmr") || has("ebr") || has("lrr") || has("gm6") ||
                        has("m320") || has("cyrus") || has("asp") || has("rahim") || has("mar10") || has("lynx");
    const bool gl = has("_gl_") || has("_gl") || has("ugl");
    if (mgun)
        return has("762x54") || has("93x64") ? "PK" : "M60";
    // 7.62x54 outside a machine gun is a marksman round (the Rahim's 10Rnd_762x54_Mag found no carrier)
    if (sniper || has("127x") || has("408") || has("338") || has("93x64") || has("762x54"))
        return has("762x54") || has("127x108") || has("93x64") ? "SVDDragunov" : "M21";
    if (has("762x39") || has("akm"))
        return "AK47";
    if (has("545x39") || has("ak12") || has("aks"))
        return gl ? "AK74GrenadeLauncher" : "AK74";
    // Arma 3 writes the 5.8 mm round "580x42" (30Rnd_580x42_Mag_F), never "58x42". The Katiba fires
    // 6.5 mm like the MX and rides on M16 with it: its magazine does (on AK74 the muzzle's modes
    // outnumbered the M16 magazine's and it stayed empty, tests_wpnfunc_c2880d1).
    if (has("58x42") || has("580x42") || has("car95") || has("type115"))
        return gl ? "AK74GrenadeLauncher" : "AK74";
    // 7.62x51 before the "spar" of the 5.56 SPARs: the SPAR-17 takes the M21's magazines
    if (has("762x51") || has("mk18") || has("spar_03"))
        return "M21";
    if (has("65x39") || has("556x45") || has("mx") || has("trg") || has("mk20") || has("spar") || has("sdar"))
        return gl ? "M16GrenadeLauncher" : "M16";
    if (A2Derives(weapon, "RifleCore"))
        return gl ? "M16GrenadeLauncher" : "M16";
    return nullptr;
}

const char* CwaWeaponFor(const std::string& lowerName, const ParamEntry* weapon, const std::string& calibre)
{
    if (Generation() == 3)
        return CwaWeaponForArma3(lowerName, weapon, calibre);
    const auto has = [&](const char* w) { return calibre.find(w) != std::string::npos || lowerName.find(w) != std::string::npos; };
    if (A2Derives(weapon, "Binocular") || lowerName.find("binocular") != std::string::npos ||
        lowerName.find("laserdesignator") != std::string::npos)
        return "Binocular";
    if (A2Derives(weapon, "NVGoggles") || lowerName.find("nvgoggles") != std::string::npos)
        return "NVGoggles";
    const bool launcher = A2Derives(weapon, "LauncherCore") || A2Derives(weapon, "Launcher");
    if (launcher)
    {
        if (has("pg7") || has("rpg") || has("og7"))
            return "RPGLauncher";
        // CWA's AA launchers: AALauncher (Stinger) and 9K32Launcher (Strela).
        if (has("stinger") || has("igla") || has("strela"))
            return has("stinger") ? "AALauncher" : "9K32Launcher";
        // The M136 is the AT4.
        if (has("m136"))
            return "AT4Launcher";
        if (has("m72") || has("law"))
            return "LAWLauncher";
        if (has("at13") || has("metis") || has("javelin") || has("dragon") || has("at5") || has("konkurs"))
            return "AT4Launcher";
        return "CarlGustavLauncher";
    }
    const bool pistol = A2Derives(weapon, "PistolCore") || A2Derives(weapon, "Pistol");
    if (pistol)
        return has("9x18") || has("makarov") ? "Tokarev" : has("9x19") ? "Beretta" : "Revolver";
    const bool mgun = A2Derives(weapon, "MGunCore") || A2Derives(weapon, "MGun") || has("m249") || has("m240") ||
                      has("mk_48") || has("pk") || has("rpk") || has("100rnd") || has("200rnd");
    const bool sniper = has("m24") || has("m40") || has("dmr") || has("svd") || has("ksvk") || has("m107") ||
                        has("as50") || has("vss") || has("sniper") || has("ksvk");
    if (has("127x") || has("762x54") || has("762x51"))
    {
        if (mgun && !sniper)
            return has("762x54") ? "PK" : "M60";
        return has("762x54") || has("127x108") ? "SVDDragunov" : "M21";
    }
    const bool gl = lowerName.find("gl") != std::string::npos || lowerName.find("gp25") != std::string::npos ||
                    lowerName.find("m203") != std::string::npos;
    if (has("545x39"))
        return mgun ? "PK" : gl ? "AK74GrenadeLauncher" : (has("aks") ? "AK74SU" : "AK74");
    if (has("762x39"))
        return mgun ? "PK" : "AK47";
    if (has("556x45"))
        return mgun ? "M60" : gl ? "M16GrenadeLauncher" : "M16";
    if (has("9x19") || has("mp5") || has("bizon") || has("9x18"))
        return "HK";
    if (has("9x39") || has("vss"))
        return "SVDDragunov";
    // shotguns (Saiga 12K, M1014): CWA has none; the hunting rifle stands in, for the
    // gun and for its slug and pellet magazines alike
    if (has("saiga") || has("beneli") || has("m1014") || has("_slug") || has("pellets"))
        return "HuntingRifle";
    if (has("22_lr") || has("hmr") || has("huntingrifle"))
        return "HuntingRifle";
    if (A2Derives(weapon, "RifleCore") || A2Derives(weapon, "Rifle"))
        return "M16";
    return nullptr;
}
} // namespace

namespace
{
// Arma 3: every magazine an Arma 3 weapon takes -- its magazines[] and, through magazineWell[], the
// magazines of each CfgMagazineWells class it names (the Kozlice lists none of its own).
std::vector<std::string> Arma3WeaponMagazineNames(const ParamEntry& weapon)
{
    std::vector<std::string> out;
    if (const ParamEntry* mags = weapon.FindEntry("magazines"); mags && mags->IsArray())
        for (int i = 0; i < mags->GetSize(); i++)
            if (const std::string m = (const char*)(RStringB)(*mags)[i]; !m.empty() && Lower(m) != "this")
                out.push_back(m);
    const ParamEntry* wellNames = weapon.FindEntry("magazineWell");
    const ParamEntry* wells = Arma1Pars().FindEntry("CfgMagazineWells");
    if (!wellNames || !wellNames->IsArray() || !wells)
        return out;
    for (int i = 0; i < wellNames->GetSize(); i++)
    {
        const ParamEntry* well = wells->FindEntry((const char*)(RStringB)(*wellNames)[i]);
        if (!well || !well->IsClass())
            continue;
        for (int k = 0; k < well->GetEntryCount(); k++)
        {
            const ParamEntry& list = well->GetEntry(k);
            if (!list.IsArray())
                continue;
            for (int j = 0; j < list.GetSize(); j++)
                if (const std::string m = (const char*)(RStringB)list[j]; !m.empty())
                    out.push_back(m);
        }
    }
    return out;
}

// Arma 3: the first hand weapon (rifle, pistol, launcher) that takes a magazine, for a magazine whose
// name tells no calibre this table knows (2Rnd_12Gauge_Pellets, 6Rnd_GreenSignal_F). Empty when none.
std::string Arma3WeaponTakingMagazine(const std::string& lowerMagazine)
{
    static std::map<std::string, std::string> index;
    static bool built = false;
    if (!built && ConfigLoaded())
    {
        built = true;
        if (const ParamEntry* weapons = Arma1Pars().FindEntry("CfgWeapons"))
            for (int i = 0; i < weapons->GetEntryCount(); i++)
            {
                const ParamEntry& w = weapons->GetEntry(i);
                if (!w.IsClass())
                    continue;
                const ParamEntry* type = w.FindEntry("type");
                const ParamEntry* scope = w.FindEntry("scope");
                const int t = type && !type->IsClass() && !type->IsArray() ? (int)*type : 0;
                if ((t != 1 && t != 2 && t != 4) || !scope || scope->IsClass() || scope->IsArray() || (int)*scope < 1)
                    continue;
                for (const std::string& m : Arma3WeaponMagazineNames(w))
                    index.try_emplace(Lower(m), std::string(w.GetName().Data()));
            }
    }
    const auto found = index.find(lowerMagazine);
    return found != index.end() ? found->second : std::string();
}
} // namespace

std::vector<std::string> Arma3ModelSelections(const char* model)
{
    // model path (lower case, no leading backslash, no ".p3d") -> every hiddenSelections[] name any
    // Arma 3 weapon class on that model declares, in first-seen order
    static std::map<std::string, std::vector<std::string>> index;
    static bool built = false;
    const auto key = [](std::string m) {
        m = Lower(m);
        for (char& c : m)
            if (c == '/')
                c = '\\';
        while (!m.empty() && m[0] == '\\')
            m.erase(0, 1);
        if (m.size() > 4 && m.compare(m.size() - 4, 4, ".p3d") == 0)
            m.resize(m.size() - 4);
        return m;
    };
    if (!built && Generation() == 3 && ConfigLoaded())
    {
        built = true;
        if (const ParamEntry* weapons = Arma1Pars().FindEntry("CfgWeapons"))
            for (int i = 0; i < weapons->GetEntryCount(); i++)
            {
                const ParamEntry& w = weapons->GetEntry(i);
                const ParamEntry* sels = w.IsClass() ? w.FindEntry("hiddenSelections") : nullptr;
                if (!sels || !sels->IsArray() || sels->GetSize() == 0)
                    continue;
                std::vector<std::string>& list = index[key(StringValue(w, "model"))];
                for (int k = 0; k < sels->GetSize(); k++)
                {
                    const std::string name = Lower((const char*)(RStringB)(*sels)[k]);
                    if (!name.empty() && std::find(list.begin(), list.end(), name) == list.end())
                        list.push_back(name);
                }
            }
    }
    const auto found = model ? index.find(key(model)) : index.end();
    return found != index.end() ? found->second : std::vector<std::string>();
}

bool Arma3VehicleArmed(const RString& className)
{
    if (Generation() != 3)
        return false;
    const ParamEntry* cls = FindConfigClass("CfgVehicles", className.Data());
    return cls && cls->IsClass() && Arma2VehicleArmed(*cls);
}

bool Arma3OwnMagazines()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_MAGAZINES");
        return !(e && *e == '0');
    }();
    return on && Generation() == 3;
}

RString Arma2WeaponFallback(const RString& name)
{
    if (Generation() < 1 || !ConfigLoaded() || name.GetLength() == 0)
        return RString();
    const std::string lower = Lower(name.Data());
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    if (!cwaWeapons)
        return RString();
    // A weapon
    if (const ParamEntry* weapon = FindConfigClass("CfgWeapons", name); weapon && weapon->IsClass())
    {
        const char* cwa = CwaWeaponFor(lower, weapon, A2Calibre(weapon));
        return cwa && cwaWeapons->FindEntry(cwa) ? RString(cwa) : RString();
    }
    // A magazine: grenades, explosives by name; else the CWA weapon of its calibre,
    // whose own first magazine stands for it.
    const ParamEntry* mag = FindConfigClass("CfgMagazines", name);
    if (!mag || !mag->IsClass())
        return RString();
    const std::string ammo = Lower(StringValue(*mag, "ammo"));
    const auto any = [&](std::initializer_list<const char*> words)
    {
        for (const char* w : words)
            if (lower.find(w) != std::string::npos || ammo.find(w) != std::string::npos)
                return true;
        return false;
    };
    const char* direct = nullptr;
    if (any({"smokeshellred"}))
        direct = "SmokeShellRed";
    else if (any({"smokeshellgreen"}))
        direct = "SmokeShellGreen";
    else if (any({"smokeshell", "smoke"}))
        direct = "SmokeShell";
    else if (any({"handgrenade", "grenadehand"}))
        direct = "HandGrenade";
    else if (any({"pipebomb", "satchel", "democharge", "claymore"}))
        direct = "PipeBomb";
    else if (any({"minigrenade"}))
        direct = "HandGrenade";
    else if (any({"timebomb"}))
        direct = "TimeBomb";
    else if (any({"minee", "mine_e", "tm46"}))
        direct = "MineE";
    else if (any({"mine"}))
        direct = "Mine";
    else if (any({"m203", "gp25", "40mm", "g_40"}))
        direct = "GrenadeLauncher";
    if (direct)
        return cwaWeapons->FindEntry(direct) ? RString(direct) : RString();
    // launcher rounds: the CWA launcher of the kind, whose own magazine stands for them
    // (PG7VL and OG7 found no counterpart at all; a magazine has no ancestry to test)
    const char* weapon = nullptr;
    if (any({"pg7", "og7", "rpg"}))
        weapon = "RPGLauncher";
    else if (any({"smaw", "maaws", "carlgustav"}))
        weapon = "CarlGustavLauncher";
    else if (any({"m136", "m72", "law"}))
        weapon = "LAWLauncher";
    else if (any({"stinger"}))
        weapon = "AALauncher";
    else if (any({"strela", "igla"}))
        weapon = "9K32Launcher";
    else if (any({"at13", "metis", "javelin", "dragon", "at5", "konkurs"}))
        weapon = "AT4Launcher";
    if (!weapon)
        weapon = CwaWeaponFor(lower, nullptr, ammo + " " + lower);
    // Arma 3: a round the table does not know rides on the carrier of a weapon that takes it
    // (the Kozlice's pellets on its rifle, the flare pistol's flares on the Beretta), and on the
    // rifle of a grenade-launcher carrier, whose own muzzles hold the magazines
    if (!weapon && Arma3OwnMagazines())
        if (const std::string w3 = Arma3WeaponTakingMagazine(lower); !w3.empty())
            if (const ParamEntry* armed = FindConfigClass("CfgWeapons", w3.c_str()); armed && armed->IsClass())
            {
                weapon = CwaWeaponFor(Lower(w3), armed, A2Calibre(armed));
                if (weapon && _stricmp(weapon, "M16GrenadeLauncher") == 0)
                    weapon = "M16";
                else if (weapon && _stricmp(weapon, "AK74GrenadeLauncher") == 0)
                    weapon = "AK74";
            }
    if (!weapon)
        return RString();
    const ParamEntry* w = cwaWeapons->FindEntry(weapon);
    if (!w)
        return RString();
    // OFP's magazines[]={"this"} means the weapon is its own magazine (PK, M21, the
    // launchers): "this" names no class, and every RPK, DMR, Bizon and RPG round looked
    // up that way found no CWA magazine (run 17: 75Rnd_545x39_RPK, 20Rnd_762x51_DMR, ...).
    if (const ParamEntry* mags = w->FindEntry("magazines"); mags && mags->IsArray() && mags->GetSize() > 0)
    {
        const RString first = (RStringB)(*mags)[0];
        if (stricmp(first.Data(), "this") != 0)
            return first;
    }
    return RString(weapon);
}

bool Arma2IsHandWeapon(const RString& name)
{
    if (Generation() != 2 || !ConfigLoaded() || name.GetLength() == 0)
        return false;
    const ParamEntry* weapon = FindConfigClass("CfgWeapons", name);
    if (!weapon || !weapon->IsClass())
        return false;
    return A2Derives(weapon, "RifleCore") || A2Derives(weapon, "Rifle") || A2Derives(weapon, "PistolCore") ||
           A2Derives(weapon, "Pistol") || A2Derives(weapon, "LauncherCore") || A2Derives(weapon, "Launcher");
}

// An Arma 2 config expression of numbers, + - * / and brackets ("0.05*.5*(  (3/7))"), the
// only kind its CfgRecoils use; no engine evaluator is needed for that.
static float ConfigArithmetic(const char* text)
{
    const char* p = text;
    const auto skip = [&] { while (*p == ' ' || *p == '\t') p++; };
    std::function<double()> sum;
    const std::function<double()> atom = [&]() -> double {
        skip();
        if (*p == '(')
        {
            p++;
            const double v = sum();
            skip();
            if (*p == ')')
                p++;
            return v;
        }
        if (*p == '-')
        {
            p++;
            return -atom();
        }
        char* end = nullptr;
        const double v = std::strtod(p, &end);
        p = end && end > p ? end : p + (*p ? 1 : 0);
        return v;
    };
    const auto product = [&]() -> double {
        double v = atom();
        for (skip(); *p == '*' || *p == '/'; skip())
        {
            const char op = *p++;
            const double r = atom();
            v = op == '*' ? v * r : (r != 0 ? v / r : 0);
        }
        return v;
    };
    sum = [&]() -> double {
        double v = product();
        for (skip(); *p == '+' || *p == '-'; skip())
        {
            const char op = *p++;
            const double r = product();
            v = op == '+' ? v + r : v - r;
        }
        return v;
    };
    return static_cast<float>(sum());
}

// The CfgRecoils curve an Arma 2 weapon fires its single (autoFire false) or automatic modes
// with, copied into CWA's CfgRecoils as a2_<name> once (its expressions evaluated: Arma 2
// writes "0.05*.5*(  (3/7))"). Empty when the weapon names none Arma 2 defines.
static std::string Arma2RecoilCurve(const ParamEntry& weapon, bool automatic)
{
    std::string name;
    if (const ParamEntry* modes = weapon.FindEntry("modes"); modes && modes->IsArray())
        for (int i = 0; i < modes->GetSize() && name.empty(); i++)
        {
            const std::string m = (const char*)(RStringB)(*modes)[i];
            const ParamEntry* mode = Lower(m) == "this" ? &weapon : weapon.FindEntry(m.c_str());
            if (!mode || !mode->IsClass())
                continue;
            const ParamEntry* af = mode->FindEntry("autoFire");
            const ParamEntry* burst = mode->FindEntry("burst");
            const bool isAuto = (af && !af->IsClass() && !af->IsArray() && (int)*af) ||
                                (burst && !burst->IsClass() && !burst->IsArray() && (int)*burst > 1);
            if (isAuto == automatic)
                name = StringValue(*mode, "recoil");
        }
    if (name.empty() && !automatic)
        name = StringValue(weapon, "recoil");
    if (name.empty())
        return {};
    const ParamEntry* recoils = Arma1Pars().FindEntry("CfgRecoils");
    const ParamEntry* curve = recoils ? recoils->FindEntry(name.c_str()) : nullptr;
    if (!curve || !curve->IsArray() || curve->GetSize() < 3)
        return {};
    const std::string own = "a2_" + name;
    if (const ParamEntry* cwa = Pars.FindEntry("CfgRecoils"); cwa && cwa->FindEntryNoInheritance(own.c_str()))
        return own;
    std::string text = "class CfgRecoils\r\n{\r\n\t" + own + "[]={";
    for (int i = 0; i < curve->GetSize(); i++)
    {
        char v[32];
        std::snprintf(v, sizeof(v), "%s%g", i ? "," : "", ConfigArithmetic((const char*)(*curve)[i].GetValue()));
        text += v;
    }
    text += "};\r\n};\r\n";
    ImportIntoPars(text, own.c_str());
    if (const ParamEntry* cwa = Pars.FindEntry("CfgRecoils"); !cwa || !cwa->FindEntryNoInheritance(own.c_str()))
        return {};
    return own;
}

// Arma 3: the fire modes a player can choose on each muzzle of a weapon (showToPlayer), with their
// rate (reloadTime), spread (dispersion), burst and automatic fire, and the muzzle velocity the
// weapon sets (initSpeed: > 0 m/s, < 0 a factor on the magazine's), as classes OpA3Muzzle<index>
// that MuzzleType::Init reads. Empty when the weapon has none (OP_A3_FIREMODES=0).
static std::string Arma3FireModesText(const ParamEntry& weapon, std::string& summary)
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_FIREMODES");
        return !(e && *e == '0');
    }();
    summary.clear();
    if (!on || Generation() != 3)
        return {};
    const auto number = [](const ParamEntry& c, const char* key, float fallback) {
        const ParamEntry* e = c.FindEntry(key);
        if (!e || e->IsClass() || e->IsArray())
            return fallback;
        const float v = (float)*e;
        return std::isfinite(v) ? v : fallback;
    };
    const auto safeName = [](std::string n) {
        for (char& c : n)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                c = '_';
        return n.empty() || std::isdigit(static_cast<unsigned char>(n[0])) ? "m" + n : n;
    };
    std::vector<const ParamEntry*> muzzles;
    if (const ParamEntry* list = weapon.FindEntry("muzzles"); list && list->IsArray() && list->GetSize() > 0)
        for (int i = 0; i < list->GetSize(); i++)
        {
            const std::string m = (const char*)(RStringB)(*list)[i];
            const ParamEntry* c = Lower(m) == "this" ? &weapon : weapon.FindEntry(m.c_str());
            muzzles.push_back(c && c->IsClass() ? c : nullptr);
        }
    else
        muzzles.push_back(&weapon);
    std::string text;
    for (size_t i = 0; i < muzzles.size(); i++)
    {
        const ParamEntry* muzzle = muzzles[i];
        if (!muzzle)
            continue;
        const ParamEntry* modes = muzzle->FindEntry("modes");
        if (!modes || !modes->IsArray())
            continue;
        std::string names, classes, modeSummary;
        std::set<std::string> seen;
        for (int k = 0; k < modes->GetSize(); k++)
        {
            const std::string m = (const char*)(RStringB)(*modes)[k];
            const ParamEntry* mode = Lower(m) == "this" ? muzzle : muzzle->FindEntry(m.c_str());
            if (!mode || !mode->IsClass() || number(*mode, "showToPlayer", 1) == 0)
                continue;
            const std::string own = safeName(Lower(m) == "this" ? std::string("Single") : m);
            if (!seen.insert(Lower(own)).second)
                continue;
            const float reload = number(*mode, "reloadTime", 0.1f);
            const float dispersion = number(*mode, "dispersion", 0.002f);
            const int burst = std::max(1, static_cast<int>(number(*mode, "burst", 1)));
            const int autoFire = number(*mode, "autoFire", 0) != 0 ? 1 : 0;
            char line[256];
            std::snprintf(line, sizeof(line),
                          "\t\t\tclass %s\r\n\t\t\t{\r\n\t\t\t\treloadTime=%g;\r\n\t\t\t\tdispersion=%g;\r\n"
                          "\t\t\t\tburst=%d;\r\n\t\t\t\tautoFire=%d;\r\n",
                          own.c_str(), reload > 0.0f && reload < 60.0f ? reload : 0.1f,
                          dispersion >= 0.0f && dispersion < 1.0f ? dispersion : 0.002f, burst, autoFire);
            classes += line;
            if (const std::string d = StringValue(*mode, "displayName"); !d.empty())
            {
                classes += "\t\t\t\tdisplayName=";
                QuoteConfigString(classes, d.c_str());
                classes += ";\r\n";
            }
            classes += "\t\t\t};\r\n";
            names += std::string(names.empty() ? "" : ",") + "\"" + own + "\"";
            std::snprintf(line, sizeof(line), "%s%s %.0f/min%s", modeSummary.empty() ? "" : ", ", own.c_str(),
                          reload > 0.0f ? 60.0f / reload : 0.0f, burst > 1 ? (" x" + std::to_string(burst)).c_str() : "");
            modeSummary += line;
        }
        if (names.empty())
            continue;
        char head[96];
        std::snprintf(head, sizeof(head), "\t\tclass OpA3Muzzle%d\r\n\t\t{\r\n", static_cast<int>(i));
        text += head;
        // a launcher's initSpeed (30 on every Arma 3 launcher) is not its round's: the rocket
        // leaves at the magazine's (RPG-42 140 m/s; measured 05.12.: 30 m/s with it)
        const bool launcher = number(weapon, "type", 0) == 4;
        const float speed = launcher ? 0.0f : number(*muzzle, "initSpeed", 0);
        if (speed != 0.0f && std::fabs(speed) < 5000.0f)
        {
            char line[64];
            std::snprintf(line, sizeof(line), "\t\t\tinitSpeed=%g;\r\n", speed);
            text += line;
        }
        for (const char* key : {"aiDispersionCoefX", "aiDispersionCoefY"})
        {
            const float coef = number(*muzzle, key, 0.0f);
            if (coef > 0.0f && coef < 100.0f)
            {
                char line[64];
                std::snprintf(line, sizeof(line), "\t\t\t%s=%g;\r\n", key, coef);
                text += line;
            }
        }
        text += "\t\t\tmodes[]={" + names + "};\r\n" + classes + "\t\t};\r\n";
        char speedText[48];
        std::snprintf(speedText, sizeof(speedText), speed > 0 ? "%.0f m/s" : speed < 0 ? "x%.2f" : "mag", std::fabs(speed));
        summary += std::string(summary.empty() ? "" : "; ") + "muzzle " + std::to_string(i) + ": " + modeSummary +
                   " (" + speedText + ")";
    }
    return text;
}

RString Arma2WeaponModelClass(const RString& name, const RString& cwaWeapon)
{
    if (Generation() < 1 || !ConfigLoaded() || name.GetLength() == 0 || cwaWeapon.GetLength() == 0)
        return cwaWeapon;
    if (Generation() == 1 && !Arma1OwnWeapons())
        return cwaWeapon;
    static const bool off = [] {
        const char* e = std::getenv("OP_A2_WEAPON_MODELS");
        return e && *e == '0';
    }();
    if (off)
        return cwaWeapon;
    const ParamEntry* a2 = FindConfigClass("CfgWeapons", name);
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    const ParamEntry* cwa = cwaWeapons ? cwaWeapons->FindEntry(cwaWeapon) : nullptr;
    if (!a2 || !a2->IsClass() || !cwa)
        return cwaWeapon;
    // Only weapons carry a model of their own here; binoculars and goggles keep CWA's.
    if (A2Derives(a2, "Binocular") || A2Derives(a2, "NVGoggles"))
        return cwaWeapon;
    std::string model = StringValue(*a2, "model");
    if (model.empty() || model == "\\" || model == "-")
        return cwaWeapon;
    std::string shape = model;
    if (shape.size() < 4 || Lower(shape.substr(shape.size() - 4)) != ".p3d")
        shape += ".p3d";
    if (!QIFStreamB::FileExist(shape[0] == '\\' ? shape.c_str() + 1 : shape.c_str()))
        return cwaWeapon;

    const std::string generated = "A1x_" + std::string(name.Data());
    if (cwaWeapons->FindEntry(generated.c_str()))
        return RString(generated.c_str());
    std::string text = "class CfgWeapons\r\n{\r\n\tclass " + std::string(cwaWeapon.Data()) + ";\r\n\tclass " +
                       generated + ": " + std::string(cwaWeapon.Data()) + "\r\n\t{\r\n";
    text += "\t\tmodel=\"" + model + "\";\r\n";
    const std::string displayName = StringValue(*a2, "displayName");
    if (!displayName.empty())
        text += "\t\tdisplayName=\"" + displayName + "\";\r\n";
    // Arma 1: the gear and briefing show the Arma 1 weapon's own picture
    // ("\CA\weapons\data\equip\w_m4aim_ca.paa") instead of the CWA carrier's.
    if (Generation() == 1)
    {
        std::string picture = StringValue(*a2, "picture");
        if (picture.size() > 1 && picture[0] == '\\')
        {
            std::string file = picture.substr(1);
            if (file.size() < 4 || file[file.size() - 4] != '.')
                file += ".paa";
            if (QIFStreamB::FileExist(file.c_str()))
                text += "\t\tpicture=\"" + picture + "\";\r\n";
        }
    }
    if (const ParamEntry* scope = cwa->FindEntry("scope"); !scope || (int)*scope < 1)
        text += "\t\tscope=1;\r\n";
    // Arma 3: the weapon's own shot instead of the CWA carrier magazine's
    if (Generation() == 3)
    {
        const std::string shot = Arma3WeaponShotSound(*a2);
        if (!shot.empty())
            text += "\t\ta3SoundShot[]={\"" + shot + "\",1,1};\r\n";
        // its shot through a silencer (SilencedSound), played while it wears a muzzle device with
        // ItemInfo soundTypeIndex=1 (Man::A3WeaponSilenced); 374 Arma 3 weapons have one
        if (const std::string quiet = Arma3WeaponShotSound(*a2, 1); !quiet.empty() && quiet != shot)
            text += "\t\ta3SoundShotSilenced[]={\"" + quiet + "\",1,1};\r\n";
        // all layers of the shot (close, mid, distant, tails by the land around the gun), and its
        // own empty click and magazine change (OP_A3_WEAPON_SOUNDS=0: the CWA carrier's)
        static const bool a3Handling = [] {
            const char* e = std::getenv("OP_A3_WEAPON_SOUNDS");
            return !(e && *e == '0');
        }();
        if (!shot.empty())
            if (const std::string layers = Arma3WeaponShotLayers(*a2); !layers.empty())
                text += "\t\ta3ShotLayers[]={" + layers + "};\r\n";
        if (const std::string layers = Arma3WeaponShotLayers(*a2, 1); !layers.empty())
            text += "\t\ta3ShotLayersSilenced[]={" + layers + "};\r\n";
        if (a3Handling)
            for (const char* key : {"drySound", "reloadMagazineSound"})
                if (const std::string t = Arma3WeaponHandlingSound(*a2, key); !t.empty())
                    text += std::string("\t\t") + key + "[]={" + t + "};\r\n";
        // the sounds of its other muzzles (the 40 mm launcher of the MX 3GL, the Katiba GL's EGLM): CWA
        // muzzle classes belong to the carrier, so each takes its Arma 3 muzzle's shot, layers, empty
        // click and reload from OpA3Sound<index> (MuzzleType::Init, the muzzle's place in muzzles[])
        if (const ParamEntry* list = a2->FindEntry("muzzles"); list && list->IsArray())
            for (int i = 1; i < list->GetSize(); i++)
            {
                const std::string m = (const char*)(RStringB)(*list)[i];
                const ParamEntry* mc = a2->FindEntry(m.c_str());
                if (!mc || !mc->IsClass())
                    continue;
                std::string body;
                const std::string mshot = Arma3WeaponShotSound(*mc);
                if (!mshot.empty())
                {
                    body += "\t\t\ta3SoundShot[]={\"" + mshot + "\",1,1};\r\n";
                    if (const std::string layers = Arma3WeaponShotLayers(*mc); !layers.empty())
                        body += "\t\t\ta3ShotLayers[]={" + layers + "};\r\n";
                }
                if (a3Handling)
                    for (const char* key : {"drySound", "reloadMagazineSound"})
                        if (const std::string t = Arma3WeaponHandlingSound(*mc, key); !t.empty())
                            body += std::string("\t\t\t") + key + "[]={" + t + "};\r\n";
                if (!body.empty())
                    text += "\t\tclass OpA3Sound" + std::to_string(i) + "\r\n\t\t{\r\n" + body + "\t\t};\r\n";
            }
        // ... and what it wears on its slots: optic, pointer, muzzle device, bipod (LinkedItems)
        const std::string attachments = Arma3WeaponAttachments(*a2);
        if (!attachments.empty())
            text += "\t\ta3Attachments[]={" + attachments + "};\r\n";
        LOG_INFO(Mission, "{}: weapon '{}' fires with {}{}", Label(), name.Data(),
                 shot.empty() ? std::string("the CWA sound (no Arma 3 shot found)") : shot,
                 attachments.empty() ? std::string() : "; wears " + attachments);
        // ... and with its own fire modes, rate of fire, spread and muzzle velocity
        std::string modes;
        text += Arma3FireModesText(*a2, modes);
        if (!modes.empty())
            LOG_INFO(Mission, "{}: weapon '{}' modes {}", Label(), name.Data(), modes);
    }
    // Arma 2: its own shot (the first sample of its first fire mode, at Arma 2's volume and
    // pitch), its own empty click and magazine change, instead of the CWA carrier's
    // (OP_A2_WEAPON_SOUNDS=0 keeps CWA's). The shot plays for every mode of the muzzle.
    static const bool a2Sounds = [] {
        const char* e = std::getenv("OP_A2_WEAPON_SOUNDS");
        return !(e && *e == '0');
    }();
    if (Generation() == 2 && a2Sounds)
    {
        const std::string shot = Arma2WeaponShot(*a2);
        if (!shot.empty())
            text += "\t\ta3SoundShot[]={" + shot + "};\r\n";
        for (const char* key : {"drySound", "reloadMagazineSound"})
            if (const std::string t = Arma2SoundTriple(a2->FindEntry(key)); !t.empty())
                text += std::string("\t\t") + key + "[]={" + t + "};\r\n";
        LOG_INFO(Mission, "{}: weapon '{}' fires with {}", Label(), name.Data(),
                 shot.empty() ? std::string("the CWA sound (no Arma 2 shot installed)") : shot);
    }
    // Arma 2: its own recoil, the CfgRecoils curve of its single and of its automatic fire
    // mode at Arma 2's strength (owner, 2026-10-28: 1:1, not scaled to CWA's). OP_A2_RECOIL=0
    // keeps the CWA carrier magazine's.
    static const bool a2Recoil = [] {
        const char* e = std::getenv("OP_A2_RECOIL");
        return !(e && *e == '0');
    }();
    // Arma 3 (OP_A3_RECOIL=0 off): the recoil curves its fire modes name (recoil_single_mx ...),
    // which Arma 3 still defines in this form; its newer weapon-wide recoil classes (muzzleOuter,
    // kickBack) the engine has no model for
    static const bool a3Recoil = [] {
        const char* e = std::getenv("OP_A3_RECOIL");
        return !(e && *e == '0');
    }();
    if ((Generation() == 2 && a2Recoil) || (Generation() == 3 && a3Recoil))
    {
        const std::string single = Arma2RecoilCurve(*a2, false);
        const std::string automatic = Arma2RecoilCurve(*a2, true);
        if (!single.empty() || !automatic.empty())
        {
            text += "\t\ta2Recoil[]={\"" + single + "\",\"" + automatic + "\"};\r\n";
            LOG_INFO(Mission, "{}: weapon '{}' recoils with {} / {}", Label(), name.Data(),
                     single.empty() ? "-" : single.c_str(), automatic.empty() ? "-" : automatic.c_str());
        }
    }
    // OFP weapons often list magazines[]={this}: the magazine is the weapon class itself
    // (M60, RPGLauncher, LAWLauncher). Inherited, "this" would name the generated class,
    // which no soldier carries -- the weapon stayed empty (A1x_M240 with M60 belts: 0
    // rounds). The generated class names CWA's magazines explicitly.
    if (const ParamEntry* mags = cwa->FindEntry("magazines"); mags && mags->IsArray())
    {
        bool hasThis = false;
        std::string list;
        for (int i = 0; i < mags->GetSize(); i++)
        {
            std::string m = (const char*)(RStringB)(*mags)[i];
            if (Lower(m) == "this")
            {
                hasThis = true;
                m = cwaWeapon.Data();
            }
            list += std::string(i ? "," : "") + "\"" + m + "\"";
        }
        if (hasThis)
            text += "\t\tmagazines[]={" + list + "};\r\n";
    }
    // Arma 2's iron and holographic sights are part of the weapon model (modelOptics "-"):
    // the aiming view looks along the weapon from its model's "eye" point
    // (MuzzleType::_optics3D) and opens at Arma 2's field of view, 0.5 for a rifle. The
    // CWA weapon's 2D sight stays inherited as the fallback for a model without the point.
    // OP_A2_SIGHTS=0 keeps the CWA sight throughout.
    static const bool a2Sights = [] {
        const char* e = std::getenv("OP_A2_SIGHTS");
        return !(e && *e == '0');
    }();
    // Arma 1 rifles inherit modelOptics "-" from the base config (Dta\bin.pbo), which Bohemia's
    // ALDP packages do not ship: there the value reads empty and every rifle kept CWA's 2D sight
    // (the owner, pressing V in Arma 1). With no optics of its own, an Arma 1 weapon has Arma's
    // default, its iron sight; a model without an "eye" point still falls back to CWA's sight.
    const std::string ownOptics = StringValue(*a2, "modelOptics");
    if (a2Sights && (ownOptics == "-" || (ownOptics.empty() && Generation() == 1)))
    {
        text += "\t\toptics3D=1;\r\n";
        for (const char* key : {"opticsZoomMin", "opticsZoomMax", "opticsZoomInit", "distanceZoomMin", "distanceZoomMax"})
            if (const ParamEntry* e = a2->FindEntry(key); e && !e->IsClass() && !e->IsArray())
            {
                char line[96];
                std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, (float)*e);
                text += line;
            }
    }
    // A scoped Arma 2 weapon looks through its own 2D scope (modelOptics
    // "\ca\weapons\2Dscope_*") at its own zoom. The scope's black frame reaches far past
    // the screen; Object::Draw2D fits its inner edge (in focus run 10 the M107's
    // 2dscope_mildot_14 was a small box in the middle of the screen). OP_A2_SCOPES=0 keeps
    // the CWA weapon's sight.
    static const bool a2Scopes = [] {
        const char* e = std::getenv("OP_A2_SCOPES");
        return !(e && *e == '0');
    }();
    if (const std::string optics = StringValue(*a2, "modelOptics");
        a2Scopes && optics.size() > 1 && optics[0] == '\\')
    {
        std::string shape = optics;
        if (shape.size() < 4 || Lower(shape.substr(shape.size() - 4)) != ".p3d")
            shape += ".p3d";
        if (QIFStreamB::FileExist(shape.c_str() + 1))
        {
            text += "\t\tmodelOptics=\"" + optics + "\";\r\n";
            for (const char* key : {"opticsZoomMin", "opticsZoomMax"})
                if (const ParamEntry* e = a2->FindEntry(key); e && !e->IsClass() && !e->IsArray())
                {
                    char line[96];
                    std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, (float)*e);
                    text += line;
                }
        }
    }
    text += "\t};\r\n};\r\n";
    ImportIntoPars(text, generated.c_str());
    if (!(Pars >> "CfgWeapons").FindEntry(generated.c_str()))
        return cwaWeapon;
    LOG_INFO(Mission, "{}: weapon '{}' uses the Arma model {} on CWA '{}'", Label(), name.Data(), model,
             cwaWeapon.Data());
    return RString(generated.c_str());
}

namespace
{
// CWA magazine (lower case) -> magazines generated on it.
std::map<std::string, std::vector<RString>>& GeneratedMagazines()
{
    static std::map<std::string, std::vector<RString>> generated;
    return generated;
}
} // namespace

std::vector<RString> GeneratedMagazinesFor(const char* cwaMagazine)
{
    if (!Active() || !cwaMagazine || !*cwaMagazine)
        return {};
    const auto found = GeneratedMagazines().find(Lower(cwaMagazine));
    return found != GeneratedMagazines().end() ? found->second : std::vector<RString>();
}

bool GeneratedMagazineFits(const char* weaponClass, const char* magazine)
{
    if (!Active() || !weaponClass || !magazine || _strnicmp(weaponClass, "A1x_", 4) != 0 ||
        _strnicmp(magazine, "A1x_", 4) != 0)
        return true;
    const ParamEntry* a1 = FindConfigClass("CfgWeapons", weaponClass + 4);
    if (!a1 || !a1->IsClass())
        return true;
    const char* armaMagazine = magazine + 4;
    bool listed = false;
    bool any = false;
    const auto scan = [&](const ParamEntry& cls)
    {
        const ParamEntry* mags = cls.FindEntry("magazines");
        if (!mags || !mags->IsArray())
            return;
        for (int i = 0; i < mags->GetSize(); i++)
        {
            any = true;
            const RString listedName = (RStringB)(*mags)[i];
            if (_stricmp(listedName.Data(), armaMagazine) == 0)
                listed = true;
        }
    };
    scan(*a1);
    if (!listed && Arma3OwnMagazines())
        for (const std::string& m : Arma3WeaponMagazineNames(*a1))
        {
            any = true;
            listed = listed || _stricmp(m.c_str(), armaMagazine) == 0;
        }
    if (const ParamEntry* muzzles = a1->FindEntry("muzzles"); muzzles && muzzles->IsArray())
        for (int i = 0; i < muzzles->GetSize(); i++)
        {
            const RString muzzle = (RStringB)(*muzzles)[i];
            if (muzzle.GetLength() == 0 || _stricmp(muzzle.Data(), "this") == 0)
                continue;
            if (const ParamEntry* cls = a1->FindEntry(muzzle.Data()); cls && cls->IsClass())
                scan(*cls);
        }
    return listed || !any;
}

const ParamEntry* Arma1ShotSound(const char* weaponClass, int muzzleIndex)
{
    // Arma 2 too (shared, 2026-10-25): its main muzzle already fires with its own shot
    // (a3SoundShot, Arma2WeaponModelClass), which is read first; this gives its M203/GP25
    // muzzle the launcher's own shot instead of CWA's.
    if (!Active() || (Generation() != 1 && Generation() != 2) || !weaponClass ||
        _strnicmp(weaponClass, "A1x_", 4) != 0 || muzzleIndex < 0)
        return nullptr;
    static const bool off = [] {
        const char* e = std::getenv(Generation() == 2 ? "OP_A2_WEAPON_SOUNDS" : "OP_A1_WEAPON_SOUNDS");
        return e && *e == '0';
    }();
    if (off)
        return nullptr;
    const ParamEntry* a1 = FindConfigClass("CfgWeapons", weaponClass + 4);
    if (!a1 || !a1->IsClass())
        return nullptr;
    // the muzzle at the same place in the Arma 1 weapon's muzzles[]: "this" is the weapon,
    // anything else its own class (M16Muzzle, M203Muzzle)
    const ParamEntry* source = muzzleIndex == 0 ? a1 : nullptr;
    if (const ParamEntry* muzzles = a1->FindEntry("muzzles"); muzzles && muzzles->IsArray())
    {
        if (muzzleIndex >= muzzles->GetSize())
            return nullptr;
        const RString name = (RStringB)(*muzzles)[muzzleIndex];
        if (_stricmp(name.Data(), "this") == 0)
            source = a1;
        else if (const ParamEntry* m = a1->FindEntry(name.Data()); m && m->IsClass())
            source = m;
    }
    if (!source)
        return nullptr;
    const ParamEntry* sound = Arma1WeaponModeEntry(*source, "sound");
    // Arma 2 from 1.05 names its samples in the mode's soundBegin[] (begin1, begin2 ...)
    if (Generation() == 2 && (!sound || !sound->IsArray() || sound->GetSize() < 1 ||
                              ((RStringB)(*sound)[0]).GetLength() == 0))
    {
        sound = nullptr;
        if (const ParamEntry* begin = Arma1WeaponModeEntry(*source, "soundBegin");
            begin && begin->IsArray() && begin->GetSize() > 0)
            sound = Arma1WeaponModeEntry(*source, (const char*)(*begin)[0].GetValue());
        if (!sound)
            sound = Arma1WeaponModeEntry(*source, "begin1");
    }
    if (!sound || !sound->IsArray() || sound->GetSize() < 1)
        return nullptr;
    const RString file = (RStringB)(*sound)[0];
    if (file.GetLength() == 0)
        return nullptr;
    static std::set<std::string> logged;
    if (logged.insert(Lower(std::string(weaponClass)) + "#" + std::to_string(muzzleIndex)).second)
        LOG_INFO(Mission, "{}: weapon '{}' muzzle {} fires with {}", Label(), weaponClass, muzzleIndex, file.Data());
    return sound;
}

const ParamEntry* Arma1ReloadMagazineSound(const char* weaponClass, int muzzleIndex)
{
    if (!Active() || Generation() != 1 || !weaponClass || _strnicmp(weaponClass, "A1x_", 4) != 0 || muzzleIndex < 0)
        return nullptr;
    static const bool off = [] {
        const char* e = std::getenv("OP_A1_WEAPON_SOUNDS");
        return e && *e == '0';
    }();
    if (off)
        return nullptr;
    const ParamEntry* a1 = FindConfigClass("CfgWeapons", weaponClass + 4);
    if (!a1 || !a1->IsClass())
        return nullptr;
    const ParamEntry* source = muzzleIndex == 0 ? a1 : nullptr;
    if (const ParamEntry* muzzles = a1->FindEntry("muzzles"); muzzles && muzzles->IsArray())
    {
        if (muzzleIndex >= muzzles->GetSize())
            return nullptr;
        const RString name = (RStringB)(*muzzles)[muzzleIndex];
        if (_stricmp(name.Data(), "this") == 0)
            source = a1;
        else if (const ParamEntry* m = a1->FindEntry(name.Data()); m && m->IsClass())
            source = m;
    }
    if (!source)
        return nullptr;
    const ParamEntry* sound = source->FindEntry("reloadMagazineSound");
    if (!sound || !sound->IsArray() || sound->GetSize() < 1)
        return nullptr;
    const RString file = (RStringB)(*sound)[0];
    return file.GetLength() > 0 ? sound : nullptr;
}

Arma1Sight Arma1MuzzleSight(const char* weaponClass, int muzzleIndex)
{
    Arma1Sight out;
    if (!Active() || Generation() != 1 || !weaponClass || _strnicmp(weaponClass, "A1x_", 4) != 0 || muzzleIndex < 0)
        return out;
    static const bool off = [] {
        const char* e = std::getenv("OP_A1_MUZZLE_SIGHTS");
        return e && *e == '0';
    }();
    if (off)
        return out;
    const ParamEntry* a1 = FindConfigClass("CfgWeapons", weaponClass + 4);
    const ParamEntry* muzzles = a1 && a1->IsClass() ? a1->FindEntry("muzzles") : nullptr;
    if (!muzzles || !muzzles->IsArray() || muzzleIndex >= muzzles->GetSize())
        return out;
    const RString name = (RStringB)(*muzzles)[muzzleIndex];
    const ParamEntry* m = _stricmp(name.Data(), "this") == 0 ? a1 : a1->FindEntry(name.Data());
    if (!m || !m->IsClass())
        return out;
    const std::string optics = StringValue(*m, "modelOptics");
    if (optics.size() > 1 && optics[0] == '\\')
    {
        std::string shape = optics.substr(1);
        if (shape.size() < 4 || Lower(shape.substr(shape.size() - 4)) != ".p3d")
            shape += ".p3d";
        if (QIFStreamB::FileExist(shape.c_str()))
            out.optics = optics;
    }
    if (out.optics.empty())
        out.camera = StringValue(*m, "memoryPointCamera");
    const auto num = [&](const char* key, float& v) {
        if (const ParamEntry* e = m->FindEntry(key); e && !e->IsClass() && !e->IsArray())
            v = (float)*e;
    };
    num("opticsZoomInit", out.zoomInit);
    num("opticsZoomMin", out.zoomMin);
    num("opticsZoomMax", out.zoomMax);
    out.valid = !out.optics.empty() || !out.camera.empty();
    if (out.valid)
        LOG_INFO(Mission, "Arma 1: weapon '{}' muzzle {} ({}) sights {}", weaponClass, muzzleIndex, name.Data(),
                 out.optics.empty() ? "3D from '" + out.camera + "'" : out.optics);
    return out;
}

std::vector<RString> ListedGeneratedMagazines(const char* weaponClass)
{
    std::vector<RString> out;
    if (!Active() || !weaponClass || _strnicmp(weaponClass, "A1x_", 4) != 0)
        return out;
    const ParamEntry* a1 = FindConfigClass("CfgWeapons", weaponClass + 4);
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    if (!a1 || !a1->IsClass() || !cwaWeapons)
        return out;
    const ParamEntry* mags = a1->FindEntry("magazines");
    for (int i = 0; mags && mags->IsArray() && i < mags->GetSize(); i++)
    {
        const std::string generated = "A1x_" + std::string(((RStringB)(*mags)[i]).Data());
        if (cwaWeapons->FindEntry(generated.c_str()))
            out.emplace_back(generated.c_str());
    }
    // Arma 3: the magazines of its magazine wells too (the Kozlice names none of its own)
    if (Arma3OwnMagazines())
        for (const std::string& m : Arma3WeaponMagazineNames(*a1))
        {
            const std::string generated = "A1x_" + m;
            bool present = false;
            for (const RString& o : out)
                present = present || _stricmp(o.Data(), generated.c_str()) == 0;
            if (!present && cwaWeapons->FindEntry(generated.c_str()))
                out.emplace_back(generated.c_str());
        }
    return out;
}

bool WeaponListsGeneratedMagazine(const char* weaponClass, const char* magazine)
{
    if (!magazine)
        return false;
    for (const RString& m : ListedGeneratedMagazines(weaponClass))
        if (_stricmp(m.Data(), magazine) == 0)
            return true;
    return false;
}

RString Arma1MagazineClass(const RString& name, const RString& cwaMagazine)
{
    // Arma 3 too (OP_A3_MAGAZINES=0 off): its weapons share magazines across CWA carriers (the MX
    // rifle on M16 and the MX SW on M60 take one 30-round mag; the Katiba on AK74 takes a 6.5 mm
    // mag that rides on M16), so each Arma 3 magazine is a class of its own that every weapon
    // listing it takes (ListedGeneratedMagazines) -- 84 of 447 weapons stayed empty without it.
    const bool arma3 = Arma3OwnMagazines();
    if ((Generation() != 1 && Generation() != 2 && !arma3) || !ConfigLoaded() || !Arma1OwnWeapons() || name.GetLength() == 0 ||
        cwaMagazine.GetLength() == 0 || _stricmp(name.Data(), cwaMagazine.Data()) == 0 ||
        _strnicmp(name.Data(), "A1x_", 4) == 0)
        return cwaMagazine;
    static const bool off = [] {
        const char* e = std::getenv("OP_A1_MAGAZINES");
        return e && *e == '0';
    }();
    if (off)
        return cwaMagazine;
    const ParamEntry* a1 = FindConfigClass("CfgMagazines", name);
    if (!a1 || !a1->IsClass())
        return cwaMagazine;
    // Arma 1 names some launcher rounds like the launcher (M136, Stinger): A1x_<name> is
    // the weapon's class there, and one round per launcher is what CWA's carrier holds too.
    if (FindConfigClass("CfgWeapons", name))
        return cwaMagazine;
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    const ParamEntry* cwa = cwaWeapons ? cwaWeapons->FindEntry(cwaMagazine) : nullptr;
    if (!cwa || !cwa->IsClass())
        return cwaMagazine;
    const ParamEntry* a1Count = a1->FindEntry("count");
    const ParamEntry* cwaCount = cwa->FindEntry("count");
    if (!a1Count || !cwaCount || a1Count->IsClass() || a1Count->IsArray() || cwaCount->IsClass() || cwaCount->IsArray())
        return cwaMagazine;
    const int count = static_cast<int>(std::lround((float)*a1Count));
    const int carrierCount = static_cast<int>(std::lround((float)*cwaCount));
    // Its own ammunition (Arma1AmmoClass) also makes a magazine of the carrier's size one
    // of its own: an Arma 1 5.56 round hits like Arma 1's, not like CWA's M16 round.
    const std::string cwaAmmo = StringValue(*cwa, "ammo");
    const std::string ammo = Arma1AmmoClass(StringValue(*a1, "ammo"), cwaAmmo, true);
    const bool ownAmmo = !ammo.empty() && _stricmp(ammo.c_str(), cwaAmmo.c_str()) != 0;
    // Arma 3 keeps a carrier-sized magazine its own as well: a weapon on another carrier can only
    // take it by name
    if (count <= 0 || count > 10000 || (count == carrierCount && !ownAmmo && !arma3))
        return cwaMagazine;

    const std::string generated = "A1x_" + std::string(name.Data());
    if (!cwaWeapons->FindEntry(generated.c_str()))
    {
        std::string text = "class CfgWeapons\r\n{\r\n\tclass " + std::string(cwaMagazine.Data()) + ";\r\n\tclass " +
                           generated + ": " + std::string(cwaMagazine.Data()) + "\r\n\t{\r\n";
        text += "\t\tcount=" + std::to_string(count) + ";\r\n";
        if (ownAmmo)
            text += "\t\tammo=\"" + ammo + "\";\r\n";
        // Arma 3: the round in every mode, also where the carrier's modes name their own
        // (MagazineType::Init; measured 05.12.: the MX on the M16 fired BulletSingleW/BulletBurstW)
        if (ownAmmo && arma3 && Arma3BallisticsOn())
            text += "\t\topModeAmmo=\"" + ammo + "\";\r\n";
        // Arma 3: its muzzle velocity (the weapon may set its own, MuzzleType::_a3InitSpeed)
        if (arma3 && Arma3BallisticsOn())
            if (const ParamEntry* v = a1->FindEntry("initSpeed"); v && !v->IsClass() && !v->IsArray() &&
                                                                   (float)*v > 0.0f && (float)*v < 5000.0f)
            {
                char line[64];
                std::snprintf(line, sizeof(line), "\t\tinitSpeed=%g;\r\n", (float)*v);
                text += line;
            }
        const std::string displayName = StringValue(*a1, "displayName");
        if (!displayName.empty())
            text += "\t\tdisplayNameMagazine=\"" + displayName + "\";\r\n";
        const std::string shortName = StringValue(*a1, "displayNameShort");
        if (!shortName.empty())
            text += "\t\tshortNameMagazine=\"" + shortName + "\";\r\n";
        // Arma 1: the gear page and the map's inventory show the Arma 1 magazine's own icon
        // ("\CA\weapons\data\equip\m_30stanag_ca.paa") instead of the CWA carrier's
        if (Generation() == 1)
        {
            const std::string picture = StringValue(*a1, "picture");
            if (picture.size() > 1 && picture[0] == '\\')
            {
                std::string file = picture.substr(1);
                if (file.size() < 4 || file[file.size() - 4] != '.')
                    file += ".paa";
                if (QIFStreamB::FileExist(file.c_str()))
                    text += "\t\tpicture=\"" + picture + "\";\r\n";
            }
            // the loaded launcher (the RPG-7V with its rocket in, the M136, Javelin, Stinger): CWA
            // draws a magazine's modelSpecial in place of the weapon while it is loaded, so the
            // rocket shows until it is fired (owner, 2026-10-27)
            {
                const std::string special = StringValue(*a1, "modelSpecial");
                std::string shape = special.size() > 1 && special[0] == '\\' ? special.substr(1) : special;
                if (!shape.empty() && (shape.size() < 4 || Lower(shape.substr(shape.size() - 4)) != ".p3d"))
                    shape += ".p3d";
                if (!shape.empty() && QIFStreamB::FileExist(shape.c_str()))
                    text += "\t\tmodelSpecial=\"" + special + "\";\r\n";
            }
            // and its own size in the slots, as the man's slots are Arma 1's (OP_A1_SLOTS=0
            // keeps both CWA's): the M203 round takes a small slot (Arma 1 16, CWA 32 each),
            // the M136 two, the Javelin six. Arma 1 small slots are 16 apiece, CWA's 32.
            static const bool ownSlots = [] {
                const char* e = std::getenv("OP_A1_SLOTS");
                return !(e && *e == '0');
            }();
            if (const ParamEntry* t = ownSlots ? a1->FindEntry("type") : nullptr; t && !t->IsClass() && !t->IsArray())
            {
                const int a = (int)*t;
                const int items = (a >> 8) & 0xF;
                const int small = std::min((a >> 4) & 0xF, 7);
                if (items > 0 || small > 0)
                {
                    char line[64];
                    std::snprintf(line, sizeof(line), "\t\tmagazineType=%d;\r\n", items > 0 ? items << 8 : small << 5);
                    text += line;
                }
            }
        }
        text += "\t};\r\n};\r\n";
        ImportIntoPars(text, generated.c_str());
        if (!(Pars >> "CfgWeapons").FindEntry(generated.c_str()))
            return cwaMagazine;
        GeneratedMagazines()[Lower(cwaMagazine.Data())].push_back(RString(generated.c_str()));
        // Muzzles built before this magazine existed learn it now; later ones read it
        // through GeneratedMagazinesFor when they are built.
        AddMagazineToMuzzlesTaking(cwaMagazine, RString(generated.c_str()));
        LOG_INFO(Mission, "{}: magazine '{}' holds {} rounds on CWA '{}' ({}){}{}", Label(), name.Data(), count,
                 cwaMagazine.Data(), carrierCount, ownAmmo ? ", ammunition " : "", ownAmmo ? ammo : std::string());
    }
    return RString(generated.c_str());
}

namespace
{
// weapons[] and magazines[] of an Arma 2 soldier class, each resolved to what this
// game can carry (A1x_ weapons with the Arma 2 model, CWA magazines of the same
// calibre). Items CWA has no counterpart for (ItemMap, ItemRadio, ...) are left out.
std::string Arma2Loadout(const ParamEntry& soldier)
{
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    if (!cwaWeapons)
        return {};
    std::string out;
    const auto list = [&](const char* key, RString (*resolve)(const RString&))
    {
        const ParamEntry* arr = soldier.FindEntry(key);
        if (!arr || !arr->IsArray())
            return;
        std::string items;
        int n = 0;
        for (int i = 0; i < arr->GetSize(); i++)
        {
            const RString name = (RStringB)(*arr)[i];
            if (name.GetLength() == 0)
                continue;
            const RString cwa = resolve(name);
            if (cwa.GetLength() == 0 || !cwaWeapons->FindEntry(cwa))
                continue;
            items += std::string(n++ ? "," : "") + "\"" + std::string(cwa.Data()) + "\"";
        }
        out += std::string("\t\t") + key + "[]={" + items + "};\r\n";
    };
    list("weapons", &ResolveWeaponClass);
    list("magazines", &ResolveMagazineClass);
    return out;
}

// TransportWeapons / TransportMagazines of an Arma 1 crate or vehicle, resolved like a
// soldier's loadout: A1x_ weapons with the Arma 1 models, CWA magazines of the same
// calibre. Inherited, the CWA class's own cargo would hand out CWA weapons from an Arma 1
// crate. Entries with no CWA counterpart are left out; `items` counts what is kept.
std::string Arma1Cargo(const ParamEntry& cls, int& items)
{
    items = 0;
    const ParamEntry* cwaWeapons = Pars.FindEntry("CfgWeapons");
    if (!cwaWeapons)
        return {};
    std::string out;
    const auto section = [&](const char* key, const char* field, RString (*resolve)(const RString&))
    {
        const ParamEntry* sec = cls.FindEntry(key);
        if (!sec || !sec->IsClass())
            return;
        out += std::string("\t\tclass ") + key + "\r\n\t\t{\r\n";
        for (int i = 0; i < sec->GetEntryCount(); i++)
        {
            const ParamEntry& item = sec->GetEntry(i);
            if (!item.IsClass())
                continue;
            const std::string name = StringValue(item, field);
            const ParamEntry* countEntry = item.FindEntry("count");
            const int count =
                countEntry && !countEntry->IsClass() && !countEntry->IsArray() ? (int)(float)*countEntry : 0;
            if (name.empty() || count <= 0)
                continue;
            const RString cwa = resolve(RString(name.c_str()));
            if (cwa.GetLength() == 0 || !cwaWeapons->FindEntry(cwa))
                continue;
            out += "\t\t\tclass " + std::string((const char*)item.GetName()) + "\r\n\t\t\t{\r\n\t\t\t\t" + field +
                   "=\"" + std::string(cwa.Data()) + "\";\r\n\t\t\t\tcount=" + std::to_string(count) +
                   ";\r\n\t\t\t};\r\n";
            items++;
        }
        out += "\t\t};\r\n";
    };
    section("TransportWeapons", "weapon", &ResolveWeaponClass);
    section("TransportMagazines", "magazine", &ResolveMagazineClass);
    for (const char* key : {"transportMaxWeapons", "transportMaxMagazines"})
    {
        const ParamEntry* e = cls.FindEntry(key);
        if (e && !e->IsClass() && !e->IsArray())
        {
            const float value = (float)*e;
            if (value > 0.0f && value < 1e6f)
                out += std::string("\t\t") + key + "=" + std::to_string((int)value) + ";\r\n";
        }
    }
    return out;
}

// An Arma 3 soldier is dressed by his class, not by his model: linkedItems[] names the
// headgear, the vest and the night vision goggles (CfgWeapons items whose ItemInfo type
// is 605, 701 and 616, drawn with ItemInfo's uniformModel; the goggles flipped up,
// modelOff), backpack the bag (a CfgVehicles class). The man model carries one
// placeholder proxy per slot, at the man's own origin, and the gear models are built in
// the man's space (goggles listed there are a CfgGlasses class, drawn with its model). Written
// as a3Headgear/a3Vest/a3NVG/a3Goggles/a3Backpack plus the selections and
// textures that colour them, for ManType to draw at those proxies.
std::string Arma3Gear(const ParamEntry& soldier)
{
    if (Generation() < 3)
        return {};
    std::string out;
    const auto shapeExists = [](std::string model) {
        if (model.empty())
            return false;
        if (model.size() < 4 || Lower(model.substr(model.size() - 4)) != ".p3d")
            model += ".p3d";
        return QIFStreamB::FileExist(model[0] == '\\' ? model.c_str() + 1 : model.c_str());
    };
    const auto strings = [](const ParamEntry* arr) {
        std::vector<std::string> v;
        if (arr && arr->IsArray())
            for (int i = 0; i < arr->GetSize(); i++)
                v.push_back((const char*)(RStringB)(*arr)[i]);
        return v;
    };
    const auto emit = [&](const char* key, const std::string& model, const ParamEntry* selsFrom,
                          const ParamEntry& texsFrom, const char* source) {
        if (!shapeExists(model))
        {
            LOG_INFO(Mission, "{}: {} '{}' has no model this install has ({})", Label(), key, source, model);
            return;
        }
        out += std::string("\t\t") + key + "=\"" + model + "\";\r\n";
        const std::vector<std::string> sels =
            strings(selsFrom ? selsFrom->FindEntry("hiddenSelections") : texsFrom.FindEntry("hiddenSelections"));
        const std::vector<std::string> texs = strings(texsFrom.FindEntry("hiddenSelectionsTextures"));
        std::string names, textures;
        int n = 0;
        for (size_t i = 0; i < sels.size() && i < texs.size(); i++)
        {
            const std::string& tex = texs[i];
            if (sels[i].empty() || tex.empty())
                continue;
            if (tex[0] != '#' && !QIFStreamB::FileExist(tex[0] == '\\' ? tex.c_str() + 1 : tex.c_str()))
                continue;
            names += std::string(n ? "," : "") + "\"" + Lower(sels[i]) + "\"";
            textures += std::string(n ? "," : "") + "\"" + tex + "\"";
            n++;
        }
        if (n > 0)
            out += std::string("\t\t") + key + "Selections[]={" + names + "};\r\n\t\t" + key + "Textures[]={" +
                   textures + "};\r\n";
    };

    bool headgear = false, vest = false, nvg = false, goggles = false;
    for (const std::string& item : strings(soldier.FindEntry("linkedItems")))
    {
        // goggles among them (a CfgGlasses class: the VR protagonist's G_Goggles_VR)
        if (const ParamEntry* glasses = FindConfigClass("CfgGlasses", item.c_str()); glasses && glasses->IsClass())
        {
            if (!goggles)
                emit("a3Goggles", StringValue(*glasses, "model"), glasses, *glasses, item.c_str());
            goggles = true;
            continue;
        }
        const ParamEntry* cls = FindConfigClass("CfgWeapons", item.c_str());
        const ParamEntry* info = cls && cls->IsClass() ? cls->FindEntry("ItemInfo") : nullptr;
        if (!info || !info->IsClass())
            continue;
        const ParamEntry* type = info->FindEntry("type");
        const int kind = type && !type->IsClass() && !type->IsArray() ? (int)*type : 0;
        if ((kind == 605 && !headgear) || (kind == 701 && !vest))
        {
            std::string model = StringValue(*info, "uniformModel");
            if (model.empty())
                model = StringValue(*cls, "model");
            const bool isHeadgear = kind == 605;
            emit(isHeadgear ? "a3Headgear" : "a3Vest", model, info->FindEntry("hiddenSelections") ? info : cls, *cls,
                 item.c_str());
            (isHeadgear ? headgear : vest) = true;
        }
        else if (kind == 616 && !nvg)
        {
            // night vision goggles, worn flipped up on the head (modelOff) until looked through
            std::string model = StringValue(*info, "modelOff");
            if (model.empty())
                model = StringValue(*info, "uniformModel");
            emit("a3NVG", model, cls, *cls, item.c_str());
            nvg = true;
        }
    }
    const std::string backpack = StringValue(soldier, "backpack");
    if (!backpack.empty())
    {
        if (const ParamEntry* bag = FindConfigClass("CfgVehicles", backpack.c_str()); bag && bag->IsClass())
            emit("a3Backpack", StringValue(*bag, "model"), nullptr, *bag, backpack.c_str());
    }
    return out;
}
} // namespace

RString Arma2ModuleInit(const RString& className)
{
    if (Generation() < 2 || !ConfigLoaded() || className.GetLength() == 0)
        return RString();
    const ParamEntry* cls = FindConfigClass("CfgVehicles", className);
    if (!cls || !cls->IsClass())
        return RString();
    // Arma 3 also assembles its multi-part ships from the base's init event handler: the
    // carrier and the destroyer are a blank base whose BIS_fnc_Carrier01Init /
    // Destroyer01Init creates the hull parts at its memory points (multiStructureParts).
    // Without it the jets showcase's pilot stood in the open sea where USS Freedom lies.
    const ParamEntry* parts = Generation() >= 3 ? cls->FindEntry("multiStructureParts") : nullptr;
    const bool multiPart = parts && parts->IsArray() && parts->GetSize() > 0;
    if (!multiPart && !IsKindOf(cls, "Logic"))
        return RString();
    const ParamEntry* handlers = cls->FindEntry("EventHandlers");
    if (!handlers || !handlers->IsClass())
        handlers = cls->FindEntry("Eventhandlers");
    const std::string code = handlers && handlers->IsClass() ? StringValue(*handlers, "init") : std::string();
    if (code.empty())
        return RString();
    LOG_INFO(Mission, "{}: module '{}' starts from its init event handler", Label(), className.Data());
    return RString(code.c_str());
}

RString Arma2AgentTasks(const RString& className)
{
    if (Generation() < 2 || !ConfigLoaded() || className.GetLength() == 0)
        return RString();
    const ParamEntry* cls = FindConfigClass("CfgVehicles", className);
    // (Arma 3's animals the same way: Animal_Base_F, AnimalMainTask -> main.fsm, which hands
    // the animal to BIS_fnc_animalBehaviour)
    if (!cls || !cls->IsClass() || !(IsKindOf(cls, "CAAnimalBase") || IsKindOf(cls, "Animal_Base_F")))
        return RString();
    // Arma 2 runs an animal by its agent tasks (agentTasks[] = {"AnimalMainTask"}): each
    // task's FSM (CfgTasks >> AnimalMainTask >> fsm, the grazing, wandering and fleeing of
    // main.fsm) with _agent = the animal.
    const ParamEntry* tasks = cls->FindEntry("agentTasks");
    if (!tasks || !tasks->IsArray())
        return RString();
    std::string code;
    for (int i = 0; i < tasks->GetSize(); i++)
    {
        const std::string task = (const char*)(RStringB)(*tasks)[i];
        const ParamEntry* t = task.empty() ? nullptr : FindConfigClass("CfgTasks", task.c_str());
        const std::string fsm = t && t->IsClass() ? StringValue(*t, "fsm") : std::string();
        if (fsm.empty())
            continue;
        code += "(_this select 0) execFSM ";
        QuoteConfigString(code, fsm.c_str());
        code += ";";
    }
    static std::set<std::string> reported;
    if (!code.empty() && reported.insert(Lower(className.Data())).second)
        LOG_INFO(Mission, "{}: animal '{}' is run by its agent tasks: {}", Label(), className.Data(), code);
    return RString(code.c_str());
}

bool ProxyKind(const char* modelName, std::string& simulation, int& crewPosition)
{
    simulation.clear();
    crewPosition = -1;
    if (!Active() || !ConfigLoaded() || !modelName || !*modelName)
        return false;
    const char* leaf = modelName;
    for (const char* q = modelName; *q; q++)
        if (*q == '\\' || *q == '/')
            leaf = q + 1;
    std::string name = leaf;
    // "cargo.01" style sequence suffixes are not part of the class name
    if (const size_t dot = name.find('.'); dot != std::string::npos)
        name.resize(dot);
    const ParamEntry* cls = FindConfigClass("CfgNonAIVehicles", ("Proxy" + name).c_str());
    if (!cls || !cls->IsClass())
        return false;
    simulation = Lower(StringValue(*cls, "simulation"));
    // Arma 1 defines ProxyWeapon, ProxySecWeapon, ProxyHandGun... in its base config
    // (Dta\bin.pbo). Bohemia's ALDP data packages do not ship it, so there the addons'
    // `class ProxyWeapon;` stays an empty declaration, every weapon placeholder
    // (ProxyAK_47_v58_Proxy : ProxyWeapon) inherits no simulation, and soldiers were drawn
    // with empty hands. CWA defines the same base classes, so take the simulation from
    // CWA's class of the first base name it knows.
    const ParamEntry* a1Proxies = Arma1Pars().FindEntry("CfgNonAIVehicles");
    int depth = 0;
    for (const ParamEntry* c = cls; simulation.empty() && c && c->IsClass() && depth < 8; depth++)
    {
        const ParamClass* pc = c->GetClassInterface();
        const char* base = pc ? pc->GetBaseName() : nullptr;
        if (!base || !*base)
            break;
        if (const ParamEntry* cwa = (Pars >> "CfgNonAIVehicles").FindEntry(base); cwa && cwa->IsClass())
            simulation = Lower(StringValue(*cwa, "simulation"));
        c = a1Proxies ? a1Proxies->FindEntry(base) : nullptr;
    }
    if (simulation == "proxycrew")
    {
        const std::string pos = Lower(StringValue(*cls, "crewPosition"));
        crewPosition = pos == "cpdriver" ? 0 : pos == "cpgunner" ? 1 : pos == "cpcommander" ? 2 : pos == "cpcargo" ? 3 : -1;
    }
    return !simulation.empty();
}

// A vehicle's own parts that CWA's carrier names differently or not at all (shared by Arma 1
// and, since 2026-10-25, Arma 2): where its crew boards, its rocket, missile and gun points,
// rotor selections, the gunner's barrel, the volumetric muzzle flash, retracting gear and its
// sounds. Written by the Arma 1 session (6adf1588); moved here for Arma 2.
// The handling an Arma vehicle brings from its own config (owner, 2026-11-03: every asset drives
// and flies as in its own game). The values the engine's vehicle types read that the two
// engines share by name and meaning -- steering and terrain coefficients, wheel size and
// dampers for cars, control sensitivity, landing speed and
// flap friction for planes, the AI driver's braking and look-ahead -- taken only when the CWA
// carrier simulates the same kind (the C-130J's plane values mean nothing on CWA's UH-60).
// What is not a config value in this engine -- the gearbox, engine power from maxSpeed, the
// helicopter's lift curve -- stays the engine's, so this narrows the gap, it does not close
// it (drive1: our UH1Y reaches speed far faster than Arma 2's). OP_A2_VEHICLE_HANDLING=0:
// the CWA carrier's values, as before.
std::string VehicleHandlingText(const ParamEntry& a1, const std::string& sim, const ParamEntry& cwa)
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_VEHICLE_HANDLING");
        return !(e && *e == '0');
    }();
    if (!on || SimKind(StringValue(cwa, "simulation")) != sim)
        return std::string();
    std::vector<const char*> keys = {"brakeDistance", "precision", "steerAheadSimul", "steerAheadPlan",
                                     "predictTurnSimul", "predictTurnPlan"};
    if (sim == "car" || sim == "motorcycle")
        keys.insert(keys.end(), {"turnCoef", "terrainCoef", "wheelCircumference", "damperSize", "damperForce", "canFloat"});
    else if (sim == "tank")
        keys.insert(keys.end(), {"canFloat"});
    // Not the rotor dive limits: Arma 2 sets them 0 on its helicopters (drive2: UH1Y), and
    // here maxMainRotorDive 0 switches the body-friction model (Helicopter.cpp, BodyFriction)
    // -- the same name, not the same meaning.
    else if (sim == "airplane")
        keys.insert(keys.end(), {"aileronSensitivity", "elevatorSensitivity", "wheelSteeringSensitivity", "landingSpeed",
                                 "flapsFrictionCoef", "noseDownCoef", "landingAoa"});
    std::string text;
    // The AI pilot of an Arma 2 helicopter flies at about 1/1.2 of maxSpeed: UH1Y 244 of 293 km/h
    // in the original (drive3o) -- the same ratio as the off-road path cost of its ground
    // vehicles. Measured, not read from Arma 2; CWA's pilot flies at maxSpeed (ours 310).
    if (sim == "helicopter")
        text += "\t\topAISpeedCoef=0.8333;\r\n";
    // ...but not as a share of maxSpeed: on Chernarus (air) the original's AI cruises at nearly the
    // same speed in every class -- median from 40 s UH1Y 217, MH-60S 210, AH-1Z 226, Mi-17 230, Ka-52
    // 218 km/h for maxSpeed 293/270/270/240/350 -- while ours flew 0.87-0.93 of maxSpeed (259, 240,
    // 245, 223, 306). Arma 2 gives every one of them the same envelope[] and no rotor-force keys
    // (helicfg), so nothing in the config makes the speed class-dependent. The AI pilot's wanted
    // speed is capped at 200 km/h (measured, not read from Arma 2): our pilot overshoots its wanted
    // speed by ~8 %, so 220 flew 222-242 (heli220) and 200 flies 218-223 (heli200). OP_A2_HELI_CRUISE=<km/h>, 0 = off.
    if (sim == "helicopter")
    {
        float cruise = 200.0f;
        if (const char* e = std::getenv("OP_A2_HELI_CRUISE"); e && *e)
            cruise = std::strtof(e, nullptr);
        if (std::isfinite(cruise) && cruise > 0.0f)
        {
            char line[64];
            std::snprintf(line, sizeof(line), "\t\topAICruiseSpeed=%g;\r\n", cruise);
            text += line;
        }
    }
    // Our AI car driver asks for ~0.83 of maxSpeed on a road path (Car::GetPathCost's object
    // penalties) and tops out at 82-89 km/h on Chernarus' Elektrozavodsk road, where the original's
    // do 93-94 (elek). With 1.12 (carcoef): BTR-90 94 km/h at the goal after 26 s (original 94 /
    // 29), HMMWV 88 / 28 s (93 / 28); 1.2 overshoots the BTR-90 (96 / 25). Car::AIPilot caps at
    // maxSpeed. OP_A2_CAR_AI_COEF=<x> sets another share, 1 = CWA's driver.
    if (sim == "car")
    {
        float coef = 1.12f;
        if (const char* e = std::getenv("OP_A2_CAR_AI_COEF"); e && *e)
            coef = std::strtof(e, nullptr);
        if (std::isfinite(coef) && coef > 0.0f && coef != 1.0f)
        {
            char line[64];
            std::snprintf(line, sizeof(line), "\t\topAISpeedCoef=%g;\r\n", coef);
            text += line;
        }
    }
    // Our AI tank driver asks for 0.80-0.84 of maxSpeed (path cost: TankWithAI::GetCost's
    // RoadFaster 1.2 and object penalties) and holds it at ~0.67 thrust (solo, OP_A2_DRIVELOG);
    // the original's tanks alone on the Utes runway reach their maxSpeed (T-72 60/60, ZSU 44/44,
    // AAV 71/72, BMP-3 67/70). With 1.25 ours reach exactly maxSpeed (60/70/44/72, solo k125;
    // TankWithAI::AIPilot caps at maxSpeed). Measured on the runway (a road), not off road.
    // OP_A2_TANK_AI_COEF=<x> sets another share, 1 = CWA's driver.
    // A tank's road path at the road's price only (TankWithAI::GetPathCost, elek4).
    // OP_A2_TANK_ROADCOST=0: the field's full price, as CWA's tanks.
    if (sim == "tank")
    {
        const char* e = std::getenv("OP_A2_TANK_ROADCOST");
        if (!(e && *e == '0'))
            text += "\t\topRoadPathCost=1;\r\n";
    }
    if (sim == "tank")
    {
        float coef = 1.25f;
        if (const char* e = std::getenv("OP_A2_TANK_AI_COEF"); e && *e)
            coef = std::strtof(e, nullptr);
        if (std::isfinite(coef) && coef > 0.0f && coef != 1.0f)
        {
            char line[64];
            std::snprintf(line, sizeof(line), "\t\topAISpeedCoef=%g;\r\n", coef);
            text += line;
        }
    }
    // OP_A2_HANDLING_SKIP=<key>,<key>,...: those keys keep the carrier's value (solo, noh: with
    // the carrier's values BTR-90 and BRDM-2 reach 100 km/h, with Arma 2's they weave at the turn
    // limit -- which key does it?).
    static const std::string skip = [] {
        const char* e = std::getenv("OP_A2_HANDLING_SKIP");
        return e ? "," + std::string(e) + "," : std::string();
    }();
    for (const char* key : keys)
    {
        if (!skip.empty() && skip.find("," + std::string(key) + ",") != std::string::npos)
            continue;
        const ParamEntry* e = a1.FindEntry(key);
        if (!e || e->IsClass() || e->IsArray())
            continue;
        const float value = (float)*e;
        if (!std::isfinite(value) || std::fabs(value) >= 1e6f)
            continue;
        char line[96];
        std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, value);
        text += line;
    }
    return text;
}

std::string VehicleOwnPartsText(const ParamEntry& a1, const std::string& sim, const char* missionClass)
{
    std::string text;
    const auto copy = [&](const ParamEntry& from, const char* key, const char* as) {
        const std::string v = StringValue(from, key);
        if (!v.empty())
        {
            text += std::string("\t\t") + as + "=";
            QuoteConfigString(text, v.c_str());
            text += ";\r\n";
        }
    };
    copy(a1, "memoryPointsGetInDriver", "memoryPointsGetInDriver");
    copy(a1, "memoryPointsGetInCargo", "memoryPointsGetInCargo");
    if (const ParamEntry* turrets = a1.FindEntry("Turrets"); turrets && turrets->IsClass())
    {
        if (const ParamEntry* main = turrets->FindEntry("MainTurret"); main && main->IsClass())
            copy(*main, "memoryPointsGetInGunner", "memoryPointsGetInGunner");
        if (const ParamEntry* commander = CommanderTurret(*turrets, 0); commander)
            copy(*commander, "memoryPointsGetInGunner", "memoryPointsGetInCommander");
    }
    if (const ParamEntry* r = a1.FindEntry("getInRadius"); r && !r->IsClass() && !r->IsArray() && (float)*r > 0)
    {
        char line[64];
        std::snprintf(line, sizeof(line), "\t\tgetInRadius=%g;\r\n", (float)*r);
        text += line;
    }

    // Its own memory points and rotor selections, by the names its class gives them
    // (the AH-1Z's Rocket_1/Missile_1, mainRotorStatic); the engine reads these keys
    // and keeps CWA's Czech names where the model has none.
    for (const char* key : {"memoryPointLRocket", "memoryPointRRocket", "memoryPointLMissile",
                            "memoryPointRMissile", "memoryPointGun", "selectionHRotorStill",
                            "selectionHRotorMove", "selectionVRotorStill", "selectionVRotorMove"})
        copy(a1, key, key);
    // its gunner's barrel: gunBeg/gunEnd and memoryPointGun of the first armed turret
    // (the Mi-17's muzzle_1/chamber_1, which CWA's "usti hlavne" misses)
    if (const ParamEntry* turrets = a1.FindEntry("Turrets"); turrets && turrets->IsClass())
        for (int i = 0; i < turrets->GetEntryCount(); i++)
        {
            const ParamEntry& t = turrets->GetEntry(i);
            const ParamEntry* ws = t.IsClass() ? t.FindEntry("weapons") : nullptr;
            bool armed = false;
            for (int k = 0; ws && ws->IsArray() && k < ws->GetSize() && !armed; k++)
            {
                const std::string w = Lower((const char*)(RStringB)(*ws)[k]);
                armed = w.find("horn") == std::string::npos && w.find("fake") == std::string::npos &&
                        w.find("searchlight") == std::string::npos && w.find("smoke") == std::string::npos;
            }
            if (!armed)
                continue;
            copy(t, "gunBeg", "a1GunBeg");
            copy(t, "gunEnd", "a1GunEnd");
            copy(t, "memoryPointGun", "a1GunPoint");
            // the turret's own servo (Arma 1 session, 44029e68: "turret servo")
            if (const ParamEntry* servo = t.FindEntry("soundServo"); servo && servo->IsArray() && servo->GetSize() >= 3)
            {
                const std::string file = (const char*)(RStringB)(*servo)[0];
                if (!file.empty())
                {
                    text += "\t\ta1TurretSoundServo[]={";
                    QuoteConfigString(text, file.c_str());
                    char line[64];
                    std::snprintf(line, sizeof(line), ",%g,%g};\r\n", (float)(*servo)[1], (float)(*servo)[2]);
                    text += line;
                }
            }
            break;
        }
    // Its crew's optics, Arma 1's own (the M1A1 driver's optika_tank_driver, gunner's
    // optika_tank_gunner, commander's optika_M1A1_commander): Arma 1 tanks have no
    // interior, their crew looks through these; CWA's carrier's were drawn instead.
    {
        const auto optics = [&](const ParamEntry& from, const char* key, const char* as) {
            const std::string m = StringValue(from, key);
            if (m.size() < 2 || m[0] != '\\')
                return;
            std::string shape = m.substr(1);
            if (shape.size() < 4 || Lower(shape.substr(shape.size() - 4)) != ".p3d")
                shape += ".p3d";
            if (!QIFStreamB::FileExist(shape.c_str()))
                return;
            text += std::string("\t\t") + as + "=";
            QuoteConfigString(text, m.c_str());
            text += ";\r\n";
        };
        // force optics: turned in, first person looks through the optic (A1 tanks)
        const auto force = [&](const ParamEntry& from, const char* key, const char* as) {
            if (const ParamEntry* e = from.FindEntry(key); e && !e->IsClass() && !e->IsArray() && (int)*e)
                text += std::string("\t\t") + as + "=1;\r\n";
        };
        optics(a1, "driverOpticsModel", "driverOpticsModel");
        force(a1, "driverForceOptics", "a1DriverForceOptics");
        if (const ParamEntry* turrets = a1.FindEntry("Turrets"); turrets && turrets->IsClass())
        {
            if (const ParamEntry* main = turrets->FindEntry("MainTurret"); main && main->IsClass())
            {
                optics(*main, "gunnerOpticsModel", "gunnerOpticsModel");
                force(*main, "gunnerForceOptics", "a1GunnerForceOptics");
            }
            if (const ParamEntry* commander = CommanderTurret(*turrets, 0); commander)
            {
                optics(*commander, "gunnerOpticsModel", "commanderOpticsModel");
                force(*commander, "gunnerForceOptics", "a1CommanderForceOptics");
            }
        }
    }
    // its flash is a proxy in "zasleh", which CWA does not draw: the engine adds the
    // volumetric flash at the barrel
    text += "\t\ta1MuzzleFlash=1;\r\n";
    if (const ParamEntry* g = a1.FindEntry("gearRetracting"); g && !g->IsClass() && !g->IsArray() &&
                                                               (sim == "airplane" || sim == "helicopter"))
        text += std::string("\t\tgearRetracting=") + ((int)*g ? "1" : "0") + ";\r\n";
    // Its own sounds, 1:1 (OP_A1_VEHICLE_SOUNDS=0: the CWA carrier's): engine, wind,
    // damage alarm, doors, servo
    static const bool ownSounds = [] {
        const char* e = std::getenv(Generation() == 2 ? "OP_A2_VEHICLE_SOUNDS" : "OP_A1_VEHICLE_SOUNDS");
        return !(e && *e == '0');
    }();
    std::string sounds;
    // Arma 2 keeps its engine and tyre noise in class Sounds, each with expressions over rpm,
    // speed and surface that CWA has no counterpart for. CWA plays one engine loop with its
    // pitch from rpm and one ground loop: they take Arma 2's engine loop (Sounds/Engine, else
    // the first class named for the engine) and its asphalt (else first) tyre noise.
    const auto arma2Sound = [&](const char* key) -> const ParamEntry* {
        if (Generation() != 2)
            return nullptr;
        const ParamEntry* list = a1.FindEntry("Sounds");
        if (!list || !list->IsClass())
            return nullptr;
        const bool engine = strcmp(key, "soundEngine") == 0;
        if (!engine && strcmp(key, "soundEnviron") != 0)
            return nullptr;
        const ParamEntry* pick = list->FindEntry(engine ? "Engine" : "TiresAsphaltOut");
        for (int i = 0; (!pick || !pick->IsClass()) && i < list->GetEntryCount(); i++)
        {
            const ParamEntry& c = list->GetEntry(i);
            const std::string n = Lower((const char*)c.GetName());
            if (c.IsClass() && n.find(engine ? "engine" : "tires") != std::string::npos &&
                n.find("int") == std::string::npos)
                pick = &c;
        }
        return pick && pick->IsClass() ? pick->FindEntry("sound") : nullptr;
    };
    for (const char* key : {"soundEngine", "soundEnviron", "soundDammage", "soundGetIn", "soundGetOut",
                            "soundServo"})
    {
        const ParamEntry* snd = ownSounds ? a1.FindEntry(key) : nullptr;
        if (ownSounds && (!snd || !snd->IsArray() || snd->GetSize() < 3 || ((RStringB)(*snd)[0]).GetLength() == 0))
            if (const ParamEntry* a2 = arma2Sound(key))
                snd = a2;
        if (!snd || !snd->IsArray() || snd->GetSize() < 3)
            continue;
        const std::string file = (const char*)(RStringB)(*snd)[0];
        if (file.empty())
            continue;
        text += std::string("\t\t") + key + "[]={";
        QuoteConfigString(text, file.c_str());
        char line[96];
        std::snprintf(line, sizeof(line), ",%g,%g};\r\n", (float)(*snd)[1], (float)(*snd)[2]);
        text += line;
        sounds += std::string(" ") + key + "=" + file;
    }
    if (!sounds.empty())
        LOG_INFO(Mission, "{}: '{}' sounds:{}", Label(), missionClass, sounds);
    return text;
}

RString Arma1ModelClass(const RString& missionClass, const RString& cwaClass)
{
    if (!Active() || !ConfigLoaded())
        return cwaClass;
    const ParamEntry* a1 = FindConfigClass("CfgVehicles", missionClass);
    const ParamEntry* cwaVehicles = Pars.FindEntry("CfgVehicles");
    const ParamEntry* cwa = cwaVehicles ? cwaVehicles->FindEntry(cwaClass) : nullptr;
    if (!a1 || !cwa)
        return cwaClass;
    const bool man = IsKindOf(a1, "CAManBase") || IsKindOf(a1, "Man");
    // Arma 2 soldiers use their own models and moves (binarised BMTR animations, converted
    // on load). OP_A2_SOLDIERS=0 brings back the CWA soldier's model and moves; the soldier
    // still carries his own weapons.
    static const bool a2Soldiers = [] {
        const char* e = std::getenv("OP_A2_SOLDIERS");
        return !(e && *e == '0');
    }();
    std::string model = StringValue(*a1, "model");
    bool useModel = !(model.empty() || model == "\\" || model.find("bmp.p3d") != std::string::npos);
    if (useModel)
    {
        std::string shape = model;
        if (shape.size() < 4 || Lower(shape.substr(shape.size() - 4)) != ".p3d")
            shape += ".p3d";
        useModel = QIFStreamB::FileExist(shape[0] == '\\' ? shape.c_str() + 1 : shape.c_str());
    }
    // An Arma 2 animal (cow, dog, goat, ...) is a man with its own model and moves; so is an
    // Arma 3 animal that walks (Arma3WalksAsMan), when a CWA man carries it. (A CWA thing
    // carries one that stands still: ResolveVehicleClass.)
    const bool carriedByMan = [&] {
        const ParamEntry* m = cwaVehicles ? cwaVehicles->FindEntry("Man") : nullptr;
        const ParamClass* c = cwa->GetClassInterface();
        const ParamClass* mc = m ? m->GetClassInterface() : nullptr;
        return c && mc && (c == mc || c->IsDerivedFrom(*mc));
    }();
    const bool animal = man && ((Generation() == 2 && IsKindOf(a1, "CAAnimalBase")) ||
                                (Generation() == 3 && carriedByMan && Arma3WalksAsMan(missionClass)));
    const std::string animalMoves = animal ? StringValue(*a1, "moves") : std::string();
    if (animal)
    {
        if (!useModel || animalMoves.empty() || !AnimalMovesImported(animalMoves))
            return cwaClass;
    }
    else if (man && ((Generation() >= 2 && !a2Soldiers) || !MovesImported()))
        useModel = false;
    // Arma 1 soldiers (with their own model and moves) carry their own weapons too: the
    // Arma 1 weapons[] and magazines[], shown with the Arma 1 weapon models (OP_A1_WEAPONS=0
    // keeps the CWA soldier's loadout).
    const bool loadout =
        man && !animal && (Generation() >= 2 || (Generation() == 1 && useModel && Arma1OwnWeapons()));
    // Arma 3 modules (logics: race checkpoints and finish, sectors, ...) keep their own class
    // name on the CWA logic, so typeOf, isKindOf and allMissionObjects find them by it (the
    // karts' race ended at once: no "ModuleObjectiveRaceFinish_F" was ever found).
    const bool module = Generation() == 3 && !man && !useModel && IsKindOf(a1, "Logic");
    // An Arma 1/2 sound source (Sound_Stream, Sound_Frogs, Sound_Alarm ...) has no model: on
    // CWA's sound carrier (its Owl) every one of them played and was listed as the owl. It keeps
    // its own name and its own CfgSFX sound (looked up in the Arma config when CWA has none).
    const std::string ownSound = !man ? StringValue(*a1, "sound") : std::string();
    const bool soundSource = (Generation() == 1 || Generation() == 2) && !ownSound.empty() &&
                             Lower(StringValue(*cwa, "vehicleClass")) == "sounds";
    if (!useModel && !loadout && !module && !soundSource)
        return cwaClass;

    const std::string generated = "A1x_" + std::string(missionClass.Data());
    if (cwaVehicles->FindEntry(generated.c_str()))
        return RString(generated.c_str());

    std::string text = "class CfgVehicles\r\n{\r\n\tclass " + std::string(cwaClass.Data()) + ";\r\n\tclass " +
                       generated + ": " + std::string(cwaClass.Data()) + "\r\n\t{\r\n";
    if (useModel)
        text += "\t\tmodel=\"" + model + "\";\r\n";
    // Which game the class comes from (owner, 2026-11-03: each asset drives and flies as in
    // its own game -- Arma 1, 2 or 3). CWA's own classes and native addons carry none.
    text += "\t\topOrigin=\"arma" + std::to_string(Generation()) + "\";\r\n";
    if (soundSource)
    {
        text += "\t\tsound=";
        QuoteConfigString(text, ownSound.c_str());
        text += ";\r\n";
    }
    // A scope-0 base makes the generated class abstract too: VehicleTypes then builds a
    // plain EntityAIType while NewVehicle still constructs by simulation (a Building on a
    // type that is no BuildingType -- the 0xC0000005 in Building's constructor).
    if (const ParamEntry* scope = cwa->FindEntry("scope"); !scope || (int)*scope < 1)
        text += "\t\tscope=1;\r\n";
    // Arma 1's own name ("$STR_DN_..." resolved against the Arma 1 stringtables first)
    std::string displayName;
    if (const ParamEntry* dn = a1->FindEntry("displayName"); dn && !dn->IsClass() && !dn->IsArray())
        displayName = Arma1Text(dn->GetValueRaw().Data()); // raw: GetValue resolves "$STR" CWA-first
    displayName.erase(std::remove(displayName.begin(), displayName.end(), '"'), displayName.end());
    if (!displayName.empty())
        text += "\t\tdisplayName=\"" + displayName + "\";\r\n";
    // The mission editor lists an Arma 1 or Arma 2 class under its own heading, Arma's own
    // vehicle class name marked with the game ("Autos (Arma 1)", "Cars (Arma2)"), when that
    // game lists it (scope 2); the entry keeps the game's own displayName. Sounds and mines
    // keep the carrier's vehicleClass, which the engine reads for what they are.
    if (Generation() == 1 || Generation() == 2)
    {
        const std::string carrierClass = Lower(StringValue(*cwa, "vehicleClass"));
        const ParamEntry* a1Scope = a1->FindEntry("scope");
        const bool listed = a1Scope && !a1Scope->IsClass() && !a1Scope->IsArray() && (int)*a1Scope == 2;
        std::string a1Class = StringValue(*a1, "vehicleClass");
        if (listed && carrierClass != "sounds" && carrierClass != "mines")
        {
            if (a1Class.empty())
                a1Class = man ? "Men" : "Objects";
            const std::string label = EditorClassLabel(a1Class);
            static std::set<std::string> headings;
            if (headings.insert(label).second)
                LOG_INFO(Mission, "{}: editor heading '{}' (vehicleClass {})", Label(), label, a1Class);
            text += "\t\tvehicleClass=\"" + label + "\";\r\n\t\tscope=2;\r\n";
        }
    }
    if (loadout)
        text += Arma2Loadout(*a1);
    if (man && useModel && !animal)
        text += Arma3Gear(*a1);
    if (animal)
        text += "\t\tweapons[]={};\r\n\t\tmagazines[]={};\r\n";
    // Arma 1 crates and vehicles hand out Arma 1 weapons (OP_A1_WEAPONS=0: CWA's cargo). Arma 3's too: a
    // Box_NATO_Ammo_F came out empty (05.12., tests_a3chk2_f092144). Its items and backpacks (TransportItems,
    // TransportBackpacks) are no engine cargo; the cargo commands read them from the config (GameStateExtA3.cpp).
    int cargoItems = 0;
    if (!man && useModel && ((Generation() == 1 && Arma1OwnWeapons()) || Generation() >= 3))
        text += Arma1Cargo(*a1, cargoItems);
    if (useModel && Generation() >= 2)
    {
        // Arma 2 colours one model several ways through hiddenSelections plus
        // hiddenSelectionsTextures (the LHD deck crew's jerseys and helmets, desert and
        // woodland vehicles). Only selections WITH a texture are carried over: an OFP
        // hidden selection without one is hidden, an Arma 2 one keeps its model texture.
        const ParamEntry* sels = a1->FindEntry("hiddenSelections");
        const ParamEntry* texs = a1->FindEntry("hiddenSelectionsTextures");
        if (sels && sels->IsArray() && texs && texs->IsArray())
        {
            std::string names, textures;
            int n = 0;
            for (int i = 0; i < sels->GetSize() && i < texs->GetSize(); i++)
            {
                const std::string sel = Lower((const char*)(RStringB)(*sels)[i]);
                std::string tex = (const char*)(RStringB)(*texs)[i];
                if (sel.empty() || tex.empty())
                    continue;
                // a texture this install does not have would hide the selection instead
                if (tex[0] != '#' && !QIFStreamB::FileExist(tex[0] == '\\' ? tex.c_str() + 1 : tex.c_str()))
                    continue;
                names += std::string(n ? "," : "") + "\"" + sel + "\"";
                textures += std::string(n ? "," : "") + "\"" + tex + "\"";
                n++;
            }
            // Arma 3: the unit insignia and squad logo show nothing until a script sets one (setObjectTexture,
            // BIS_fnc_setUnitInsignia); without a texture they drew as a black square on every soldier's
            // sleeve. Listed after the textured ones, without a texture of their own, they stay hidden.
            std::string hiddenOnly;
            if (Generation() == 3)
                for (int i = 0; i < sels->GetSize(); i++)
                {
                    const std::string sel = Lower((const char*)(RStringB)(*sels)[i]);
                    const bool noTexture = i >= texs->GetSize() || std::string((const char*)(RStringB)(*texs)[i]).empty();
                    if (noTexture && (sel == "insignia" || sel == "clan" || sel == "clan_sign"))
                        hiddenOnly += ",\"" + sel + "\"";
                }
            if (n > 0)
                text += "\t\thiddenSelections[]={" + names + hiddenOnly + "};\r\n\t\thiddenSelectionsTextures[]={" +
                        textures + "};\r\n";
            else if (!hiddenOnly.empty())
                text += "\t\thiddenSelections[]={" + hiddenOnly.substr(1) + "};\r\n\t\thiddenSelectionsTextures[]={};\r\n";
        }
    }
    if (!man && useModel && Generation() == 1)
    {
        // Its own seats, top speed and fuel (OP_A1_VEHICLE_VALUES=0: the CWA carrier's), as
        // Arma 2 vehicles have: an Arma 1 M113 seats 11, CWA's 8; the HMMWV M2 on JeepMG 3,
        // JeepMG 1. Armour stays CWA's: the rounds are CWA's, and Arma 1
        // armour values against them would change how many hits a vehicle takes.
        static const bool ownValues = [] {
            const char* e = std::getenv("OP_A1_VEHICLE_VALUES");
            return !(e && *e == '0');
        }();
        const std::string sim = Lower(StringValue(*a1, "simulation"));
        const bool vehicle = sim == "car" || sim == "tank" || sim == "helicopter" || sim == "airplane" ||
                             sim == "ship" || sim == "motorcycle";
        if (vehicle && !IsKindOf(a1, "StaticWeapon") &&
            (ownValues || _stricmp(cwaClass.Data(), "JeepMG") == 0))
        {
            for (const char* key : {"maxSpeed", "fuelCapacity", "transportSoldier", "armor"})
            {
                const bool seats = strcmp(key, "transportSoldier") == 0;
                if (!ownValues && !seats)
                    continue;
                // Arma 1 armour only with Arma 1 ammunition (Arma1BallisticsOn).
                if (strcmp(key, "armor") == 0 && !Arma1BallisticsOn())
                    continue;
                const ParamEntry* e = a1->FindEntry(key);
                if (!e || e->IsClass() || e->IsArray())
                    continue;
                const float value = (float)*e;
                if ((value > 0.0f || (value == 0.0f && seats)) && value < (seats ? 64.0f : 1e6f))
                {
                    char line[96];
                    std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, seats ? std::floor(value) : value);
                    text += line;
                }
            }
        }
        if (_stricmp(cwaClass.Data(), "JeepMG") == 0)
        {
            // An armed car moved onto CWA's JeepMG (Arma1ArmedCarCarrier) also keeps its own
            // crew: JeepMG's is SoldierWB, which put West soldiers into an East UAZ (a1vehArm census). Resolved like any mission class, as for Arma 2 vehicles.
            if (const std::string crew = StringValue(*a1, "crew"); !crew.empty())
            {
                const RString resolved = ResolveVehicleClass(RString(crew.c_str()));
                if (const ParamEntry* now = Pars.FindEntry("CfgVehicles");
                    resolved.GetLength() > 0 && now && now->FindEntry(resolved))
                    text += "\t\tcrew=\"" + std::string(resolved.Data()) + "\";\r\n";
            }
        }
        // Its crew sits in its own Arma 1 poses (OP_A1_CREW_ACTIONS=0: the carrier's, mapped to
        // the nearest Arma 1 state -- HMMWV passengers in UAZ_Cargo01 under the car, a1cargo).
        if (vehicle && Arma1CrewActions() && MovesImported())
        {
            std::string summary;
            text += CrewActionsText(*a1, summary);
            if (!summary.empty())
                LOG_INFO(Mission, "{}: '{}' crew poses:{}", Label(), missionClass.Data(), summary);
        }
        // Where its crew boards, its gun and rocket points, rotors, flash, gear and sounds.
        if (vehicle)
            text += VehicleOwnPartsText(*a1, sim, missionClass.Data());
        if (vehicle)
            text += CountermeasuresText(*a1);
        // Its own gunner's weapons, rebuilt on CWA ones: cars, boats, tanks and static weapons
        // on a CWA carrier with a gunner -- the weapons of the first turret that has any (the
        // tank's main turret; a commander's own gun, the M1A1's M2, has no seat in CWA's tank
        // and is left out). Aircraft carry their own (pilot's) weapons and their gunner's.
        bool rebuilt = false;
        const bool air = sim == "helicopter" || sim == "airplane";
        if (Arma1VehicleWeapons() &&
            (sim == "car" || sim == "ship" || sim == "tank" || air || IsKindOf(a1, "StaticWeapon")))
        {
            const ParamEntry* gunner = cwa->FindEntry("hasGunner");
            if (air || (gunner && !gunner->IsClass() && !gunner->IsArray() && (int)*gunner == 1))
            {
                std::string summary;
                const std::string lines = Arma1VehicleWeaponsText(*a1, summary, air);
                if (!lines.empty())
                {
                    text += lines;
                    rebuilt = true;
                }
                if (!summary.empty())
                    LOG_INFO(Mission, "{}: '{}' weapons:{}", Label(), missionClass.Data(), summary);
            }
        }
        // A static without a real weapon (the searchlight) on CWA's static M2 drops the M2; an
        // unarmed aircraft (MH-6, C-130 ...) on an armed CWA one drops its rockets.
        if (!rebuilt && (IsKindOf(a1, "StaticWeapon") || (air && Arma1VehicleWeapons())))
        {
            std::string weapon;
            Arma1MainGunAmmo(*a1, weapon);
            const ParamEntry* cwaWeapons = cwa->FindEntry("weapons");
            if (weapon.empty() && cwaWeapons && cwaWeapons->IsArray() && cwaWeapons->GetSize() > 0)
                text += "\t\tweapons[]={};\r\n\t\tmagazines[]={};\r\n";
        }
    }
    if (!man && useModel && Generation() >= 2)
    {
        // A vehicle with the Arma 2 model: its own speed, armour, fuel and seats, so a
        // Ural is not as fast as the CWA truck behind it and a Black Hawk seats its own
        // cargo. Steering, turrets and weapons stay with the CWA class for now.
        const std::string sim = SimKind(StringValue(*a1, "simulation"));
        if (sim == "car" || sim == "tank" || sim == "helicopter" || sim == "airplane" || sim == "ship" ||
            sim == "motorcycle")
        {
            // Its crew: the Arma 2 crew class (a TK tank is crewed by TK crewmen, not CWA's
            // SoldierECrew), resolved like any mission class.
            if (const std::string crew = StringValue(*a1, "crew"); !crew.empty())
            {
                const RString resolved = ResolveVehicleClass(RString(crew.c_str()));
                if (const ParamEntry* now = Pars.FindEntry("CfgVehicles"); resolved.GetLength() > 0 && now && now->FindEntry(resolved))
                    text += "\t\tcrew=\"" + std::string(resolved.Data()) + "\";\r\n";
            }
            // An unarmed Arma 2 vehicle on an armed CWA one drops the CWA weapons: the C-130J
            // flew on CWA's UH-60 with its Zuni rockets, the fishing boat on the armed BoatW
            // with a Browning (run 19 census). The gunner's seat stays.
            // Where its crew boards, its gun and rocket points, rotors, flash, gear and sounds, as
            // an Arma 1 vehicle has them (OP_A2_VEHICLE_SOUNDS=0: CWA's sounds).
            if (Generation() == 2)
                text += VehicleOwnPartsText(*a1, sim, missionClass.Data());
            // and drives or flies with its own handling values (VehicleHandlingText)
            if (Generation() == 2)
                if (const std::string handling = VehicleHandlingText(*a1, sim, *cwa); !handling.empty())
                {
                    text += handling;
                    std::string flat = handling;
                    for (char& c : flat)
                        if (c == '\r' || c == '\n' || c == '\t')
                            c = ' ';
                    LOG_INFO(Mission, "{}: '{}' handling on {}:{}", Label(), missionClass.Data(), cwaClass.Data(), flat);
                }
            // An armed one fires its own weapons, rebuilt on CWA ones as Arma 1's are
            // (Arma1VehicleWeaponsText: its rounds, rate of fire, muzzle velocity, sound and
            // damage on the CWA weapon of its kind); OP_A2_VEHICLE_WEAPONS=0 keeps the CWA
            // carrier's. Aircraft carry their pilot's and their gunner's weapons. Arma 3 too: the
            // Orca's minigun and DAGR instead of the CWA Mi-17's rockets.
            bool rebuilt = false;
            const bool air = sim == "helicopter" || sim == "airplane";
            if (Generation() >= 2 && Arma1VehicleWeapons() && Arma2VehicleArmed(*a1))
            {
                const ParamEntry* gunner = cwa->FindEntry("hasGunner");
                if (air || (gunner && !gunner->IsClass() && !gunner->IsArray() && (int)*gunner == 1))
                {
                    std::string summary;
                    const std::string lines = Arma1VehicleWeaponsText(*a1, summary, air);
                    if (!lines.empty())
                    {
                        text += lines;
                        rebuilt = true;
                    }
                    if (!summary.empty())
                        LOG_INFO(Mission, "{}: '{}' weapons:{}", Label(), missionClass.Data(), summary);
                }
            }
            if (const ParamEntry* cwaWeapons = cwa->FindEntry("weapons");
                !rebuilt && cwaWeapons && cwaWeapons->IsArray() && cwaWeapons->GetSize() > 0 && !Arma2VehicleArmed(*a1))
                text += "\t\tweapons[]={};\r\n\t\tmagazines[]={};\r\n";
            // its smoke launchers and flare dispensers (CountermeasuresText)
            text += CountermeasuresText(*a1);
            // Arma 3: its own engine (or rotor) instead of the CWA carrier's
            if (Generation() == 3)
                if (const std::string engine = Arma3EngineSound(*a1, sim == "helicopter"); !engine.empty())
                    text += "\t\tsoundEngine[]={\"" + engine + "\",0.5,1};\r\n";
            for (const char* key : {"maxSpeed", "armor", "fuelCapacity", "transportSoldier"})
            {
                const ParamEntry* e = a1->FindEntry(key);
                if (e && !e->IsClass() && !e->IsArray())
                {
                    float value = (float)*e;
                    // Arma 3: a turret the CWA carrier has no seat for (the Ghost Hawk's co-pilot and second
                    // door gunner, firing-from-vehicle seats) puts its crewman in the cargo, so the cargo
                    // gets one seat for each. Without them the Ghost Hawk's four crew took two of its eight
                    // seats and two of the eight-man squad it flies in stayed on the ground
                    // (Showcase_Combined_Arms, 2026-11-23). OP_A3_TURRET_SEATS=0: the class's own value only.
                    static const bool turretSeats = [] {
                        const char* v = std::getenv("OP_A3_TURRET_SEATS");
                        return !(v && *v == '0');
                    }();
                    if (Generation() == 3 && turretSeats && strcmp(key, "transportSoldier") == 0)
                        if (const ParamEntry* turrets = a1->FindEntry("Turrets"); turrets && turrets->IsClass())
                        {
                            std::function<int(const ParamEntry&, int)> count = [&](const ParamEntry& cls, int depth) {
                                int n = 0;
                                for (int i = 0; i < cls.GetEntryCount(); i++)
                                {
                                    const ParamEntry& t = cls.GetEntry(i);
                                    if (!t.IsClass())
                                        continue;
                                    n++;
                                    if (depth < 2)
                                        if (const ParamEntry* sub = t.FindEntry("Turrets"); sub && sub->IsClass())
                                            n += count(*sub, depth + 1);
                                }
                                return n;
                            };
                            const auto has = [&](const char* name) {
                                const ParamEntry* h = cwa->FindEntry(name);
                                return h && !h->IsClass() && !h->IsArray() && (int)*h == 1;
                            };
                            const int seated = (has("hasGunner") ? 1 : 0) + (has("hasCommander") ? 1 : 0);
                            const int extra = count(*turrets, 0) - seated;
                            if (extra > 0)
                            {
                                value += (float)extra;
                                LOG_INFO(Mission, "{}: '{}' cargo {} + {} for turrets the CWA carrier has no seat for",
                                         Label(), missionClass.Data(), (float)*e, extra);
                            }
                        }
                    if ((value > 0.0f || (value == 0.0f && strcmp(key, "transportSoldier") == 0)) && value < 1e6f)
                    {
                        char line[96];
                        std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", key, value);
                        text += line;
                    }
                }
            }
        }
    }
    if (man && useModel && Generation() == 1)
    {
        // Arma 1's own slots (OP_A1_SLOTS=0: CWA's): a rifleman carries 12 magazines and 8
        // pistol magazines, CWA's 10 and 4. Arma 1 counts launcher 4, pistol magazines 16 and
        // items 256 apiece; CWA launcher 16, pistol magazines 32 (seven at most, the eighth
        // in MaskSlotHandGunItemHigh), items 256.
        static const bool ownSlots = [] {
            const char* e = std::getenv("OP_A1_SLOTS");
            return !(e && *e == '0');
        }();
        if (const ParamEntry* ws = ownSlots ? a1->FindEntry("weaponSlots") : nullptr; ws && !ws->IsClass() && !ws->IsArray())
        {
            const int a = (int)*ws;
            if (a > 0)
            {
                const int items = std::min((a >> 8) & 0xF, 15);
                const int pistolMags = std::min((a >> 4) & 0xF, 15);
                const int binocular = (a >> 12) & 0x3;
                int cwa = (a & 1) | (a & 2) | ((a & 4) ? 0x10 : 0) | (items << 8) | (binocular << 12);
                cwa |= (pistolMags >= 8 ? ((pistolMags - 8) << 5) | 0x4 : pistolMags << 5);
                char line[96];
                std::snprintf(line, sizeof(line), "\t\tweaponSlots=%d;\r\n", cwa);
                text += line;
                static std::set<std::string> logged;
                if (logged.insert(Lower(std::string(missionClass.Data()))).second)
                    LOG_INFO(Mission, "{}: '{}' carries Arma 1's slots: {} magazines, {} pistol magazines{}{}",
                             Label(), missionClass.Data(), items, pistolMags, (a & 4) ? ", a launcher" : "",
                             (a & 2) ? ", a pistol" : "");
            }
        }
    }
    if (man && useModel)
    {
        text += animal ? "\t\tmoves=\"A1_" + animalMoves + "\";\r\n" : "\t\tmoves=\"A1_CfgMovesMaleSdr\";\r\n";
        for (const char* key : kManNameKeys)
        {
            const std::string value = StringValue(*a1, key);
            if (!value.empty() || a1->FindEntry(key))
                text += std::string("\t\t") + key + "=\"" + value + "\";\r\n";
        }
        static const char* hits[][3] = {{"HitHead", "hitNameHead", "armorHead"},
                                        {"HitBody", "hitNameBody", "armorBody"},
                                        {"HitHands", "hitNameHands", "armorHands"},
                                        {"HitLegs", "hitNameLegs", "armorLegs"}};
        for (const auto& hit : hits)
        {
            // Arma 2 and 3 keep them in class HitPoints (CAManBase >> HitPoints >> HitHead). Arma 3's man had no zone
            // at all (his model's hit selections are "head", "body", "hands", "legs", not CWA's "hlava" ...), so
            // setHitPointDamage ["HitLegs", 0.8] and every zone hit did nothing (tests_a3chk3_423bdb4, 05.12.).
            const ParamEntry* points = Generation() >= 2 ? a1->FindEntry("HitPoints") : nullptr;
            const ParamEntry* h = points && points->IsClass() ? points->FindEntry(hit[0]) : nullptr;
            if (!h || !h->IsClass())
                h = a1->FindEntry(hit[0]);
            if (h && h->IsClass())
            {
                const std::string name = StringValue(*h, "name");
                if (!name.empty())
                    text += std::string("\t\t") + hit[1] + "=\"" + name + "\";\r\n";
                // Arma 2: each zone's share of the man's armour (HitPoints >> armor, as CWA's
                // armorHead...: CAManBase 0.7/0.8/0.5/0.5). OP_A2_HIT_ARMOR=0 keeps CWA's.
                static const bool a2HitArmor = [] {
                    const char* e = std::getenv("OP_A2_HIT_ARMOR");
                    return !(e && *e == '0');
                }();
                if (const ParamEntry* armor = h->FindEntry("armor");
                    Generation() == 2 && a2HitArmor && armor && !armor->IsClass() && !armor->IsArray() && (float)*armor > 0)
                {
                    char line[64];
                    std::snprintf(line, sizeof(line), "\t\t%s=%g;\r\n", hit[2], (float)*armor);
                    text += line;
                }
            }
        }
        // Skeleton bones the OFP code names in Czech.
        text += "\t\tboneLauncher=\"launcher\";\r\n\t\tboneLeftHand=\"lefthand\";\r\n\t\tboneRightHand=\"righthand\";\r\n";
        // An Arma 2 man is stored facing -z like every Arma/OFP model (toes, eyes and the
        // "pilot" camera point lie at -z), so he keeps CWA's reversed=1 and is turned at
        // load; his moves (BMTR) pose the turned model (ConvertBMTRToRTM, measured with
        // diag30). OP_A2_MAN_XMIRROR=1 brings back the earlier pair: moves read mirrored in
        // x and the man left unturned (reversed=0), which made him his own mirror image --
        // limbs to the front, face to the back, the first-person camera looking out of the
        // back of his head at his backpack.
        static const bool a2ManXMirror = [] {
            const char* e = std::getenv("OP_A2_MAN_XMIRROR");
            return e && *e == '1';
        }();
        if (Generation() == 2 && a2ManXMirror)
            text += "\t\treversed=0;\r\n";
    }
    text += "\t};\r\n};\r\n";
    ImportIntoPars(text, generated.c_str());
    if (!(Pars >> "CfgVehicles").FindEntry(generated.c_str()))
        return cwaClass;
    if (useModel)
        LOG_INFO(Mission, "{}: '{}' uses the Arma 1 model {} on CWA '{}'{}", Label(), missionClass.Data(), model,
                 cwaClass.Data(), animal ? " with its own animal moves" : man ? " with the Arma 1 moves" : "");
    if (cargoItems > 0)
        LOG_INFO(Mission, "{}: '{}' carries its own cargo ({} weapon/magazine entries)", Label(), missionClass.Data(),
                 cargoItems);
    else if (module)
        LOG_INFO(Mission, "{}: module '{}' is a CWA '{}' under its own name", Label(), missionClass.Data(),
                 cwaClass.Data());
    else
        LOG_INFO(Mission, "{}: '{}' is the CWA soldier '{}' with its own weapons", Label(), missionClass.Data(),
                 cwaClass.Data());
    return RString(generated.c_str());
}

namespace
{
bool Arma2FacesOn()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_FACES");
        return !(e && *e == '0');
    }();
    return on;
}

// The Arma 2 class an A1x_ man stands for, when he is drawn with that class's own model.
const ParamEntry* Arma2ManInOwnModel(const char* unitClass, const char* shapeName)
{
    // Arma 3 men too: their faces (CfgFaces >> Man_A3) and heads (CfgHeads) are laid out as Arma 2's;
    // without them every Arma 3 man wore his class's one default head and face
    if (Generation() < 2 || !ConfigLoaded() || !Arma2FacesOn() || !unitClass || !shapeName ||
        _strnicmp(unitClass, "A1x_", 4) != 0)
        return nullptr;
    const ParamEntry* man = FindConfigClass("CfgVehicles", unitClass + 4);
    if (!man || !man->IsClass() || IsKindOf(man, "CAAnimalBase") || IsKindOf(man, "Animal")) // an animal has no face, head or voice
        return nullptr;
    const auto path = [](std::string s) {
        s = Lower(s);
        std::replace(s.begin(), s.end(), '/', '\\');
        while (!s.empty() && s[0] == '\\')
            s.erase(0, 1);
        if (s.size() > 4 && s.compare(s.size() - 4, 4, ".p3d") == 0)
            s.resize(s.size() - 4);
        return s;
    };
    return path(StringValue(*man, "model")) == path(shapeName) ? man : nullptr;
}

// CfgFaces >> <faceType of the man> (Arma 2's default faceType is Man).
const ParamEntry* Arma2FaceType(const ParamEntry& man)
{
    std::string faceType = StringValue(man, "faceType");
    if (faceType.empty())
        faceType = "Man";
    const ParamEntry* faces = FindConfigClass("CfgFaces", faceType.c_str());
    return faces && faces->IsClass() ? faces : nullptr;
}

// A face class usable as a texture ("custom" is a procedural colour, a disabled face is
// the camouflage-paint variant Arma 2 only gives on purpose).
std::string Arma2FaceTextureOf(const ParamEntry& face)
{
    const std::string texture = StringValue(face, "texture");
    return texture.empty() || texture[0] == '#' ? std::string() : texture;
}
} // namespace

RString Arma2FaceTexture(const char* unitClass, const char* shapeName, const char* face)
{
    const ParamEntry* man = Arma2ManInOwnModel(unitClass, shapeName);
    const ParamEntry* faces = man ? Arma2FaceType(*man) : nullptr;
    if (!faces)
        return RString();
    const ParamEntry* f = face && *face ? faces->FindEntry(face) : nullptr;
    if (!f || !f->IsClass() || Arma2FaceTextureOf(*f).empty())
        f = faces->FindEntry("Default");
    if (!f || !f->IsClass())
        return RString();
    return RString(Arma2FaceTextureOf(*f).c_str());
}

std::string Arma2HeadModel(const char* unitClass, const char* shapeName, const char* face)
{
    const ParamEntry* man = Arma2ManInOwnModel(unitClass, shapeName);
    const ParamEntry* faces = man ? Arma2FaceType(*man) : nullptr;
    if (!faces)
        return {};
    const ParamEntry* f = face && *face ? faces->FindEntry(face) : nullptr;
    if (!f || !f->IsClass() || StringValue(*f, "head").empty())
        f = faces->FindEntry("Default");
    const std::string head = f && f->IsClass() ? StringValue(*f, "head") : std::string();
    const ParamEntry* cls = head.empty() ? nullptr : FindConfigClass("CfgHeads", head.c_str());
    return cls && cls->IsClass() ? StringValue(*cls, "model") : std::string();
}

// CfgHeads >> <head> >> Grimaces of an Arma 2 man's face (his identity's face class, else Default)
static const ParamEntry* Arma2HeadGrimaces(const char* unitClass, const char* shapeName, const char* face)
{
    const ParamEntry* man = Arma2ManInOwnModel(unitClass, shapeName);
    const ParamEntry* faces = man ? Arma2FaceType(*man) : nullptr;
    if (!faces)
        return nullptr;
    const ParamEntry* f = face && *face ? faces->FindEntry(face) : nullptr;
    if (!f || !f->IsClass() || StringValue(*f, "head").empty())
        f = faces->FindEntry("Default");
    const std::string head = f && f->IsClass() ? StringValue(*f, "head") : std::string();
    const ParamEntry* cls = head.empty() ? nullptr : FindConfigClass("CfgHeads", head.c_str());
    const ParamEntry* grimaces = cls && cls->IsClass() ? cls->FindEntry("Grimaces") : nullptr;
    return grimaces && grimaces->IsClass() ? grimaces : nullptr;
}

std::string Arma2HeadGrimace(const char* unitClass, const char* shapeName, const char* face, const char* mode)
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_GRIMACES");
        return !(e && *e == '0');
    }();
    if (!on || Generation() != 2 || !mode || !*mode)
        return {};
    const ParamEntry* grimaces = Arma2HeadGrimaces(unitClass, shapeName, face);
    if (!grimaces)
        return {};
    std::string want = std::string(mode) + "Face";
    const ParamEntry* g = grimaces->FindEntry(want.c_str());
    if (!g || !g->IsClass())
        g = grimaces->FindEntry("NeutralFace");
    return g && g->IsClass() ? StringValue(*g, "anim") : std::string();
}

bool Arma3FaceAnimsOn()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A3_FACE_ANIMS");
        return e && *e == '1';
    }();
    return on;
}

std::vector<std::pair<std::string, float>> Arma3HeadFaceAnims(const char* unitClass, const char* shapeName,
                                                              const char* face, const char* mode, bool ai)
{
    // Off by default: played this way the clips smeared the eyes shut (VR close-up, a81e51f, against
    // OP_A3_FACE_ANIMS=0 with open eyes); the clips' bone frames are not yet understood. OP_A3_FACE_ANIMS=1 on.
    std::vector<std::pair<std::string, float>> out;
    if (!Arma3FaceAnimsOn() || Generation() != 3 || !mode || !*mode)
        return out;
    const ParamEntry* grimaces = Arma2HeadGrimaces(unitClass, shapeName, face);
    if (!grimaces)
        return out;
    const std::string want = std::string(mode) + "Face";
    for (const char* cls : {want.c_str(), "NeutralFace"})
    {
        const ParamEntry* g = grimaces->FindEntry(cls);
        if (!g || !g->IsClass())
            continue;
        const ParamEntry* list = g->FindEntry(ai ? "animsAI" : "anims");
        if (!list || !list->IsArray())
            list = g->FindEntry("anims");
        if (list && list->IsArray())
            for (int i = 0; i + 1 < list->GetSize(); i += 2)
            {
                const std::string rtm = (const char*)(RStringB)(*list)[i];
                const float weight = (float)(*list)[i + 1];
                if (!rtm.empty() && weight > 0.0f)
                    out.emplace_back(rtm, weight);
            }
        if (out.empty())
        {
            const std::string anim = StringValue(*g, "anim");
            if (!anim.empty())
                out.emplace_back(anim, 1.0f);
        }
        if (!out.empty())
            break;
    }
    return out;
}

bool Arma2HeadEyelids(const char* unitClass, const char* shapeName, const char* face, float& up, float& down)
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_EYELIDS");
        return !(e && *e == '0');
    }();
    if (!on || Generation() != 2)
        return false;
    const ParamEntry* grimaces = Arma2HeadGrimaces(unitClass, shapeName, face);
    const ParamEntry* eyes = grimaces ? grimaces->FindEntry("Eyes") : nullptr;
    if (!eyes || !eyes->IsClass())
        return false;
    const ParamEntry* u = eyes->FindEntry("eyelidUpStartAngle");
    const ParamEntry* d = eyes->FindEntry("eyelidDownStartAngle");
    if (!u || !d)
        return false;
    up = (float)*u;
    down = (float)*d;
    return true;
}

std::vector<std::string> Arma2HeadVisemes(const char* unitClass, const char* shapeName, const char* face)
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_VISEMES");
        return !(e && *e == '0');
    }();
    std::vector<std::string> out;
    // Arma 3's heads carry the same Lipsync class; its visemes pose the face like the face clips (Arma3FaceAnimsOn)
    if (!on || (Generation() != 2 && !(Generation() == 3 && Arma3FaceAnimsOn())))
        return out;
    const ParamEntry* grimaces = Arma2HeadGrimaces(unitClass, shapeName, face);
    const ParamEntry* lips = grimaces ? grimaces->FindEntry("Lipsync") : nullptr;
    const ParamEntry* vizem = lips && lips->IsClass() ? lips->FindEntry("vizem") : nullptr;
    if (!vizem || !vizem->IsArray())
        return out;
    for (int i = 0; i < vizem->GetSize(); i++)
        out.push_back((const char*)(RStringB)(*vizem)[i]);
    return out;
}

std::vector<std::pair<std::string, float>> Arma2LipMask()
{
    std::vector<std::pair<std::string, float>> out;
    if ((Generation() != 2 && Generation() != 3) || !Active() || !ConfigLoaded())
        return out;
    const ParamEntry* cls = Arma1Pars().FindEntry(Generation() == 3 ? "LipMask_A3" : "LipMask");
    const ParamEntry* mask = cls && cls->IsClass() ? cls->FindEntry("mask") : nullptr;
    if (!mask || !mask->IsArray())
        return out;
    for (int i = 0; i + 1 < mask->GetSize(); i += 2)
        out.emplace_back(Lower((const char*)(RStringB)(*mask)[i]), (float)(*mask)[i + 1]);
    return out;
}

std::string Arma2BackpackModel(const char* unitClass, const char* shapeName)
{
    const ParamEntry* man = Arma2ManInOwnModel(unitClass, shapeName);
    if (!man)
        return {};
    const std::string backpack = StringValue(*man, "backpack");
    if (backpack.empty())
        return {};
    const ParamEntry* cls = FindConfigClass("CfgVehicles", backpack.c_str());
    const std::string model = cls && cls->IsClass() ? StringValue(*cls, "model") : std::string();
    LOG_INFO(Mission, "{}: '{}' carries backpack '{}' ({})", Label(), unitClass, backpack,
             model.empty() ? "no model" : model);
    return model;
}

static bool Arma2GlassesOn()
{
    static const bool on = [] {
        const char* e = std::getenv("OP_A2_GLASSES");
        return !(e && *e == '0');
    }();
    return on && Generation() == 2;
}

std::string Arma2GlassesModel(const char* unitClass, const char* shapeName, const char* glasses)
{
    if (!Arma2GlassesOn() || !glasses || !*glasses || !Arma2ManInOwnModel(unitClass, shapeName))
        return {};
    const ParamEntry* cls = FindConfigClass("CfgGlasses", glasses);
    return cls && cls->IsClass() ? StringValue(*cls, "model") : std::string();
}

RString Arma2RandomGlasses(const char* unitClass, const char* shapeName, uint32_t seed)
{
    const ParamEntry* man = Arma2GlassesOn() ? Arma2ManInOwnModel(unitClass, shapeName) : nullptr;
    const ParamEntry* all = man ? Arma1Pars().FindEntry("CfgGlasses") : nullptr;
    if (!all || !all->IsClass())
        return RString();
    struct Choice
    {
        std::vector<std::pair<std::string, int>> glasses; // class, weight
        int total = 0;
    };
    static std::map<std::string, Choice> cache;
    Choice& choice = cache[Lower(unitClass)];
    if (choice.total == 0)
    {
        std::set<std::string> wanted;
        if (const ParamEntry* types = man->FindEntry("identityTypes"); types && types->IsArray())
            for (int i = 0; i < types->GetSize(); i++)
                wanted.insert(Lower((const char*)(RStringB)(*types)[i]));
        for (int i = 0; i < all->GetEntryCount(); i++)
        {
            const ParamEntry& g = all->GetEntry(i);
            if (!g.IsClass())
                continue;
            const ParamEntry* types = g.FindEntry("identityTypes");
            int weight = 0;
            for (int j = 0; types && types->IsArray() && j + 1 < types->GetSize(); j += 2)
                if (wanted.count(Lower((const char*)(RStringB)(*types)[j])))
                    weight += std::max(0, (int)(*types)[j + 1]);
            if (weight > 0)
            {
                choice.glasses.emplace_back((const char*)g.GetName(), weight);
                choice.total += weight;
            }
        }
        std::string list;
        for (const auto& [name, w] : choice.glasses)
            list += " " + name + "=" + std::to_string(w);
        LOG_INFO(Mission, "{}: '{}' wears Arma 2 glasses by weight:{}", Label(), unitClass + 4,
                 list.empty() ? std::string(" none") : list);
        if (choice.total == 0)
            choice.total = -1; // remembered: none of his kind
    }
    if (choice.total <= 0)
        return RString();
    int pick = static_cast<int>(seed % static_cast<uint32_t>(choice.total));
    for (const auto& [name, w] : choice.glasses)
    {
        if (pick < w)
            return RString(name.c_str());
        pick -= w;
    }
    return RString();
}

RString Arma2RandomFace(const char* unitClass, const char* shapeName, uint32_t seed)
{
    const ParamEntry* man = Arma2ManInOwnModel(unitClass, shapeName);
    const ParamEntry* faces = man ? Arma2FaceType(*man) : nullptr;
    if (!faces)
        return RString();
    // the faces his class allows, by class (Arma 2 picks among them for every man it makes)
    static std::map<std::string, std::vector<std::string>> cache;
    std::vector<std::string>& choice = cache[Lower(unitClass)];
    if (choice.empty())
    {
        std::set<std::string> wanted;
        if (const ParamEntry* types = man->FindEntry("identityTypes"); types && types->IsArray())
            for (int i = 0; i < types->GetSize(); i++)
                wanted.insert(Lower((const char*)(RStringB)(*types)[i]));
        std::vector<std::string> matching, any;
        std::set<std::string> seen;
        const ParamEntry* root = Arma1Pars().FindEntry("CfgFaces");
        const ParamEntry* faceType = faces;
        for (int depth = 0; faceType && depth < 8; depth++) // the faceType and its bases
        {
            for (int i = 0; i < faceType->GetEntryCount(); i++)
            {
                const ParamEntry& f = faceType->GetEntry(i);
                const std::string name = (const char*)f.GetName();
                if (!f.IsClass() || !seen.insert(Lower(name)).second || Arma2FaceTextureOf(f).empty())
                    continue;
                if (const ParamEntry* off = f.FindEntry("disabled");
                    off && !off->IsClass() && !off->IsArray() && (int)*off != 0)
                    continue;
                any.push_back(name);
                if (const ParamEntry* types = f.FindEntry("identityTypes"); types && types->IsArray())
                    for (int j = 0; j < types->GetSize(); j++)
                        if (wanted.count(Lower((const char*)(RStringB)(*types)[j])))
                        {
                            matching.push_back(name);
                            break;
                        }
            }
            const ParamClass* c = faceType->GetClassInterface();
            const char* base = c ? c->GetBaseName() : nullptr;
            faceType = base && root ? root->FindEntry(base) : nullptr;
        }
        choice = !matching.empty() ? matching : any;
        LOG_INFO(Mission, "{}: '{}' wears faces of '{}': {} match its identityTypes, {} in all", Label(),
                 unitClass + 4, (const char*)faces->GetName(), matching.size(), any.size());
        if (choice.empty())
            choice.push_back(std::string()); // remembered: nothing to choose from
    }
    const std::string& face = choice[seed % choice.size()];
    return RString(face.c_str());
}

// ---- Arma 2 voices -------------------------------------------------------------------
// Arma 2 gives every man a voice of his kind: CfgVoice classes (Male01EN, Male03TK, ...)
// whose identityTypes meet his class's, each speaking from its own directories through its
// protocol's Words (RadioProtocol_EP1_EN >> Words >> Zero[] = {"DEFAULT\numbers\Zero.ogg"}).

const ParamEntry* Arma2VoiceClass(const char* speaker)
{
    // Arma 3 keeps Arma 2's voices: CfgVoice directories and a radio protocol's Words
    if (Generation() < 2 || !ConfigLoaded() || !speaker || !*speaker)
        return nullptr;
    const ParamEntry* voice = FindConfigClass("CfgVoice", speaker);
    if (!voice || !voice->IsClass())
        return nullptr;
    const ParamEntry* dirs = voice->FindEntry("directories");
    return dirs && dirs->IsArray() && dirs->GetSize() > 0 ? voice : nullptr;
}

const ParamEntry* Arma2VoiceWords(const ParamEntry& voice)
{
    const std::string protocol = StringValue(voice, "protocol");
    const ParamEntry* cls = protocol.empty() ? nullptr : Arma1Pars().FindEntry(protocol.c_str());
    const ParamEntry* words = cls && cls->IsClass() ? cls->FindEntry("Words") : nullptr;
    return words && words->IsClass() ? words : nullptr;
}

RString Arma2RandomSpeaker(const char* unitClass, const char* shapeName, uint32_t seed)
{
    if (Generation() < 2 || !unitClass)
        return RString();
    const ParamEntry* man = Arma2ManInOwnModel(unitClass, shapeName);
    const ParamEntry* voices = man ? Arma1Pars().FindEntry("CfgVoice") : nullptr;
    if (!voices || !voices->IsClass())
        return RString();
    static std::map<std::string, std::vector<std::string>> cache;
    std::vector<std::string>& choice = cache[Lower(unitClass)];
    if (choice.empty())
    {
        std::set<std::string> wanted;
        if (const ParamEntry* types = man->FindEntry("identityTypes"); types && types->IsArray())
            for (int i = 0; i < types->GetSize(); i++)
                wanted.insert(Lower((const char*)(RStringB)(*types)[i]));
        for (int i = 0; i < voices->GetEntryCount(); i++)
        {
            const ParamEntry& v = voices->GetEntry(i);
            if (!v.IsClass() || !Arma2VoiceClass(v.GetName()))
                continue;
            if (const ParamEntry* scope = v.FindEntry("scope"); scope && !scope->IsClass() && !scope->IsArray() &&
                                                                 (int)*scope < 1)
                continue;
            if (const ParamEntry* types = v.FindEntry("identityTypes"); types && types->IsArray())
                for (int j = 0; j < types->GetSize(); j++)
                    if (wanted.count(Lower((const char*)(RStringB)(*types)[j])))
                    {
                        choice.push_back((const char*)v.GetName());
                        break;
                    }
        }
        LOG_INFO(Mission, "{}: '{}' speaks with {} Arma 2 voice(s) of its identityTypes", Label(), unitClass,
                 choice.size());
        if (choice.empty())
            choice.push_back(std::string()); // remembered: none of his kind
    }
    return RString(choice[seed % choice.size()].c_str());
}

const char* Arma2RadioWord(const char* cwaPath)
{
    // CWA's radio says a word by its file under the speaker's directory (CfgVoice >> Words
    // >> id[0]); this is the word of Arma 2's radio protocol that says the same thing.
    static const std::map<std::string, const char*> words = [] {
        std::map<std::string, const char*> m;
        static const char* const same[] = {
            "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
            "twelve", "all", "alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf", "hotel", "india",
            "juliet", "kilo", "lima", "mike", "november", "oscar", "papa", "quebec", "romeo", "sierra", "tango",
            "uniform", "victor", "whiskey", "xray", "yankee", "zulu", "north", "northeast", "east", "southeast",
            "south", "southwest", "west", "northwest", "enemy", "friendly", "civilian", "resistance", "unknown",
            "heat", "mgun", "sabot"};
        for (const char* w : same)
            m[w] = w;
        for (const char* dir : {"numbers\\", "alphabet\\", "direction\\", "people\\", "weapons\\"})
            for (const char* w : same)
                m[std::string(dir) + w] = w;
        const std::pair<const char*, const char*> table[] = {
            {"team\\teamblue", "blueTeam"}, {"team\\teamgreen", "greenTeam"}, {"team\\teamred", "redTeam"},
            {"team\\teamwhite", "whiteTeam"}, {"team\\teamyellow", "yellowTeam"},
            {"distance\\50", "dist50"}, {"distance\\100", "dist100"}, {"distance\\200", "dist200"},
            {"distance\\500", "dist500"}, {"distance\\1000", "dist1000"}, {"distance\\2000", "dist2000"},
            {"distance\\far", "far"},
            {"clockfacing\\1oclock", "at1"}, {"clockfacing\\2oclock", "at2"}, {"clockfacing\\3oclock", "at3"},
            {"clockfacing\\4oclock", "at4"}, {"clockfacing\\5oclock", "at5"}, {"clockfacing\\6oclock", "at6"},
            {"clockfacing\\7oclock", "at7"}, {"clockfacing\\8oclock", "at8"}, {"clockfacing\\9oclock", "at9"},
            {"clockfacing\\10oclock", "at10"}, {"clockfacing\\11oclock", "at11"}, {"clockfacing\\12oclock", "at12"},
            {"objects\\building", "obj_building"}, {"objects\\bunker", "obj_bunker"}, {"objects\\bush", "obj_bush"},
            {"objects\\bushes", "obj_bushes"}, {"objects\\chapel", "obj_church"}, {"objects\\church", "obj_church"},
            {"objects\\cross", "obj_cross"}, {"objects\\depot", "obj_building"}, {"objects\\forest", "obj_forest"},
            {"objects\\fuelstation", "obj_building"}, {"objects\\helipad", "obj_object"},
            {"objects\\hospital", "obj_building"}, {"objects\\house", "obj_house"}, {"objects\\houses", "obj_houses"},
            {"objects\\object", "obj_object"}, {"objects\\repairdepot", "obj_building"}, {"objects\\rock", "obj_rock"},
            {"objects\\tree", "obj_tree"}, {"objects\\trees", "obj_trees"},
            {"vehicles\\abrams", "veh_tank"}, {"vehicles\\ambulance", "veh_car"}, {"vehicles\\apc", "veh_TrackedAPC"},
            {"vehicles\\atsoldier", "veh_launcherSoldier"}, {"vehicles\\bear", "veh_tank"},
            {"vehicles\\blackhawk", "veh_transportHelicopter"}, {"vehicles\\blackop", "veh_SpecialForce"},
            {"vehicles\\bmp", "veh_TrackedAPC"}, {"vehicles\\boat", "veh_ship"}, {"vehicles\\car", "veh_car"},
            {"vehicles\\chopper", "veh_helicopter"}, {"vehicles\\cobra", "veh_gunship"}, {"vehicles\\crew", "veh_crew"},
            {"vehicles\\hind", "veh_gunship"}, {"vehicles\\jeep", "veh_car"}, {"vehicles\\m113", "veh_TrackedAPC"},
            {"vehicles\\m60", "veh_tank"}, {"vehicles\\machinegunner", "veh_MGunner"}, {"vehicles\\man", "veh_man"},
            {"vehicles\\medic2", "veh_Medic"}, {"vehicles\\mi17", "veh_transportHelicopter"},
            {"vehicles\\officer", "veh_officer"}, {"vehicles\\plane", "veh_airplane"},
            {"vehicles\\scudlauncher", "veh_truck"}, {"vehicles\\shilka", "veh_tank"}, {"vehicles\\ship", "veh_ship"},
            {"vehicles\\sniper", "veh_Sniper"}, {"vehicles\\soldier", "veh_soldier"},
            {"vehicles\\spetznatz", "veh_SpecialForce"}, {"vehicles\\t55", "veh_tank"}, {"vehicles\\t72", "veh_tank"},
            {"vehicles\\t80", "veh_tank"}, {"vehicles\\tank", "veh_tank"}, {"vehicles\\thunderbolt", "veh_attackAirplane"},
            {"vehicles\\tractor", "veh_tractor"}, {"vehicles\\truck", "veh_truck"}, {"vehicles\\uaz", "veh_car"},
            {"vehicles\\vehicle", "veh_vehicle"},
            {"static\\loop", "loop"}, {"static\\over01", "micOut1"}, {"static\\over02", "micOut2"},
            {"static\\over03", "micOut3"}, {"mic_out1", "micOut1"}, {"beep", "xmit"}, {"empty01sec", "pause"},
            {"advance", "Advance"}, {"ammolow", "RunningOutOfAmmoE"}, {"are", "Are"}, {"at", "At"},
            {"atease", "AtEase"}, {"attack", "Attack"}, {"attacking", "EngagingE"}, {"board", "Board"},
            {"boardin", "Board"}, {"cannotfire", "CannotFire"}, {"cantgetthere", "ICantGetThere"},
            {"careless", "Relax"}, {"ceasefire", "CeaseFire"}, {"clear", "Clear"}, {"contact", "Contact"},
            {"damn", "DamnE"}, {"danger", "DangerE"}, {"disembark", "Disembark"}, {"disengage", "Disengage"},
            {"dontfire", "DoNotFireE"}, {"driver", "Driver"}, {"engage", "EngageE"}, {"engageatwill", "EngageAtWill"},
            {"engaging", "EngagingE"}, {"fallbackintoformation", "FallBackE"}, {"fast", "Fast"}, {"fire", "Fire"},
            {"fireat", "FireAt"}, {"fireatwill", "FireAtWill"}, {"flankleft", "FlankLeft"}, {"flankright", "FlankRight"},
            {"follow", "Follow"}, {"formcolumn", "FormationColumn"}, {"formechelonleft", "FormationEchelonLeft"},
            {"formechelonright", "FormationEchelonRight"}, {"formline", "FormationLine"},
            {"formstaggeredcolumn", "FormationStaggeredColumn"}, {"formvee", "FormationVee"},
            {"formwedge", "FormationWedge"}, {"forward", "Forward"}, {"fuellow", "ImRunningOutOfFuel"},
            {"getdown", "GetDown"}, {"getin", "GetIn"}, {"getout", "Dismount"}, {"gogogo", "GoGoGoE"},
            {"goprone", "GoProne"}, {"goto", "GoTo"}, {"gunner", "Gunner"}, {"halt", "Halt"}, {"healat", "HealAt"},
            {"hitthedirt", "HitTheDirt"}, {"holdfire", "HoldFire"}, {"holdyourfire", "HoldFireE"},
            {"iamonhim", "ImOnHim"}, {"injured", "WoundedE"}, {"is", "Is"}, {"isayagain", "SayAgain"},
            {"left", "Left"}, {"isdown", "IsDownE"}, {"ishistory", "IsDownE"}, {"ivegothim", "IveGotHimE"},
            {"keepformation", "MaintainFormation"}, {"keeplow", "StayCrouched"}, {"medic", "CorpsmanE"},
            {"moveto", "MoveTo"}, {"movingon", "OnTheWay"}, {"needammo", "RequestingUrgentResupplyAt"},
            {"needfuel", "WereRunningOnFumesNeedRefuelAt"}, {"needmedicat", "WeNeedMedicalAssistanceAt"},
            {"needrepairs", "RequestingRepairTeamAt"}, {"negative", "Negative"}, {"notarget", "NoTarget"},
            {"ohno", "GoddamnE"}, {"ontheway", "OnTheWay"}, {"out", "Out1"}, {"outofammo", "OutOfAmmoE"},
            {"outoffuel", "ImOutOfFuelE"}, {"over", "Over1"}, {"pilot", "Pilot"}, {"position", "position"},
            {"ready", "Ready"}, {"readytofire", "ReadyToFire"}, {"rearmat", "RearmAt"}, {"refuelat", "RefuelAt"},
            {"repairat", "RepairAt"}, {"repeat", "RepeatLast"}, {"reportstatus", "ReportStatus"},
            {"returntoformation", "ReturnToFormationE"}, {"reverse", "Reverse"}, {"right", "Right"},
            {"roger", "Roger"}, {"scanhorizon", "ScanHorizon"}, {"slow", "Slow"}, {"standup", "StandUp"},
            {"statusred", "StatusRedE"}, {"stayalert", "StayAlert"}, {"stayback", "StayBack"},
            {"stealth", "Stealth"}, {"support", "Support"}, {"supportat", "SupportAt"},
            {"supportdone", "SupportComplete"}, {"supporting", "Supporting"}, {"takecover", "TakeCoverE"},
            {"takingcommand", "ImTakingCommand"}, {"tankcommander", "Commander"}, {"target", "Target"},
            {"thisis", "ThisIs"}, {"underfire", "UnderFireE"}, {"waitforme", "WaitForMe"}, {"waiting", "Waiting"},
            {"watch", "Watch"}, {"weaponsfree", "WeaponsFree"}, {"whereareyou", "WhereAreYouQ"},
        };
        for (const auto& [cwa, a2] : table)
            m[cwa] = a2;
        return m;
    }();
    if (!cwaPath)
        return nullptr;
    std::string key = Lower(cwaPath);
    std::replace(key.begin(), key.end(), '/', '\\');
    while (!key.empty() && key[0] == '\\')
        key.erase(0, 1);
    if (key.size() > 4 && (key.compare(key.size() - 4, 4, ".wss") == 0 || key.compare(key.size() - 4, 4, ".ogg") == 0))
        key.resize(key.size() - 4);
    const auto it = words.find(key);
    return it == words.end() ? nullptr : it->second;
}

float Arma2VoicePitch(uint32_t seed)
{
    const ParamEntry* voices = Arma1Pars().FindEntry("CfgVoice");
    const ParamEntry* variants = voices && voices->IsClass() ? voices->FindEntry("variants") : nullptr;
    if (!variants || !variants->IsArray() || variants->GetSize() == 0)
        return 1.0f;
    return (float)(*variants)[seed % variants->GetSize()];
}
} // namespace Poseidon::Arma1Compat
