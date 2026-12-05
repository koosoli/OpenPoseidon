// SPDX-License-Identifier: GPL-3.0-or-later
//
// ARMA-WORLD-CFG: see ArmaWorldConfig.hpp.
#include <Poseidon/Game/Compat/ArmaWorldConfig.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace Poseidon::Arma1Compat
{
namespace
{
std::string LowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

template <class Dst> void AddItem(Dst& dst, const IParamArrayValue& v)
{
    if (v.IsArrayValue())
    {
        IParamArrayValue* sub = dst.AddArrayValue();
        if (!sub)
            return;
        for (int i = 0; i < v.GetItemCount(); i++)
            if (const IParamArrayValue* item = v.GetItem(i))
                AddItem(*sub, *item);
    }
    else if (v.IsTextValue())
        dst.AddValue(v.GetValueRaw());
    else if (v.IsIntValue())
        dst.AddValue(v.GetInt());
    else
        dst.AddValue(v.GetFloat());
}

void CopyEntry(ParamClass& dst, const ParamEntry& e);

// `src` with its inheritance flattened: the base's entries first, each derived class's after.
void CopyClassFlat(ParamClass& dst, const ParamEntry& src)
{
    std::vector<const ParamClass*> chain;
    for (const ParamClass* c = src.GetClassInterface(); c && chain.size() < 32; c = c->GetBase())
        chain.push_back(c);
    for (auto it = chain.rbegin(); it != chain.rend(); ++it)
        for (int i = 0; i < (*it)->GetEntryCount(); i++)
            CopyEntry(dst, (*it)->GetEntry(i));
}

void CopyEntry(ParamClass& dst, const ParamEntry& e)
{
    const RStringB name = e.GetName();
    dst.Delete(name);
    if (e.IsClass())
    {
        if (ParamClass* c = dst.AddClass(name))
        {
            c->SetBase(nullptr);
            CopyClassFlat(*c, e);
        }
    }
    else if (e.IsArray())
    {
        if (ParamEntry* a = dst.AddArray(name))
            for (int i = 0; i < e.GetSize(); i++)
                AddItem(*a, e[i]);
    }
    else if (e.IsTextValue())
        dst.Add(name, e.GetValueRaw());
    else if (e.IsIntValue())
        dst.Add(name, e.GetInt());
    else
        dst.Add(name, static_cast<float>(e));
}

std::string Text(const ParamEntry* e)
{
    if (!e || e->IsClass() || e->IsArray())
        return {};
    return (const char*)e->GetValueRaw();
}

// The label a map shows: the stringtable's text when a mounted table has the key, else the
// location's class name with its underscores as spaces ("Agia_Marina" -> "Agia Marina").
std::string PlaceName(const ParamEntry& location)
{
    const std::string raw = Text(location.FindEntry("name"));
    if (raw.empty())
        return {};
    if (raw[0] != '$' && raw[0] != '@')
        return raw;
    const char* key = raw.c_str() + 1;
    const RString text = LocalizeArma1String(key);
    if (text.GetLength() > 0 && strncmp(text.Data(), "!!!", 3) != 0 && _stricmp(text.Data(), key) != 0 &&
        _stricmp(text.Data(), raw.c_str()) != 0)
        return text.Data();
    std::string fallback = (const char*)location.GetName();
    std::replace(fallback.begin(), fallback.end(), '_', ' ');
    // Arma 2 class names carry the location kind ("city_FeeruzAbad", "vill_Kakaru"): not part of the name
    for (const char* kind : {"city ", "vill ", "village ", "local ", "loc ", "mil ", "hill ", "marine "})
    {
        const size_t n = std::strlen(kind);
        if (fallback.size() > n && _strnicmp(fallback.c_str(), kind, n) == 0)
        {
            fallback.erase(0, n);
            break;
        }
    }
    while (!fallback.empty() && fallback.front() == ' ')
        fallback.erase(0, 1);
    if (!fallback.empty())
        fallback[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(fallback[0])));
    // a trailing index ("Village1") is not part of a name
    while (!fallback.empty() && std::isdigit(static_cast<unsigned char>(fallback.back())))
        fallback.pop_back();
    while (!fallback.empty() && fallback.back() == ' ')
        fallback.pop_back();
    return fallback;
}

// Map labels: the named places. Flat areas, strongpoints, city centres and vegetation zones are
// locations for scripts (they stay readable through the Arma config), not labels.
bool IsLabelType(const std::string& type)
{
    const std::string t = LowerCopy(type);
    if (t.empty())
        return true;
    for (const char* skip : {"flatarea", "strongpoint", "citycenter", "vegetation", "safetyzone", "civildefense",
                             "culturalproperty", "invisible", "area"})
        if (t.rfind(skip, 0) == 0)
            return false;
    return true;
}

ParamClass* FreshClass(ParamClass& dst, const char* name)
{
    dst.Delete(name);
    ParamClass* c = dst.AddClass(name);
    if (c)
    {
        c->SetBase(nullptr);
        c->Clear();
    }
    return c;
}

std::string SubstitutedWrp;
} // namespace

