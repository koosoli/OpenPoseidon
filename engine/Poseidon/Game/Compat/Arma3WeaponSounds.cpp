// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 3 (generation 3) weapon and ammunition sounds for the generated CWA classes: the
// layers of a shot (Arma 3 sound sets: mechanism, close, mid and distant shot, the tails of
// the land around the gun), the empty click and the magazine change, and where a round lands
// or passes the listener (hit lists by surface, bullet fly-by, supersonic crack).
//
// Read from the mounted Arma 3 config only (CfgWeapons, CfgAmmo, CfgSoundSets,
// CfgSoundShaders, CfgSoundCurves); no game file is changed or shipped. The layer text is
// what MuzzleType reads back (A3ShotLayers.cpp); its format is written down there.

#include <Poseidon/Game/Compat/Arma1Compat.hpp>

#include <Poseidon/IO/ParamFileExt.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Poseidon::Arma1Compat
{
namespace
{
std::string Lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string Num(float v)
{
    char b[32];
    std::snprintf(b, sizeof(b), "%g", v);
    return b;
}

// --- a tiny evaluator for the volume expressions of Arma 3 sound shaders ------------------
// "0.9 * (1-interior/1.4)*trees/3", "(meadows/2 max sea/2)/3", "1.3 * interior": numbers,
// the environment names, + - * /, unary minus, parentheses and the binary max / min. Any
// other name counts 0; anything it cannot read gives NaN (the caller then takes 1).
struct Expr
{
    const char* p;
    const float* env; // trees, forest, meadows, houses, sea, interior
    bool bad = false;

    void Skip()
    {
        while (*p == ' ' || *p == '\t')
            ++p;
    }
    float Name(const std::string& n) const
    {
        static const char* const names[] = {"trees", "forest", "meadows", "houses", "sea", "interior"};
        for (int i = 0; i < 6; i++)
            if (n == names[i])
                return env[i];
        if (n == "meadow")
            return env[2];
        return 0.0f;
    }
    float Atom()
    {
        Skip();
        if (*p == '(')
        {
            ++p;
            const float v = MaxMin();
            Skip();
            if (*p == ')')
                ++p;
            else
                bad = true;
            return v;
        }
        if (*p == '-')
        {
            ++p;
            return -Atom();
        }
        if (std::isdigit(static_cast<unsigned char>(*p)) || *p == '.')
        {
            char* end = nullptr;
            const float v = std::strtof(p, &end);
            if (end == p)
            {
                bad = true;
                return 0.0f;
            }
            p = end;
            return v;
        }
        if (std::isalpha(static_cast<unsigned char>(*p)) || *p == '_')
        {
            std::string n;
            while (std::isalnum(static_cast<unsigned char>(*p)) || *p == '_')
                n += static_cast<char>(std::tolower(static_cast<unsigned char>(*p++)));
            return Name(n);
        }
        bad = true;
        return 0.0f;
    }
    float Term()
    {
        float v = Atom();
        for (;;)
        {
            Skip();
            if (*p == '*')
            {
                ++p;
                v *= Atom();
            }
            else if (*p == '/')
            {
                ++p;
                const float d = Atom();
                v = d != 0.0f ? v / d : 0.0f;
            }
            else
                return v;
        }
    }
    float Sum()
    {
        float v = Term();
        for (;;)
        {
            Skip();
            if (*p == '+')
            {
                ++p;
                v += Term();
            }
            else if (*p == '-')
            {
                ++p;
                v -= Term();
            }
            else
                return v;
        }
    }
    // max / min bind loosest, as SQF's binary operators do
    float MaxMin()
    {
        float v = Sum();
        for (;;)
        {
            Skip();
            if (_strnicmp(p, "max", 3) == 0 && !std::isalnum(static_cast<unsigned char>(p[3])))
            {
                p += 3;
                v = std::max(v, Sum());
            }
            else if (_strnicmp(p, "min", 3) == 0 && !std::isalnum(static_cast<unsigned char>(p[3])))
            {
                p += 3;
                v = std::min(v, Sum());
            }
            else
                return v;
        }
    }
};

float EvalVolume(const std::string& text, const float env[6])
{
    Expr e{text.c_str(), env};
    const float v = e.MaxMin();
    e.Skip();
    if (e.bad || *e.p != 0)
        return std::nanf("");
    return v;
}

bool NamesEnvironment(const std::string& lowerText)
{
    for (const char* n : {"trees", "forest", "meadow", "houses", "sea", "interior"})
        if (lowerText.find(n) != std::string::npos)
            return true;
    return false;
}

using Curve = std::vector<std::pair<float, float>>;

// CfgSoundCurves >> name >> points[] ({{x, y}, ...}, x 0..1)
Curve NamedCurve(const std::string& name)
{
    Curve out;
    const ParamEntry* cls = FindConfigClass("CfgSoundCurves", name.c_str());
    const ParamEntry* points = cls && cls->IsClass() ? cls->FindEntry("points") : nullptr;
    if (!points || !points->IsArray())
        return out;
    for (int i = 0; i < points->GetSize(); i++)
    {
        const IParamArrayValue& pt = (*points)[i];
        if (pt.IsArrayValue() && pt.GetItemCount() >= 2)
            out.emplace_back(pt[0].GetFloat(), pt[1].GetFloat());
    }
    return out;
}

// A curve entry as points over metres: a named curve is spread over `range`, an inline
// array ({{0,0},{50,1},{300,0}}) is in metres already. Empty: none (the layer is not shaped).
Curve CurveOver(const ParamEntry* entry, float range)
{
    Curve out;
    if (!entry)
        return out;
    if (entry->IsArray())
    {
        for (int i = 0; i < entry->GetSize(); i++)
        {
            const IParamArrayValue& pt = (*entry)[i];
            if (pt.IsArrayValue() && pt.GetItemCount() >= 2)
                out.emplace_back(pt[0].GetFloat(), pt[1].GetFloat());
        }
        return out;
    }
    if (entry->IsClass())
        return out;
    out = NamedCurve((const char*)(RStringB)*entry);
    for (auto& [x, y] : out)
        x *= range;
    return out;
}

float CurveAt(const Curve& c, float d)
{
    if (c.empty())
        return 1.0f;
    if (d <= c.front().first)
        return c.front().second;
    for (size_t i = 1; i < c.size(); i++)
        if (d <= c[i].first)
        {
            const float span = c[i].first - c[i - 1].first;
            const float t = span > 0.0f ? (d - c[i - 1].first) / span : 1.0f;
            return c[i - 1].second + (c[i].second - c[i - 1].second) * t;
        }
    return c.back().second;
}

struct Layer
{
    int kind = 0; // 0 shot, 1 shaped by the land around the gun (tails)
    float range = 0.0f;
    float vol = 1.0f;
    std::vector<std::string> samples;
    Curve rangeCurve, volumeCurve;
    float env[6] = {0, 0, 0, 0, 0, 0};
};

// The layers of one Arma 3 sound set: one per shader that has a sample this install has.
void SetLayers(const std::string& setName, std::vector<Layer>& out)
{
    const ParamEntry* set = FindConfigClass("CfgSoundSets", setName.c_str());
    const ParamEntry* shaders = set && set->IsClass() ? set->FindEntry("soundShaders") : nullptr;
    if (!shaders || !shaders->IsArray())
        return;
    float factor = 1.0f;
    if (const ParamEntry* f = set->FindEntry("volumeFactor"); f && !f->IsArray() && !f->IsClass())
        factor = (float)*f;
    const ParamEntry* volumeCurve = set->FindEntry("volumeCurve");
    for (int i = 0; i < shaders->GetSize() && out.size() < 14; i++)
    {
        const std::string name = (const char*)(*shaders)[i].GetValue();
        const ParamEntry* sh = FindConfigClass("CfgSoundShaders", name.c_str());
        if (!sh || !sh->IsClass())
            continue;
        Layer l;
        if (const ParamEntry* r = sh->FindEntry("range"); r && !r->IsArray() && !r->IsClass())
            l.range = (float)*r;
        if (l.range <= 0.0f)
            l.range = 100.0f;
        // volume: a number, or an expression over the land around the gun
        float base = 1.0f;
        if (const ParamEntry* v = sh->FindEntry("volume"); v && !v->IsArray() && !v->IsClass())
        {
            if (v->IsTextValue())
            {
                const std::string text = Lower((const char*)(RStringB)*v);
                const float zero[6] = {0, 0, 0, 0, 0, 0};
                base = EvalVolume(text, zero);
                if (std::isnan(base))
                    base = 1.0f;
                else if (NamesEnvironment(text))
                {
                    l.kind = 1;
                    for (int k = 0; k < 6; k++)
                    {
                        float one[6] = {0, 0, 0, 0, 0, 0};
                        one[k] = 1.0f;
                        const float v1 = EvalVolume(text, one);
                        l.env[k] = std::isnan(v1) ? 0.0f : v1 - base;
                    }
                }
            }
            else
                base = (float)*v;
        }
        if (l.kind == 0 && base <= 0.0f)
            continue;
        l.vol = base * factor;
        for (int k = 0; k < 6; k++)
            l.env[k] *= factor;
        if (const ParamEntry* samples = sh->FindEntry("samples"); samples && samples->IsArray())
            for (int s = 0; s < samples->GetSize() && l.samples.size() < 4; s++)
            {
                const IParamArrayValue& item = (*samples)[s];
                const std::string path = item.IsArrayValue() && item.GetItemCount() > 0
                                             ? std::string((const char*)item[0].GetValue())
                                             : std::string((const char*)item.GetValue());
                if (std::string file = Arma3SoundFile(path); !file.empty())
                    l.samples.push_back(file);
            }
        if (l.samples.empty())
            continue;
        l.rangeCurve = CurveOver(sh->FindEntry("rangeCurve"), l.range);
        l.volumeCurve = CurveOver(volumeCurve, l.range);
        out.push_back(std::move(l));
    }
}

// The first fire mode's sound class at soundIndex (StandardSound / SilencedSound).
const ParamEntry* ModeSoundClass(const ParamEntry& weapon, int soundIndex)
{
    const ParamEntry* mode = &weapon;
    if (const ParamEntry* modes = weapon.FindEntry("modes"); modes && modes->IsArray() && modes->GetSize() > 0)
    {
        const std::string first = (const char*)(*modes)[0].GetValue();
        if (Lower(first) != "this")
            if (const ParamEntry* m = weapon.FindEntry(first.c_str()); m && m->IsClass())
                mode = m;
    }
    const ParamEntry* sounds = mode->FindEntry("sounds");
    if (!sounds || !sounds->IsArray() || sounds->GetSize() <= soundIndex)
        return nullptr;
    const ParamEntry* s = mode->FindEntry((const char*)(*sounds)[soundIndex].GetValue());
    return s && s->IsClass() ? s : nullptr;
}

// An Arma sound array {file, volume, pitch, range} as the `"\\file",volume,pitch` an OFP
// sound takes. Arma's range is where the sound has faded out; the engine's own model hears a
// sound at full strength up to 30 m * sqrt(volume) and fades it as 1/distance from there, so
// the volume is set to put a tenth of the sound at Arma's range (louder samples further).
std::string RangedTriple(const ParamEntry* a, float scale = 1.0f)
{
    if (!a || !a->IsArray() || a->GetSize() < 3)
        return std::string();
    const std::string file = Arma3SoundFile((const char*)(*a)[0].GetValue());
    if (file.empty())
        return std::string();
    const float amp = (float)(*a)[1] * scale;
    const float range = a->GetSize() >= 4 ? std::max(1.0f, (float)(*a)[3]) : 100.0f;
    const float ref = 0.1f * range * std::max(0.05f, amp);
    const float vol = (ref / 30.0f) * (ref / 30.0f);
    return "\"" + file + "\"," + Num(vol) + "," + Num((float)(*a)[2]);
}
} // namespace

std::string Arma3WeaponShotLayers(const ParamEntry& weapon, int soundIndex)
{
    static const bool off = [] {
        const char* e = std::getenv("OP_A3_SHOT_LAYERS");
        return e && *e == '0';
    }();
    if (off)
        return std::string();
    const ParamEntry* cls = ModeSoundClass(weapon, soundIndex);
    const ParamEntry* sets = cls ? cls->FindEntry("soundSetShot") : nullptr;
    if (!sets || !sets->IsArray())
        return std::string();
    std::vector<Layer> layers;
    for (int i = 0; i < sets->GetSize(); i++)
        SetLayers((const char*)(*sets)[i].GetValue(), layers);
    if (layers.empty())
        return std::string();
    // The close layers of a set play together; their sum at the gun is held at the one sample
    // the engine played before (the power of the shot layers at 1 m is 1), so a gun is not
    // louder for having several layers. Mid, distant and tail layers keep their share.
    float power = 0.0f;
    for (const Layer& l : layers)
        if (l.kind == 0)
        {
            const float g = l.vol * CurveAt(l.rangeCurve, 1.0f) * CurveAt(l.volumeCurve, 1.0f);
            power += g * g;
        }
    const float k = power > 1.0f ? 1.0f / std::sqrt(power) : 1.0f;
    std::string out;
    for (const Layer& l : layers)
    {
        if (!out.empty())
            out += ",";
        out += std::to_string(l.kind) + "," + Num(l.range) + "," + Num(l.vol * k) + "," + std::to_string(l.samples.size());
        for (const std::string& s : l.samples)
            out += ",\"" + s + "\"";
        out += "," + std::to_string(l.rangeCurve.size());
        for (const auto& [x, y] : l.rangeCurve)
            out += "," + Num(x) + "," + Num(y);
        out += "," + std::to_string(l.volumeCurve.size());
        for (const auto& [x, y] : l.volumeCurve)
            out += "," + Num(x) + "," + Num(y);
        for (float e : l.env)
            out += "," + Num(e * k);
    }
    return out;
}

std::string Arma3WeaponHandlingSound(const ParamEntry& weapon, const char* key)
{
    return RangedTriple(weapon.FindEntry(key));
}

std::string Arma3AmmoSoundsText(const ParamEntry& ammo, int& values)
{
    std::string text;
    // where a round lands: each CWA list takes Arma 3's nearest (earth: the soft ground, a man:
    // the body, a vehicle: its armour plate, a building: the building), with Arma 3's samples
    // and their shares (renormalised over the samples this install has)
    static const char* const lists[][2] = {
        {"hitGround", "hitGroundSoft"}, {"hitMan", "hitMan"},     {"hitArmor", "hitArmor"},
        {"hitBuilding", "hitBuilding"}, {"a3HitGroundHard", "hitGroundHard"}, {"a3HitWood", "hitWood"}};
    std::set<std::string> written;
    for (const auto& [cwaKey, a3Key] : lists)
    {
        const ParamEntry* list = ammo.FindEntry(a3Key);
        if (!list || !list->IsArray())
            continue;
        std::vector<std::pair<std::string, float>> kept;
        std::string samples;
        for (int i = 0; i + 1 < list->GetSize() && kept.size() < 48; i += 2)
        {
            const std::string sample = (const char*)(*list)[i].GetValue();
            const std::string triple = RangedTriple(ammo.FindEntry(sample.c_str()));
            if (triple.empty())
                continue;
            const std::string own = "a3_" + sample;
            if (written.insert(Lower(own)).second)
                samples += "\t\t" + own + "[]={" + triple + "};\r\n";
            kept.emplace_back(own, std::max(0.0f, (*list)[i + 1].GetFloat()));
        }
        if (kept.empty())
            continue;
        float sum = 0.0f;
        for (const auto& k : kept)
            sum += k.second;
        std::string entries;
        for (const auto& [own, p] : kept)
            entries += std::string(entries.empty() ? "" : ",") + "\"" + own + "\"," +
                       Num(sum > 0.0f ? p / sum : 1.0f / kept.size());
        text += samples + "\t\t" + cwaKey + "[]={" + entries + "};\r\n";
        values++;
    }
    // a round passing the listener: the fly-by whoosh (bulletFly list) and the supersonic crack
    // near and far; the CWA carrier's looped soundFly is silenced for them (ShotBullet::Sound)
    std::string pass;
    if (const ParamEntry* fly = ammo.FindEntry("bulletFly"); fly && fly->IsArray())
    {
        std::vector<std::string> owns;
        for (int i = 0; i + 1 < fly->GetSize() && owns.size() < 16; i += 2)
        {
            const std::string sample = (const char*)(*fly)[i].GetValue();
            const std::string triple = RangedTriple(ammo.FindEntry(sample.c_str()));
            if (triple.empty())
                continue;
            const std::string own = "a3_" + sample;
            if (written.insert(Lower(own)).second)
                pass += "\t\t" + own + "[]={" + triple + "};\r\n";
            owns.push_back(own);
        }
        if (!owns.empty())
        {
            const std::string share = Num(1.0f / owns.size());
            std::string entries;
            for (const std::string& own : owns)
                entries += std::string(entries.empty() ? "" : ",") + "\"" + own + "\"," + share;
            pass += "\t\ta3FlyBy[]={" + entries + "};\r\n";
        }
    }
    for (const auto& [key, own] : {std::pair<const char*, const char*>{"supersonicCrackNear", "a3CrackNear"},
                                   std::pair<const char*, const char*>{"supersonicCrackFar", "a3CrackFar"}})
        if (const std::string triple = RangedTriple(ammo.FindEntry(key), 0.5f); !triple.empty())
            pass += std::string("\t\t") + own + "[]={" + triple + "};\r\n";
    if (!pass.empty())
    {
        text += pass + "\t\tsoundFly[]={\"\",1,1};\r\n";
        values++;
    }
    return text;
}
} // namespace Poseidon::Arma1Compat