bool WorldConfigEnabled()
{
    static const bool on = []
    {
        const char* e = std::getenv("OP_ARMA_WORLD_CFG");
        return !(e && e[0] == '0');
    }();
    return on;
}

bool EnvSoundsEnabled()
{
    static const bool on = []
    {
        const char* e = std::getenv("OP_ARMA_ENV_SOUNDS");
        return !(e && e[0] == '0');
    }();
    return on;
}

WorldConfigApplied ApplyArmaWorldEntries(ParamClass& dst, const ParamEntry& src, bool envSounds)
{
    WorldConfigApplied out;
    if (!src.IsClass())
        return out;
    // Write into `dst` itself: ParamClass::Add would otherwise find an inherited entry and
    // overwrite it in Eden (or the mission island's class) for every world.
    const ParamClass* base = dst.GetBase();
    const ParamAccessMode access = dst.GetAccessMode();
    dst.SetBase(nullptr);
    dst.SetAccessMode(PAReadAndWrite);

    if (const ParamEntry* names = src.FindEntry("Names"); names && names->IsClass())
    {
        if (ParamClass* labels = FreshClass(dst, "Names"))
        {
            for (int i = 0; i < names->GetEntryCount(); i++)
            {
                const ParamEntry& loc = names->GetEntry(i);
                const ParamEntry* pos = loc.IsClass() ? loc.FindEntry("position") : nullptr;
                const std::string type = loc.IsClass() ? Text(loc.FindEntry("type")) : std::string();
                const std::string text = loc.IsClass() ? PlaceName(loc) : std::string();
                if (!pos || !pos->IsArray() || pos->GetSize() < 2 || text.empty() || !IsLabelType(type))
                {
                    ++out.namesSkipped;
                    continue;
                }
                ParamClass* label = labels->AddClass(loc.GetName());
                if (!label)
                    continue;
                label->SetBase(nullptr);
                label->Add("name", RString(text.c_str()));
                label->Add("type", RString(type.c_str()));
                if (ParamEntry* p = label->AddArray("position"))
                {
                    p->AddValue(static_cast<float>((*pos)[0]));
                    p->AddValue(static_cast<float>((*pos)[1]));
                }
                for (const char* k : {"radiusA", "radiusB", "angle"})
                    if (const ParamEntry* v = loc.FindEntry(k); v && !v->IsClass() && !v->IsArray())
                        label->Add(k, static_cast<float>(*v));
                ++out.names;
            }
        }
    }

    if (const ParamEntry* grid = src.FindEntry("Grid"); grid && grid->IsClass())
    {
        CopyEntry(dst, *grid);
        out.grid = true;
    }

    if (const ParamEntry* ils = src.FindEntry("ilsPosition"); ils && ils->IsArray() && ils->GetSize() >= 2)
    {
        out.ils = true;
        for (const char* k : {"ilsPosition", "ilsDirection", "ilsTaxiIn", "ilsTaxiOff", "airportName"})
        {
            if (const ParamEntry* e = src.FindEntry(k))
                CopyEntry(dst, *e);
            else if (std::strcmp(k, "ilsTaxiIn") == 0 || std::strcmp(k, "ilsTaxiOff") == 0)
            {
                // the world has no taxi path: Everon's must not stand in for it
                dst.Delete(k);
                dst.AddArray(k);
            }
        }
        if (ParamClass* secondary = FreshClass(dst, "SecondaryAirports"))
            if (const ParamEntry* s = src.FindEntry("SecondaryAirports"); s && s->IsClass())
            {
                CopyClassFlat(*secondary, *s);
                for (int i = 0; i < secondary->GetEntryCount(); i++)
                    out.secondaryAirports += secondary->GetEntry(i).IsClass() ? 1 : 0;
            }
    }

    for (const char* k : {"centerPosition", "seagullPos", "startTime", "startDate", "startWeather", "startFog",
                          "forecastWeather", "forecastFog"})
        if (const ParamEntry* e = src.FindEntry(k))
        {
            CopyEntry(dst, *e);
            out.startTime = out.startTime || std::strcmp(k, "startTime") == 0;
        }

    if (envSounds && Active())
    {
        if (const ParamEntry* env = src.FindEntry("EnvSounds"); env && env->IsClass())
        {
            ParamClass* own = nullptr;
            for (const char* slot : {"Sea", "Trees", "Meadows", "Hills", "Rain"})
            {
                const ParamEntry* s = env->FindEntry(slot);
                if (!s || !s->IsClass())
                    continue;
                for (const char* key : {"sound", "soundNight"})
                {
                    const ParamEntry* snd = s->FindEntry(key);
                    if (!snd || !snd->IsArray() || snd->GetSize() < 3)
                        continue;
                    const RString file = FindArmaSoundFile((const char*)(*snd)[0].GetValueRaw());
                    if (file.GetLength() == 0)
                        continue;
                    if (!own)
                    {
                        // start from the class the engine reads now (CWA's loops), then replace the
                        // slots the world's own archives can play
                        const ParamEntry* current = base ? base->FindEntry("EnvSounds") : nullptr;
                        dst.Delete("EnvSounds");
                        own = dst.AddClass("EnvSounds");
                        if (!own)
                            break;
                        own->SetBase(nullptr);
                        if (current && current->IsClass())
                            CopyClassFlat(*own, *current);
                    }
                    ParamEntry* slotCls = own->FindEntryNoInheritance(slot);
                    if (!slotCls || !slotCls->IsClass())
                        slotCls = own->AddClass(slot);
                    ParamClass* sc = slotCls ? slotCls->GetClassInterface() : nullptr;
                    if (!sc)
                        continue;
                    sc->Delete(key);
                    if (ParamEntry* a = sc->AddArray(key))
                    {
                        a->AddValue(RStringB(file));
                        a->AddValue(static_cast<float>((*snd)[1]));
                        a->AddValue(static_cast<float>((*snd)[2]));
                        ++out.envSounds;
                    }
                }
            }
        }
    }

    dst.SetAccessMode(access);
    dst.SetBase(base);
    return out;
}

void NoteSubstitutedWorldFile(const char* wrpPath)
{
    SubstitutedWrp = wrpPath ? wrpPath : "";
}

void ApplySubstitutedWorldConfig(const char* worldClass)
{
    const std::string wrp = SubstitutedWrp;
    SubstitutedWrp.clear();
    if (wrp.empty() || !worldClass || !*worldClass || !WorldConfigEnabled())
        return;
    ParamEntry* worlds = Pars.FindEntry("CfgWorlds");
    ParamEntry* target = worlds ? worlds->FindEntryNoInheritance(worldClass) : nullptr;
    ParamClass* dst = target ? target->GetClassInterface() : nullptr;
    if (!dst)
        return;
    // the world's own config.bin: in the same archive folder as the .wrp (map_stratis.pbo,
    // takistan.pbo), or in the same directory when the world was extracted to disk
    std::string dir = wrp;
    std::replace(dir.begin(), dir.end(), '/', '\\');
    const size_t slash = dir.rfind('\\');
    std::string stem = slash == std::string::npos ? dir : dir.substr(slash + 1);
    dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
    if (const size_t dot = stem.rfind('.'); dot != std::string::npos)
        stem.erase(dot);
    stem = LowerCopy(stem);
    const std::string configPath = dir + "config.bin";
    if (!QIFStreamB::FileExist(configPath.c_str()))
    {
        LOG_INFO(World, "ARMA-WORLD-CFG: no {} beside the world; '{}' keeps its own map data", configPath, worldClass);
        return;
    }
    QIFStreamB in;
    in.AutoOpen(configPath.c_str());
    const int size = in.rest();
    if (in.fail() || size < 16)
        return;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.read(bytes.data(), size);
    std::string text;
    if (!RapBytesToText(bytes, text))
        return;
    ParamFile cfg;
    QIStream textIn(text.data(), static_cast<int>(text.size()));
    cfg.Parse(textIn);
    const ParamEntry* armaWorlds = cfg.FindEntry("CfgWorlds");
    const ParamEntry* src = nullptr;
    for (int i = 0; armaWorlds && armaWorlds->IsClass() && i < armaWorlds->GetEntryCount() && !src; i++)
    {
        const ParamEntry& w = armaWorlds->GetEntry(i);
        if (!w.IsClass())
            continue;
        std::string name = LowerCopy(Text(w.FindEntryNoInheritance("worldName")));
        std::replace(name.begin(), name.end(), '/', '\\');
        const size_t s = name.rfind('\\');
        if (s != std::string::npos)
            name.erase(0, s + 1);
        if (const size_t dot = name.rfind('.'); dot != std::string::npos)
            name.erase(dot);
        if (!name.empty() && name == stem)
            src = &w;
    }
    if (!src)
    {
        LOG_INFO(World, "ARMA-WORLD-CFG: {} names no CfgWorlds class for '{}'", configPath, stem);
        return;
    }
    const WorldConfigApplied a = ApplyArmaWorldEntries(*dst, *src, false);
    LOG_INFO(World,
             "ARMA-WORLD-CFG: '{}' takes {}'s own map data from {}: {} place names ({} other locations), grid {}, "
             "airfield {} (+{} secondary), start time {} (OP_ARMA_WORLD_CFG=0 = off)",
             worldClass, (const char*)src->GetName(), configPath, a.names, a.namesSkipped, a.grid ? "yes" : "no",
             a.ils ? "yes" : "no", a.secondaryAirports, a.startTime ? "yes" : "no");
}

} // namespace Poseidon::Arma1Compat
