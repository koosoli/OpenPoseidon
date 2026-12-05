// SPDX-License-Identifier: GPL-3.0-or-later
// Vehicle armour - see VehicleArmor.hpp.  Ported from VBS1 Remastered (GPLv3) v2.3.5 / v2.6.1.
#include <Poseidon/World/Entities/Vehicles/Armor/VehicleArmor.hpp>
#include <Poseidon/World/Entities/Vehicles/Armor/ArmorData.hpp>
#include <Poseidon/World/Entities/Vehicles/Armor/ArmorEvents.hpp>
#include <Poseidon/World/Entities/Vehicles/Armor/ArmorMaths.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/World/Effects/FireVolumes.hpp>
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Random/randomGen.hpp>

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon
{

namespace ArmorEvents
{
Fn g_onEvent = nullptr;

const char* Name(Ev e)
{
    static const char* const names[] = {"ShotPen",     "ShotKill",     "ShotTurretOff", "ShotRicochet", "ShotNoPen",
                                        "ShotDud",     "ShotOver",     "ShotShort",     "ShotLost",     "HitRicochet",
                                        "HitNoPen",    "HitPen",       "Spall",         "Module",       "Immobilized",
                                        "Fire",        "FireAuto",     "FireOut",       "AmmoBlowout",  "CrewWounded",
                                        "CrewKilled",  "BailOut"};
    const int i = int(e);
    return i >= 0 && i < int(sizeof(names) / sizeof(names[0])) ? names[i] : "?";
}
} // namespace ArmorEvents

namespace
{
const float kDeg = 57.29578f;

float Now()
{
    return Glob.time.toFloat();
}
float Rnd()
{
    return GRandGen.RandomValue();
}
float Rnd(float a, float b)
{
    return a + (b - a) * GRandGen.RandomValue();
}
float ClampF(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}
Vector3 UnitV(Vector3Par v, Vector3Par fallback)
{
    const float l = v.Size();
    return l > 1e-5f ? v / l : fallback;
}



// ---------------------------------------------------------------- switches
struct Cfg
{
    bool on = true;
    int log = 0;
    int force = AONone;
    bool noDamage = false; // POSEIDON_ARMOUR_NODAMAGE=1: decided and shown, the vehicle takes nothing
};
const Cfg& C()
{
    static const Cfg c = [] {
        Cfg r;
        if (const char* e = getenv("POSEIDON_ARMOUR"))
            r.on = atoi(e) != 0;
        if (const char* e = getenv("POSEIDON_ARMOUR_LOG"))
            r.log = atoi(e);
        if (const char* e = getenv("POSEIDON_ARMOUR_NODAMAGE"))
            r.noDamage = atoi(e) != 0;
        if (const char* e = getenv("POSEIDON_ARMOUR_FORCE"))
        {
            if (!stricmp(e, "ricochet"))
                r.force = AORicochet;
            else if (!stricmp(e, "nopen"))
                r.force = AONoPen;
            else if (!stricmp(e, "pen"))
                r.force = AOPen;
            else if (!stricmp(e, "dud"))
                r.force = AOFuseFail;
        }
        if (r.on)
            LOG_INFO(World, "armour: on (log {}, force {})", r.log, r.force);
        else
            LOG_INFO(World, "armour: off (POSEIDON_ARMOUR=0) - the stock damage");
        return r;
    }();
    return c;
}

using ArmorData::AmmoEntry;
using ArmorData::Module;
using ArmorData::VehicleEntry;
using ArmorData::Zone;
using namespace ArmorData; // ModKind enumerators


const char* OutcomeName(int o)
{
    switch (o)
    {
        case AORicochet:
            return "RICOCHET";
        case AONoPen:
            return "NO PEN";
        case AOFuseFail:
            return "FUZE FAIL";
        case AOPen:
            return "PEN";
        default:
            return "stock";
    }
}
const char* KindName(int k)
{
    static const char* const n[] = {"apfsds", "ap", "heat", "tandem", "he", "bullet"};
    return k >= 0 && k < AKCount ? n[k] : "?";
}

// ---------------------------------------------------------------- config
float GetF(const ParamEntry& cls, const char* name, float def)
{
    const ParamEntry* e = cls.FindEntry(name);
    return e ? (float)(*e) : def;
}
RString GetS(const ParamEntry& cls, const char* name)
{
    const ParamEntry* e = cls.FindEntry(name);
    return e ? RString((*e).GetValue()) : RString();
}
bool GetArr(const ParamEntry& cls, const char* name, float* out, int n)
{
    const ParamEntry* e = cls.FindEntry(name);
    if (!e || !e->IsArray() || e->GetSize() < n)
        return false;
    for (int i = 0; i < n; i++)
        out[i] = (float)(*e)[i];
    return true;
}
std::string Lower(const char* s)
{
    std::string r = s ? s : "";
    for (char& ch : r)
        ch = (char)tolower((unsigned char)ch);
    return r;
}
bool StartsWith(const char* s, const char* p)
{
    return s && strnicmp(s, p, strlen(p)) == 0;
}


int KindFromString(const RString& s)
{
    if (!stricmp(s, "apfsds"))
        return AKApfsds;
    if (!stricmp(s, "ap"))
        return AKAp;
    if (!stricmp(s, "heat"))
        return AKHeat;
    if (!stricmp(s, "tandem"))
        return AKTandem;
    if (!stricmp(s, "he"))
        return AKHe;
    if (!stricmp(s, "bullet"))
        return AKBullet;
    return -1;
}


void LoadVehicle(VehicleEntry& v, const ParamEntry& c)
{
    v.model = GetS(c, "model");
    v.light = GetF(c, "light", 0) > 0.5f;
    v.visualSlope = !stricmp(GetS(c, "slope"), "visual");
    v.blastImpulse = GetF(c, "blastImpulse", v.blastImpulse);
    if (const ParamEntry* ms = c.FindEntry("Modules"))
    {
        if (ms->IsClass())
            for (int i = 0; i < ms->GetEntryCount(); i++)
            {
                const ParamEntry& e = ms->GetEntry(i);
                if (!e.IsClass())
                    continue;
                Module m;
                m.name = RString(e.GetName());
                const RString kind = GetS(e, "kind");
                m.kind = -1;
                for (int k = 0; k < MKCount; k++)
                    if (!stricmp(kind, ArmorData::ModKindName(k)))
                        m.kind = k;
                float b[6];
                if (m.kind < 0 || !GetArr(e, "box", b, 6))
                {
                    LOG_WARN(World, "{} module {}: kind '{}' / box[6] - skipped", (const char*)v.cls,
                             (const char*)m.name, (const char*)kind);
                    continue;
                }
                for (int k = 0; k < 3; k++)
                {
                    m.lo[k] = std::min(b[k], b[k + 3]);
                    m.hi[k] = std::max(b[k], b[k + 3]);
                }
                m.seat = GetS(e, "seat");
                m.hp = std::max(GetF(e, "hp", 1), 0.25f);
                m.turret = (int)GetF(e, "turret", 0);
                m.blowout = GetF(e, "blowout", 0) > 0.5f;
                v.modules.push_back(m);
            }
    }
    const ParamEntry* zs = c.FindEntry("Zones");
    if (!zs || !zs->IsClass())
        return;
    for (int i = 0; i < zs->GetEntryCount(); i++)
    {
        const ParamEntry& e = zs->GetEntry(i);
        if (!e.IsClass())
            continue;
        Zone z;
        z.name = RString(e.GetName());
        float b[6];
        if (!GetArr(e, "box", b, 6))
        {
            LOG_WARN(World, "{} zone {} has no box[6] - skipped", (const char*)v.cls, (const char*)z.name);
            continue;
        }
        for (int k = 0; k < 3; k++)
        {
            z.lo[k] = std::min(b[k], b[k + 3]);
            z.hi[k] = std::max(b[k], b[k + 3]);
        }
        z.ke = GetF(e, "ke", 0);
        z.ce = GetF(e, "ce", z.ke);
        z.turret = (int)GetF(e, "turret", 0);
        // the contract's external zones by name (barrel, tracks, wheels), or external = 1
        const bool byName = StartsWith(z.name, "GunBarrel") || StartsWith(z.name, "Barrel") ||
                            StartsWith(z.name, "Track") || StartsWith(z.name, "Wheel");
        z.external = GetF(e, "external", byName ? 1.0f : 0.0f) > 0.5f;
        float f[4];
        if (GetArr(e, "facing", f, 4))
        {
            z.facing = true;
            {
                const Vector3 fd = UnitV(Vector3(f[0], f[1], f[2]), VUp);
                z.facingDir[0] = fd.X(), z.facingDir[1] = fd.Y(), z.facingDir[2] = fd.Z();
            }
            z.facingMin = f[3];
        }
        v.zones.push_back(z);
    }
}

void LoadAmmo(AmmoEntry& a, const ParamEntry& c)
{
    a.kind = KindFromString(GetS(c, "kind"));
    if (a.kind < 0)
        a.kind = AKApfsds;
    if (const ParamEntry* p = c.FindEntry("pen"))
    {
        if (p->IsArray())
        {
            for (int i = 0; i + 1 < p->GetSize(); i += 2)
            {
                a.pen.push_back((float)(*p)[i]);
                a.pen.push_back((float)(*p)[i + 1]);
            }
            if (!a.pen.empty())
                a.penFlat = a.pen[1];
        }
        else
            a.penFlat = (float)(*p);
    }
    // a glance's defaults by kind (the data gives its own)
    float ric = 0, fuse = 0;
    switch (a.kind)
    {
        case AKApfsds:
            ric = 76;
            break;
        case AKAp:
            ric = 62;
            break;
        case AKBullet:
            ric = 55;
            break;
        case AKHeat:
            fuse = 80;
            break;
        case AKTandem:
            fuse = 85;
            break;
        default:
            break;
    }
    a.ricochet = GetF(c, "ricochet", ric);
    a.fuseFail = GetF(c, "fuseFail", fuse);
    a.spall = GetF(c, "spall", 1);
    a.topAttack = GetF(c, "topAttack", 0) > 0.5f;
}



struct Data
{
    std::unordered_map<const void*, int> vehByType;
    std::unordered_map<std::string, int> vehByClass;
    std::vector<std::unique_ptr<VehicleEntry>> veh;
    std::unordered_map<const void*, int> ammoByType;
    std::unordered_map<std::string, int> ammoByClass;
    std::vector<std::unique_ptr<AmmoEntry>> ammo;
};
Data& D()
{
    static Data d;
    return d;
}

int VehicleIndexForClass(const char* name)
{
    Data& d = D();
    const std::string key = Lower(name);
    auto it = d.vehByClass.find(key);
    if (it != d.vehByClass.end())
        return it->second;
    int idx = -1;
    const ParamEntry* root = Pars.FindEntry("CfgVBS1RArmor");
    const ParamEntry* cls = root ? root->FindEntry(name) : nullptr;
    if (cls && cls->IsClass())
    {
        auto v = std::make_unique<VehicleEntry>();
        v->cls = RString(name);
        LoadVehicle(*v, *cls);
        d.veh.push_back(std::move(v));
        idx = int(d.veh.size()) - 1;
    }
    else if (const VehicleEntry* b = ArmorData::BuiltinVehicle(name))
    {
        d.veh.push_back(std::make_unique<VehicleEntry>(*b));
        idx = int(d.veh.size()) - 1;
    }
    d.vehByClass[key] = idx;
    return idx;
}

const VehicleEntry* EntryFor(const Object* obj)
{
    const EntityType* type = obj ? obj->GetVehicleType() : nullptr;
    if (!type)
        return nullptr;
    Data& d = D();
    auto it = d.vehByType.find(type);
    if (it != d.vehByType.end())
        return it->second >= 0 ? d.veh[it->second].get() : nullptr;
    int idx = -1;
    const ParamEntry* cls = (const ParamEntry*)type->_par;
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    for (int guard = 0; cls && guard < 32 && idx < 0; guard++)
    {
        idx = VehicleIndexForClass(cls->GetName());
        if (idx >= 0)
            break;
        const ParamClass* pc = cls->GetClassInterface();
        const char* baseName = pc ? pc->GetBaseName() : nullptr;
        if (!baseName || !vehicles)
            break;
        cls = vehicles->FindEntry(baseName);
    }
    d.vehByType[type] = idx;
    if (C().log > 0)
        LOG_INFO(World, "armour: vehicle type {} -> {}", (const char*)type->GetName(),
                 idx >= 0 ? (const char*)d.veh[idx]->cls : "(stock damage)");
    return idx >= 0 ? d.veh[idx].get() : nullptr;
}

int AmmoIndexForClass(const char* name)
{
    Data& d = D();
    const std::string key = Lower(name);
    auto it = d.ammoByClass.find(key);
    if (it != d.ammoByClass.end())
        return it->second;
    int idx = -1;
    const ParamEntry* root = Pars.FindEntry("CfgVBS1RPenetration");
    const ParamEntry* cls = root ? root->FindEntry(name) : nullptr;
    if (cls && cls->IsClass())
    {
        auto a = std::make_unique<AmmoEntry>();
        a->cls = RString(name);
        LoadAmmo(*a, *cls);
        d.ammo.push_back(std::move(a));
        idx = int(d.ammo.size()) - 1;
    }
    else if (const AmmoEntry* b = ArmorData::BuiltinAmmo(name))
    {
        d.ammo.push_back(std::make_unique<AmmoEntry>(*b));
        idx = int(d.ammo.size()) - 1;
    }
    d.ammoByClass[key] = idx;
    return idx;
}

const AmmoEntry* AmmoFor(const AmmoType* type)
{
    if (!type)
        return nullptr;
    Data& d = D();
    auto it = d.ammoByType.find(type);
    if (it != d.ammoByType.end())
        return it->second >= 0 ? d.ammo[it->second].get() : nullptr;
    int idx = -1;
    const ParamEntry* cls = &type->ParClass();
    const ParamEntry* ammo = Pars.FindEntry("CfgAmmo");
    for (int guard = 0; cls && guard < 32 && idx < 0; guard++)
    {
        idx = AmmoIndexForClass(cls->GetName());
        if (idx >= 0)
            break;
        const ParamClass* pc = cls->GetClassInterface();
        const char* baseName = pc ? pc->GetBaseName() : nullptr;
        if (!baseName || !ammo)
            break;
        cls = ammo->FindEntry(baseName);
    }
    d.ammoByType[type] = idx;
    if (C().log > 0)
        LOG_INFO(World, "armour: ammo {} -> {}", (const char*)type->GetName(),
                 idx >= 0 ? (const char*)d.ammo[idx]->cls : "(no penetration data: stock damage)");
    return idx >= 0 ? d.ammo[idx].get() : nullptr;
}

float PenAt(const AmmoEntry& a, float range)
{
    return ArmorMaths::PenAt(a.pen.data(), int(a.pen.size()) / 2, a.penFlat, range);
}

// the turret's / gun's selections and the fire geometry's components of one model, for one entry; the
// zones and modules resolved to the model's own frame (an entry with normalised boxes is measured against
// the fire geometry here)
struct ShapeInfo
{
    const VehicleEntry* entry = nullptr;
    bool ok = false;
    int mem = -1, fire = -1;
    int turretSel = -1, gunSel = -1; // in the memory level
    std::vector<signed char> compTurret;
    Vector3 bc = VZero;
    RString turretBody;
    std::vector<Zone> zones;
    std::vector<Module> modules;
};
std::unordered_map<const void*, ShapeInfo>& Shapes_()
{
    static std::unordered_map<const void*, ShapeInfo> m;
    return m;
}

RString ConfigString(const ParamEntry* cls, const char* sub, const char* name)
{
    if (!cls)
        return RString();
    const ParamEntry* s = cls->FindEntry(sub);
    if (!s || !s->IsClass())
        return RString();
    const ParamEntry* e = s->FindEntry(name);
    return e ? RString(e->GetValue()) : RString();
}

std::string ModelKey(const char* m)
{
    std::string s = Lower(m);
    while (!s.empty() && (s[0] == '\\' || s[0] == '/'))
        s.erase(0, 1);
    for (char& ch : s)
        if (ch == '/')
            ch = '\\';
    return s;
}

struct Box3
{
    Vector3 lo, hi;
    bool any = false;
    void Add(Vector3Par a, Vector3Par b)
    {
        if (!any)
        {
            lo = a, hi = b, any = true;
            return;
        }
        for (int k = 0; k < 3; k++)
        {
            lo[k] = std::min(lo[k], a[k]);
            hi[k] = std::max(hi[k], b[k]);
        }
    }
};

// fractions of a reference box -> the box in the armour frame (model space + bounding centre)
void Resolve(const float lo[3], const float hi[3], const Box3& ref, Vector3Par bc, float outLo[3], float outHi[3])
{
    for (int k = 0; k < 3; k++)
    {
        const float span = ref.hi[k] - ref.lo[k];
        outLo[k] = ref.lo[k] + lo[k] * span + bc[k];
        outHi[k] = ref.lo[k] + hi[k] * span + bc[k];
    }
}

const ShapeInfo& InfoFor(const Object* obj, const VehicleEntry* ve)
{
    LODShape* ls = obj->GetShape();
    ShapeInfo& si = Shapes_()[ls];
    if (si.entry == ve)
        return si;
    si = ShapeInfo();
    si.entry = ve;
    if (!ls)
        return si;
    si.ok = ve->model.GetLength() == 0 || ModelKey(ve->model) == ModelKey(ls->Name());
    si.bc = ls->BoundingCenter();
    si.mem = ls->FindMemoryLevel();
    si.fire = ls->FindFireGeometryLevel();
    const EntityType* type = obj->GetVehicleType();
    const ParamEntry* cls = type ? (const ParamEntry*)type->_par : nullptr;
    si.turretBody = ConfigString(cls, "Turret", "body");
    const RString gun = ConfigString(cls, "Turret", "gun");
    if (si.mem >= 0 && ls->Level(si.mem))
    {
        const Shape* m = ls->Level(si.mem);
        if (si.turretBody.GetLength() > 0)
            si.turretSel = m->FindNamedSel(si.turretBody);
        if (gun.GetLength() > 0)
            si.gunSel = m->FindNamedSel(gun);
    }
    Box3 hull, turret, gunBox;
    if (si.fire >= 0)
    {
        const Shape* fs = ls->LevelOpaque(si.fire);
        ConvexComponents* cc = ls->GetConvexComponents(si.fire);
        const int ts = (fs && si.turretBody.GetLength() > 0) ? fs->FindNamedSel(si.turretBody) : -1;
        const int gs = (fs && gun.GetLength() > 0) ? fs->FindNamedSel(gun) : -1;
        if (cc)
        {
            si.compTurret.resize(cc->Size(), 0);
            for (int i = 0; i < cc->Size(); i++)
            {
                const ConvexComponent& c = *cc->Get(i);
                const bool isT = ts >= 0 && c.Size() > 0 && fs->NamedSel(ts).IsSelected(c[0]);
                const bool isG = gs >= 0 && c.Size() > 0 && fs->NamedSel(gs).IsSelected(c[0]);
                si.compTurret[i] = isT ? 1 : 0;
                (isG ? gunBox : (isT ? turret : hull)).Add(c.Min(), c.Max());
            }
            if (ts < 0)
                si.compTurret.clear(); // no turret selection in the fire geometry: every hit is the hull's
        }
    }
    if (ve->normalised)
    {
        // a model whose fire geometry did not give a box: the whole model's, the turret on its top
        Box3 whole;
        whole.Add(ls->Min(), ls->Max());
        if (!hull.any)
            hull = whole;
        if (!turret.any)
        {
            turret = hull;
            turret.lo[1] = hull.lo[1] + (hull.hi[1] - hull.lo[1]) * 0.55f;
            turret.lo[0] = hull.lo[0] + (hull.hi[0] - hull.lo[0]) * 0.2f;
            turret.hi[0] = hull.hi[0] - (hull.hi[0] - hull.lo[0]) * 0.2f;
        }
        if (!gunBox.any)
            gunBox = turret;
        for (const Zone& z : ve->zones)
        {
            Zone r = z;
            Resolve(z.lo, z.hi, z.turret >= 2 ? gunBox : (z.turret == 1 ? turret : hull), si.bc, r.lo, r.hi);
            si.zones.push_back(r);
        }
        for (const Module& m : ve->modules)
        {
            Module r = m;
            Resolve(m.lo, m.hi, m.turret > 0 ? turret : hull, si.bc, r.lo, r.hi);
            si.modules.push_back(r);
        }
    }
    else
    {
        si.zones = ve->zones;
        si.modules = ve->modules;
    }
    if (C().log > 0)
    {
        int nt = 0;
        for (signed char t : si.compTurret)
            nt += t;
        LOG_INFO(World, "armour: model {} for {}: {} (model in the entry {}), {} zones, {} modules, turret '{}' (memory sel {}, "
                        "gun {}), fire components {} ({} the turret's), bounding centre {:.2f},{:.2f},{:.2f}",
                 ls->Name(), (const char*)ve->cls, si.ok ? "used" : "NOT the entry's model - stock damage",
                 (const char*)ve->model, (int)si.zones.size(), (int)si.modules.size(), (const char*)si.turretBody,
                 si.turretSel, si.gunSel, (int)si.compTurret.size(), nt, si.bc.X(), si.bc.Y(), si.bc.Z());
        LOG_INFO(World, "armour: hull box {:.2f},{:.2f},{:.2f} .. {:.2f},{:.2f},{:.2f}  turret box {:.2f},{:.2f},{:.2f} .. "
                        "{:.2f},{:.2f},{:.2f}  gun {} ",
                 hull.lo.X(), hull.lo.Y(), hull.lo.Z(), hull.hi.X(), hull.hi.Y(), hull.hi.Z(), turret.lo.X(),
                 turret.lo.Y(), turret.lo.Z(), turret.hi.X(), turret.hi.Y(), turret.hi.Z(), gunBox.any ? "found" : "none");
    }
    return si;
}

bool InBox(const Zone& z, Vector3Par p)
{
    const float e = 0.02f;
    return p.X() >= z.lo[0] - e && p.X() <= z.hi[0] + e && p.Y() >= z.lo[1] - e && p.Y() <= z.hi[1] + e &&
           p.Z() >= z.lo[2] - e && p.Z() <= z.hi[2] + e;
}

// pt / nt: the hit point and the plate's normal in the hull's [0], the turret's [1], the gun's [2] frame
int FindZone(const ShapeInfo& si, const Vector3 pt[3], const Vector3 nt[3], bool haveN, int prefer)
{
    for (int pass = 0; pass < 3; pass++)
    {
        for (int i = 0; i < (int)si.zones.size(); i++)
        {
            const Zone& z = si.zones[i];
            const int f = z.turret >= 2 ? 2 : (z.turret > 0 ? 1 : 0);
            if (pass == 0 && prefer >= 0 && (f > 0) != (prefer > 0))
                continue;
            if (!InBox(z, pt[f]))
                continue;
            if (pass < 2 && z.facing && haveN &&
                nt[f] * Vector3(z.facingDir[0], z.facingDir[1], z.facingDir[2]) < z.facingMin)
                continue;
            return i;
        }
    }
    return -1;
}


// ---------------------------------------------------------------- scope, holds, glows
const void* g_scopeTarget = nullptr;
const void* g_scopeShot = nullptr;
float g_scopeDirect = 1, g_scopeComp = 1;

struct Held
{
    OLink<Object> shot;
    const void* key = nullptr;
    float until = 0;
};
std::vector<Held>& HeldList()
{
    static std::vector<Held> h;
    return h;
}
void Release(const Shot* s)
{
    auto& h = HeldList();
    h.erase(std::remove_if(h.begin(), h.end(), [s](const Held& x) { return x.key == s || !x.shot; }), h.end());
}

// the last penetration of each vehicle on this machine (the kill / turret events), and the
// owner's record for stage 2
struct Recent
{
    OLink<Object> veh;
    const void* key = nullptr;
    OLink<Object> shooter;
    float t = -1000;
    bool kill = false, turret = false;
};
std::vector<Recent>& Recents()
{
    static std::vector<Recent> r;
    return r;
}
void Remember(Object* veh, Object* shooter, bool killedNow)
{
    auto& r = Recents();
    r.erase(std::remove_if(r.begin(), r.end(), [veh](const Recent& x) { return !x.veh || x.key == veh || Now() - x.t > 60; }),
            r.end());
    Recent x;
    x.veh = veh;
    x.key = veh;
    x.shooter = shooter;
    x.t = Now();
    x.kill = killedNow;
    r.push_back(x);
    if (r.size() > 64)
        r.erase(r.begin());
}
Recent* RecentFor(const Object* veh, float within)
{
    for (auto& x : Recents())
        if (x.key == veh && x.veh && Now() - x.t <= within)
            return &x;
    return nullptr;
}

struct PenRec
{
    OLink<Object> veh;
    const void* key = nullptr;
    VehicleArmor::PenetrationRecord p;
};
std::vector<PenRec>& PenRecs()
{
    static std::vector<PenRec> r;
    return r;
}



// ---------------------------------------------------------------- effects (the wgpu renderer's paths)
// Sparks and chips go through ImpactDebris (the renderer's GPU debris), flames and smoke through the
// volumetric FireVolumes.  Visual only: every machine plays them from its own copy of the verdict.
Vector3 Cone(Vector3Par axis, float spread)
{
    Vector3 d;
    for (;;)
    {
        d = Vector3(Rnd() * 2 - 1, Rnd() * 2 - 1, Rnd() * 2 - 1);
        const float l = d.SquareSize();
        if (l > 1e-4f && l <= 1.0f)
            break;
    }
    return UnitV(axis + d * spread, axis);
}
float CameraDistance(Vector3Par pos)
{
    Camera* cam = GScene ? GScene->GetCamera() : nullptr;
    return cam ? cam->Position().Distance(pos) : 0.0f;
}
// a shower of hot metal sparks and a few steel chips off a plate
void Shower(Vector3Par pos, Vector3Par normal, Vector3Par dir, float pieces, float speed, float spread, float sparks,
            float maxPiece)
{
    const float detail = ImpactDebris::DistanceDetail(CameraDistance(pos));
    if (detail <= 0.0f)
        return;
    ImpactDebris::Burst b;
    b.pos = pos;
    b.normal = normal;
    b.dir = dir;
    b.pieces = std::max(2.0f, std::round(pieces * std::max(detail, 0.4f)));
    b.speed = speed;
    b.spread = spread;
    b.color[0] = 0.30f, b.color[1] = 0.30f, b.color[2] = 0.29f; // steel
    b.maxPiece = maxPiece;
    b.elongation = 1.6f;
    b.flatness = 0.5f;
    b.sparks = sparks;
    b.restitution = 0.45f;
    b.jitter = 0.04f;
    b.lifeScale = 1.0f;
    b.dust = 0.0f;
    b.detail = detail;
    ImpactDebris::Report(b);
}
// the puff of dust and paint a plate throws up
void PlateDust(Vector3Par pos, Vector3Par normal, float amount)
{
    ImpactDebris::Burst b;
    b.pos = pos;
    b.normal = normal;
    b.dir = normal;
    b.pieces = 0;
    b.speed = 2.0f;
    b.spread = 0.7f;
    b.color[0] = 0.40f, b.color[1] = 0.38f, b.color[2] = 0.33f;
    b.dust = amount;
    b.detail = ImpactDebris::DistanceDetail(CameraDistance(pos));
    if (b.detail > 0.0f)
        ImpactDebris::Report(b);
}

// the ring of the round glancing off steel: the stock bullets' ricochet recordings, a heavy round's
// played slower and louder
void Clang(Vector3Par pos, bool heavy)
{
    if (!GSoundScene)
        return;
    static const char* const names[] = {"Weapons\\Hits\\RicoA", "Weapons\\Hits\\RicoB", "Weapons\\Hits\\RicoC",
                                        "Weapons\\Hits\\RicoD", "Weapons\\Hits\\RicoE", "Weapons\\Hits\\RicoF",
                                        "Weapons\\Hits\\RicoG"};
    const int i = std::min(int(Rnd() * 7), 6);
    const RString name = GetSoundName(names[i]);
    const float vol = heavy ? 1.0f : 0.05f;
    const float freq = heavy ? Rnd(0.45f, 0.6f) : Rnd(0.9f, 1.15f);
    IWave* sound = GSoundScene->OpenAndPlayOnce(name, pos, VZero, vol, freq);
    if (sound)
    {
        GSoundScene->SimulateSpeedOfSound(sound);
        GSoundScene->AddSound(sound);
    }
}

// the outcome's own look (the stock hit / burst effects stay as they were); `stock`: also what the
// round's copy would have shown at the plate itself (a kinetic copy that waited for the verdict)
void Effects(const ArmorVerdict& v, bool stock)
{
    (void)stock;
    const Vector3 d = UnitV(v.vel, Vector3(0, 0, 1));
    const Vector3 n = UnitV(v.normal, -d);
    const bool heavy = !v.small;
    switch (v.outcome)
    {
        case AORicochet:
        {
            const Vector3 o = UnitV(v.out, n);
            // a fan of sparks after the round, a few skidding along the plate
            Shower(v.pos + n * 0.05f, n, o, heavy ? 22.0f : 5.0f, heavy ? 28.0f : 14.0f, 0.18f, 1.0f,
                   heavy ? 0.03f : 0.012f);
            if (heavy)
                Shower(v.pos + n * 0.05f, n, UnitV(o - n * (o * n), o), 8.0f, 8.0f, 0.5f, 0.6f, 0.02f);
            Clang(v.pos, heavy);
            break;
        }
        case AONoPen:
            if (heavy)
            {
                Shower(v.pos + n * 0.05f, n, UnitV(n * 0.8f - d * 0.2f, n), 18.0f, 14.0f, 0.8f, 0.9f, 0.03f);
                PlateDust(v.pos + n * 0.1f, n, 4.0f);
            }
            if (heavy && VehicleArmor::Kinetic(v.kind))
                Clang(v.pos, true);
            break;
        case AOFuseFail:
            Shower(v.pos + n * 0.05f, n, n, 8.0f, 8.0f, 0.9f, 0.5f, 0.02f);
            Clang(v.pos, false);
            break;
        case AOPen:
            if (heavy)
            {
                // the flash at the hole and dark smoke pouring out of it for a few seconds
                Shower(v.pos + n * 0.05f, n, n, 16.0f, 16.0f, 0.6f, 1.0f, 0.03f);
                const float c[4] = {0.012f, 0.012f, 0.014f, 1.0f};
                SpawnFireVolume(v.pos + n * 0.2f, 0.45f, 0.7f, 0.5f, FireKindExplosion, c);
                SpawnFireVolume(v.pos + n * 0.3f, 0.5f, 0.9f, 4.0f, FireKindSmoke, c);
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------- events
void Events(Object* shooter, Object* target, const ArmorVerdict& v)
{
    using ArmorEvents::Ev;
    EntityAI* s = dyn_cast<EntityAI>(shooter);
    EntityAI* t = dyn_cast<EntityAI>(target);
    const bool killed = target && target->IsDammageDestroyed();
    auto notify = [](EntityAI* who, Ev e) {
        if (!who)
            return;
        ArmorEvents::Notify(who, e);
        if (C().log > 0)
            LOG_INFO(World, "armour: event {} for {}", ArmorEvents::Name(e), (const char*)who->GetDebugName());
    };
    if (v.small)
    {
        if (v.outcome == AOPen)
            notify(t, Ev::HitPen);
        return;
    }
    switch (v.outcome)
    {
        case AORicochet:
            notify(s, Ev::ShotRicochet);
            notify(t, Ev::HitRicochet);
            break;
        case AONoPen:
            notify(s, Ev::ShotNoPen);
            notify(t, Ev::HitNoPen);
            break;
        case AOFuseFail:
            notify(s, Ev::ShotDud);
            notify(t, Ev::HitNoPen);
            break;
        case AOPen:
            notify(s, killed ? Ev::ShotKill : Ev::ShotPen);
            notify(t, Ev::HitPen);
            break;
        default:
            break;
    }
}


void LogVerdict(const char* where, const Object* target, const RString& ammo, const ArmorVerdict& v)
{
    if (C().log <= 0)
        return;
    LOG_INFO(World,
             "{} {} ({}) -> {} {}{} angle {:.0f} (glance {:.0f}) t {:.0f} eff {:.0f} pen {:.0f} at {:.0f} m "
             "{:.0f} m/s: {} (damage x{:.2f}, hit points x{:.2f})",
             where, (const char*)ammo, KindName(v.kind), target ? (const char*)target->GetDebugName() : "?",
             (const char*)v.zoneName, v.turretHit ? " [turret part]" : "", v.angle, v.angleVis, v.thick, v.eff, v.pen,
             v.range, v.speed, OutcomeName(v.outcome), v.directScale, v.componentScale);
}

void NotePen(Object* target, const ArmorVerdict& v, const RString& ammo, float spall)
{
    if (!target || !target->IsLocal())
        return;
    auto& r = PenRecs();
    r.erase(std::remove_if(r.begin(), r.end(), [target](const PenRec& x) { return !x.veh || x.key == target; }), r.end());
    PenRec x;
    x.veh = target;
    x.key = target;
    const Matrix4 inv = target->WorldInvTransform();
    x.p.time = Now();
    x.p.entryModel = inv.FastTransform(v.pos);
    x.p.dirModel = UnitV(inv.Rotate(v.vel), VForward);
    x.p.residual = std::max(v.pen - v.eff, 0.0f);
    x.p.spall = spall;
    x.p.kind = v.kind;
    x.p.zone = v.zone;
    x.p.ammo = ammo;
    r.push_back(x);
    if (r.size() > 64)
        r.erase(r.begin());
    if (C().log > 0)
        LOG_INFO(World, "penetration of {} kept for stage 2: entry {:.2f},{:.2f},{:.2f} (model), {:.0f} mm left, "
                        "spall {:.2f}",
                 (const char*)target->GetDebugName(), x.p.entryModel.X(), x.p.entryModel.Y(), x.p.entryModel.Z(),
                 x.p.residual, spall);
}

int PackInfo(const ArmorVerdict& v)
{
    return (v.outcome & 7) | ((v.kind & 7) << 3) | (((std::max(v.zone, -1) + 1) & 255) << 6) |
           (v.turretHit ? 1 << 14 : 0) | (v.external ? 1 << 15 : 0) | (v.small ? 1 << 16 : 0);
}


// ================================================================ stage 2: behind the armour
enum ModEv
{
    MEModule = 0, // a module damaged / destroyed (kind, state)
    MECrewWounded,
    MECrewKilled,
    MEFire,
    MEBlowout,
    MESpall,
    MEImmobilized,
    MEBailOut,
    MECount
};
const char* const kSeatNames[] = {"", "driver", "gunner", "commander", "loader", "cargo"};
int SeatIndex(const RString& s)
{
    for (int i = 1; i < 6; i++)
        if (!stricmp(s, kSeatNames[i]))
            return i;
    return 0;
}

// the owner's state of a vehicle's modules
struct ModState
{
    OLink<Object> veh;
    const void* key = nullptr;
    std::vector<float> dmg;
    std::vector<uint8_t> state;
    bool immobile = false, bailed = false;
};
std::vector<ModState>& ModStates()
{
    static std::vector<ModState> s;
    return s;
}
ModState* ModStateFor(Object* veh, size_t n, bool make)
{
    auto& s = ModStates();
    for (auto& x : s)
        if (x.key == veh && x.veh)
            return &x;
    if (!make)
        return nullptr;
    s.erase(std::remove_if(s.begin(), s.end(), [](const ModState& x) { return !x.veh; }), s.end());
    ModState m;
    m.veh = veh;
    m.key = veh;
    m.dmg.assign(n, 0.0f);
    m.state.assign(n, 0);
    s.push_back(m);
    return &s.back();
}

// a fire / a vent burning on a vehicle (every machine: the look and the suppression's events)
struct Burn
{
    OLink<Object> veh;
    const void* key = nullptr;
    Vector3 model = VZero;
    float t0 = 0;
    bool blowout = false;
    bool started = false;
    int phase = 0; // 0 burning, 1 suppressed (fire) / dying down (vent)
    float nextPuff = 0;
};
std::vector<Burn>& Burns()
{
    static std::vector<Burn> b;
    return b;
}

void Notify2(Object* veh, ArmorEvents::Ev e, const char* module, const char* seat)
{
    EntityAI* v = dyn_cast<EntityAI>(veh);
    if (!v)
        return;
    ArmorEvents::Notify(v, e, module, seat);
    if (C().log > 0)
        LOG_INFO(World, "event {} for {}{}{}{}{}", ArmorEvents::Name(e), (const char*)v->GetDebugName(),
                 module ? " module " : "", module ? module : "", seat ? " seat " : "", seat ? seat : "");
}

void StartBurn(Object* veh, Vector3Par model, bool blowout)
{
    auto& b = Burns();
    b.erase(std::remove_if(b.begin(), b.end(), [veh](const Burn& x) { return !x.veh || x.key == veh; }), b.end());
    Burn x;
    x.veh = veh;
    x.key = veh;
    x.model = model;
    x.t0 = Now();
    x.blowout = blowout;
    b.push_back(x);
}

// a module event on this machine: the crew voice, the look of a fire / a vent
void LocalModEvent(Object* veh, int ev, int kind, int seat, Vector3Par worldPos)
{
    using ArmorEvents::Ev;
    const char* kname = kind >= 0 && kind < MKCount ? ArmorData::ModKindName(kind) : nullptr;
    const char* sname = seat > 0 && seat < 6 ? kSeatNames[seat] : nullptr;
    switch (ev)
    {
        case MEModule:
            Notify2(veh, Ev::Module, kname, sname);
            break;
        case MECrewWounded:
            Notify2(veh, Ev::CrewWounded, nullptr, sname);
            break;
        case MECrewKilled:
            Notify2(veh, Ev::CrewKilled, nullptr, sname);
            break;
        case MEFire:
            Notify2(veh, Ev::Fire, kname, nullptr);
            StartBurn(veh, veh->WorldInvTransform().FastTransform(worldPos), false);
            break;
        case MEBlowout:
            Notify2(veh, Ev::AmmoBlowout, kname, nullptr);
            StartBurn(veh, veh->WorldInvTransform().FastTransform(worldPos), true);
            break;
        case MESpall:
            Notify2(veh, Ev::Spall, nullptr, nullptr);
            break;
        case MEImmobilized:
            Notify2(veh, Ev::Immobilized, kname, nullptr);
            break;
        case MEBailOut:
            Notify2(veh, Ev::BailOut, nullptr, nullptr);
            break;
        default:
            break;
    }
}

// the owner: here and to every other machine
void ModEvent(Object* veh, Object* shooter, int ev, int kind, int seat, Vector3Par worldPos)
{
    LocalModEvent(veh, ev, kind, seat, worldPos);
    const int info = AOModule | ((ev & 15) << 3) | (((kind + 1) & 15) << 7) | ((seat & 7) << 11);
    GetNetworkManager().ArmorHit(veh, nullptr, shooter, RString(), info, worldPos, VZero, VZero, 0, 0);
}

// a stock hit point by its config class (HitEngine, HitGun, HitTurret ...): raised to at least v
bool RaiseHit(EntityAI* veh, const char* cfgClass, float v)
{
    const EntityType* type = veh->GetVehicleType();
    const ParamEntry* cls = type ? (const ParamEntry*)type->_par : nullptr;
    const RString name = ConfigString(cls, cfgClass, "name");
    if (name.GetLength() == 0)
    {
        if (C().log > 0) // 
            LOG_WARN(World, "{} has no config {}", (const char*)veh->GetDebugName(), cfgClass);
        return false;
    }
    const HitPointList& hps = veh->GetType()->GetHitPoints();
    for (int i = 0; i < hps.Size(); i++)
    {
        if (stricmp(veh->HitpointName(i), name))
            continue;
        const float cur = veh->GetHitCont(*hps[i]);
        if (v > cur)
            veh->ChangeHit(i, v);
        if (C().log > 0) // the module's consequence on the stock hit point
            LOG_INFO(World, "hit point {} ({}) of {}: {:.2f} -> {:.2f}", cfgClass, (const char*)name,
                     (const char*)veh->GetDebugName(), cur, std::max(cur, v));
        return true;
    }
    if (C().log > 0)
        LOG_WARN(World, "{} has no hit point {} ({})", (const char*)veh->GetDebugName(), cfgClass,
                 (const char*)name);
    return false;
}

Person* SeatMan(EntityAI* veh, int seat)
{
    Transport* t = dyn_cast<Transport>(veh);
    if (!t)
        return nullptr;
    switch (seat)
    {
        case 1:
            return t->Driver();
        case 2:
            return t->Gunner();
        case 3:
            return t->Commander();
        default:
        {
            const ManCargo& c = t->GetManCargo();
            for (int i = 0; i < c.Size(); i++)
                if (c[i] && !c[i]->IsDammageDestroyed())
                    return c[i];
            return nullptr;
        }
    }
}

void HurtMan(Person* man, EntityAI* killer, float val, const RString& ammo)
{
    if (!man || man->IsDammageDestroyed())
        return;
    if (man->IsLocal())
        man->DoDammage(killer, VZero, val, 1.0f, ammo);
    else
        GetNetworkManager().AskForDammage(man, killer, VZero, val, 1.0f, ammo);
}

float RayBox(Vector3Par o, Vector3Par d, const float lo[3], const float hi[3], float len)
{
    const float oo[3] = {o.X(), o.Y(), o.Z()}, dd[3] = {d.X(), d.Y(), d.Z()};
    return ArmorMaths::RayBox(oo, dd, lo, hi, len);
}

// what a module's new state does (the owner)
void ModuleConsequence(EntityAI* veh, const Module& m, int newState, Object* shooter, const RString& ammo,
                       Vector3Par worldPos, ModState& ms)
{
    EntityAI* killer = dyn_cast<EntityAI>(shooter);
    const bool dead = newState >= 2;
    switch (m.kind)
    {
        case MKCrew:
        {
            Person* man = SeatMan(veh, SeatIndex(m.seat));
            if (!man || man->IsDammageDestroyed())
                return; // an empty (or already dead) seat - no crew event
            HurtMan(man, killer, dead ? 3.0f : 0.45f, ammo);
            ModEvent(veh, shooter, dead ? MECrewKilled : MECrewWounded, m.kind, SeatIndex(m.seat), worldPos);
            return;
        }
        case MKEngine:
        case MKTransmission:
            RaiseHit(veh, "HitEngine", dead ? 0.95f : 0.5f);
            ModEvent(veh, shooter, MEModule, m.kind, 0, worldPos);
            if (dead && !ms.immobile)
            {
                ms.immobile = true;
                ModEvent(veh, shooter, MEImmobilized, m.kind, 0, worldPos);
            }
            return;
        case MKBreech:
        case MKBarrel:
            RaiseHit(veh, "HitGun", dead ? 0.95f : 0.5f);
            ModEvent(veh, shooter, MEModule, m.kind, 0, worldPos);
            return;
        case MKTurretDrive:
            RaiseHit(veh, "HitTurret", dead ? 0.8f : 0.5f); // (0.9 would silence the gun)
            ModEvent(veh, shooter, MEModule, m.kind, 0, worldPos);
            return;
        case MKTrack:
            RaiseHit(veh, m.lo[0] + m.hi[0] < 0 ? "HitLTrack" : "HitRTrack", dead ? 0.95f : 0.5f);
            ModEvent(veh, shooter, MEModule, m.kind, 0, worldPos);
            return;
        case MKFuel:
            ModEvent(veh, shooter, MEFire, m.kind, 0, worldPos);
            break;
        case MKAmmo:
            if (m.blowout)
            {
                // the bustle vents through its panels: the crew lives, the vehicle smokes and burns out there
                ModEvent(veh, shooter, MEBlowout, m.kind, 0, worldPos);
                RaiseHit(veh, "HitTurret", 0.5f);
            }
            else
            {
                // decision 1: a good hit in the ammunition kills the vehicle (the destruct lane's cook-off)
                ModEvent(veh, shooter, MEModule, m.kind, 0, worldPos);
                if (!veh->IsDammageDestroyed())
                    veh->DoDammage(killer, VZero, 50.0f, -1.0f, ammo);
                return;
            }
            break;
        default: // sight, radio: their state (the FCS lane / the card read it)
            ModEvent(veh, shooter, MEModule, m.kind, 0, worldPos);
            return;
    }
    // a fire or a vent on a vehicle that cannot move: the crew gets out
    if (ms.immobile && !ms.bailed)
    {
        ms.bailed = true;
        ModEvent(veh, shooter, MEBailOut, -1, 0, worldPos);
    }
}

// the spall cone of a penetration (on the vehicle's owner)
void ApplySpall(Object* target, const ArmorVerdict& v, float spall, Object* shooter, const RString& ammo)
{
    EntityAI* veh = dyn_cast<EntityAI>(target);
    if (!veh || !veh->IsLocal() || veh->IsDammageDestroyed())
        return;
    const VehicleEntry* ve = EntryFor(veh);
    if (!ve)
        return;
    const ShapeInfo& si = InfoFor(veh, ve);
    if (!si.ok || si.modules.empty())
        return;
    const ArmorMaths::SpallCone cn = ArmorMaths::ConeFor(v.kind);
    const float e0 = ArmorMaths::SpallEnergy(cn, spall, v.pen, v.eff);
    const Matrix4 toModel = veh->WorldInvTransform();
    const Vector3 dM = UnitV(toModel.Rotate(UnitV(v.vel, VForward)), Vector3(0, 0, 1));
    const Vector3 oM = toModel.FastTransform(v.pos) + dM * (v.eff * 0.001f + 0.05f);
    Matrix4 tm = MIdentity;
    if (si.turretSel >= 0)
        veh->AnimateMatrix(tm, si.mem, si.turretSel);
    const Matrix4 tInv = tm.InverseScaled();
    const Vector3 oT = tInv.FastTransform(oM) + si.bc, oH = oM + si.bc;
    const size_t n = si.modules.size();
    ModState* ms = ModStateFor(veh, n, true);
    std::vector<float> got(n, 0.0f);
    const float spread = tanf(cn.halfAngleDeg / kDeg);
    for (int r = 0; r < cn.rays; r++)
    {
        const Vector3 d = r == 0 ? dM : Cone(dM, spread * sqrtf(Rnd()));
        const Vector3 dT = tInv.Rotate(d);
        float best1 = 1e9f, best2 = 1e9f;
        int m1 = -1, m2 = -1;
        for (size_t i = 0; i < n; i++)
        {
            const Module& m = si.modules[i];
            const float t = m.turret > 0 ? RayBox(oT, dT, m.lo, m.hi, cn.length) : RayBox(oH, d, m.lo, m.hi, cn.length);
            if (t < 0)
                continue;
            if (t < best1)
            {
                best2 = best1, m2 = m1;
                best1 = t, m1 = int(i);
            }
            else if (t < best2)
                best2 = t, m2 = int(i);
        }
        if (m1 >= 0)
            got[m1] += e0;
        if (m2 >= 0)
            got[m2] += e0 * ArmorMaths::kSecondModuleShare;
    }
    bool anyChange = false;
    for (size_t i = 0; i < n; i++)
    {
        if (got[i] <= 0)
            continue;
        const Module& m = si.modules[i];
        ms->dmg[i] += got[i];
        const int st = ArmorMaths::ModuleState(ms->dmg[i], m.hp);
        if (C().log > 0)
            LOG_INFO(World, "spall -> {} {} ({}) +{:.2f} = {:.2f} of hp {:.1f}{}", (const char*)veh->GetDebugName(),
                     (const char*)m.name, ArmorData::ModKindName(m.kind), got[i], ms->dmg[i], m.hp,
                     st > ms->state[i] ? (st == 2 ? ": DESTROYED" : ": damaged") : "");
        if (st > ms->state[i])
        {
            ms->state[i] = (uint8_t)st;
            anyChange = true;
            const Vector3 c((m.lo[0] + m.hi[0]) * 0.5f, (m.lo[1] + m.hi[1]) * 0.5f, (m.lo[2] + m.hi[2]) * 0.5f);
            const Vector3 cm = m.turret > 0 ? tm.FastTransform(c - si.bc) : c - si.bc;
            ModuleConsequence(veh, m, st, shooter, ammo, veh->PositionModelToWorld(cm), *ms);
            if (veh->IsDammageDestroyed())
                break;
        }
    }
    if (!anyChange && !veh->IsDammageDestroyed())
        ModEvent(veh, shooter, MESpall, -1, 0, v.pos);
    if (C().log > 0)
        LOG_INFO(World, "spall of {} into {}: {} rays x {:.2f} ({:.0f} deg, {:.1f} m), pen left {:.0f} mm",
                 (const char*)ammo, (const char*)veh->GetDebugName(), cn.rays, e0, cn.halfAngleDeg, cn.length, v.pen - v.eff);
}

float SpallOf(const RString& ammo)
{
    if (ammo.GetLength() == 0)
        return 1.0f;
    const ParamEntry* cls = Pars.FindEntry("CfgAmmo") ? (Pars >> "CfgAmmo").FindEntry(ammo) : nullptr;
    const ParamEntry* root = Pars.FindEntry("CfgAmmo");
    for (int guard = 0; cls && guard < 32; guard++)
    {
        const int idx = AmmoIndexForClass(cls->GetName());
        if (idx >= 0)
            return D().ammo[idx]->spall;
        const ParamClass* pc = cls->GetClassInterface();
        const char* base = pc ? pc->GetBaseName() : nullptr;
        cls = base && root ? root->FindEntry(base) : nullptr;
    }
    return 1.0f;
}
} // namespace



// ================================================================ API
namespace VehicleArmor
{
bool Enabled()
{
    return C().on;
}

int KindOf(const AmmoType* ammo)
{
    const AmmoEntry* a = C().on ? AmmoFor(ammo) : nullptr;
    return a ? a->kind : -1;
}

namespace
{
// A hit's plate normal (model space, facing against the path) when the sweep gave none: the face of the
// model's own bounding box nearest to the hit point.
Vector3 BoxFaceNormal(const Object* target, Vector3Par pM, Vector3Par dM)
{
    LODShape* ls = target->GetShape();
    const Vector3 lo = ls->Min(), hi = ls->Max();
    float best = 1e9f;
    Vector3 n = -dM;
    for (int k = 0; k < 3; k++)
    {
        const float dLo = fabsf(pM[k] - lo[k]), dHi = fabsf(hi[k] - pM[k]);
        Vector3 a = VZero;
        if (dLo < best)
        {
            best = dLo;
            a[k] = -1;
            n = a;
        }
        a = VZero;
        if (dHi < best)
        {
            best = dHi;
            a[k] = 1;
            n = a;
        }
    }
    return n;
}
} // namespace

bool Decide(Shot* shot, Object* target, const CollisionInfo& info, Vector3Par vel, ArmorVerdict& v)
{
    if (!C().on || !shot || !target || info.hierLevel != 0 || info.object.GetRef() != target)
        return false;
    EntityAI* veh = dyn_cast<EntityAI>(target);
    if (!veh || veh->IsDammageDestroyed() || !target->GetShape())
        return false;
    const VehicleEntry* ve = EntryFor(veh);
    if (!ve)
        return false;
    const AmmoEntry* ae = AmmoFor(shot->Type());
    if (!ae)
    {
        if (C().log > 1)
            LOG_INFO(World, "armour: {} on {} - no penetration data, stock damage", (const char*)shot->Type()->GetName(),
                     (const char*)target->GetDebugName());
        return false;
    }
    const ShapeInfo& si = InfoFor(veh, ve);
    if (!si.ok || si.zones.empty())
        return false;

    v = ArmorVerdict();
    v.kind = ae->kind;
    v.small = ae->kind == AKBullet || dyn_cast<ShotBullet>(shot) != nullptr;
    const Vector3 pM = info.pos;
    v.pos = target->PositionModelToTop(pM);
    v.vel = vel;
    v.speed = vel.Size();
    const Vector3 dW = UnitV(vel, shot->Direction());
    const Matrix4 toModel = target->WorldInvTransform();
    const Matrix4 toWorld = target->WorldTransform();
    const Vector3 dM = UnitV(toModel.Rotate(dW), Vector3(0, 0, 1));

    // the plate: the fire geometry's surface normal at the hit (the sweep's own, facing either way - turned
    // against the path), else the model's nearest box face
    Vector3 nM = info.surfaceNormal;
    const bool haveFire = nM.SquareSize() > 0.25f;
    if (haveFire)
    {
        nM.Normalize();
        if (nM * dM > 0)
            nM = -nM;
    }
    else
        nM = BoxFaceNormal(target, pM, dM);
    const float angle = acosf(ClampF(-(nM * dM), 0.0f, 1.0f)) * ArmorMaths::kDeg;
    v.angle = angle;
    v.angleVis = angle;
    const float aGlance = angle;
    v.normal = UnitV(toWorld.Rotate(nM), -dW);

    // the zone: hull / turret / gun frames (the armour frame = model space + the bounding centre)
    v.turretHit = info.component >= 0 && info.component < (int)si.compTurret.size() && si.compTurret[info.component];
    Vector3 pt[3], nt[3];
    pt[0] = pM + si.bc;
    nt[0] = nM;
    Matrix4 tm = MIdentity, gm = MIdentity;
    if (si.turretSel >= 0)
        target->AnimateMatrix(tm, si.mem, si.turretSel);
    if (si.gunSel >= 0)
        target->AnimateMatrix(gm, si.mem, si.gunSel);
    const Matrix4 tInv = tm.InverseScaled(), gInv = gm.InverseScaled();
    pt[1] = tInv.FastTransform(pM) + si.bc;
    nt[1] = tInv.Rotate(nM);
    pt[2] = gInv.FastTransform(pM) + si.bc;
    nt[2] = gInv.Rotate(nM);
    const int prefer = si.compTurret.empty() ? -1 : (v.turretHit ? 1 : 0);
    const int zi = FindZone(si, pt, nt, true, prefer);
    if (zi < 0)
    {
        if (C().log > 0)
            LOG_INFO(World, "armour: {} on {}: no zone holds {:.2f},{:.2f},{:.2f} (turret frame {:.2f},{:.2f},{:.2f}) - "
                            "stock damage",
                     (const char*)shot->Type()->GetName(), (const char*)target->GetDebugName(), pt[0].X(), pt[0].Y(),
                     pt[0].Z(), pt[1].X(), pt[1].Y(), pt[1].Z());
        return false;
    }
    const Zone& z = si.zones[zi];
    v.zone = zi;
    v.zoneName = z.name;
    v.external = z.external;

    // the round
    const EntityAI* owner = shot->GetOwner();
    v.range = owner ? owner->Position().Distance(v.pos) : 0.0f;
    v.pen = PenAt(*ae, v.range);
    const bool shaped = ArmorMaths::Shaped(ae->kind);
    v.thick = shaped ? z.ce : z.ke;
    v.eff = ArmorMaths::EffectiveThickness(v.thick, v.angle);

    ArmorMaths::RoundData rd;
    rd.kind = ae->kind;
    rd.ricochet = ae->ricochet;
    rd.fuseFail = ae->fuseFail;
    ArmorOutcome o = (ArmorOutcome)ArmorMaths::Decide(rd, ve->light, aGlance, v.pen, v.eff, Rnd());
    if (C().force != AONone)
    {
        o = (ArmorOutcome)C().force;
        if (o == AORicochet && !Kinetic(ae->kind))
            o = AOFuseFail;
        if (o == AOFuseFail && Kinetic(ae->kind))
            o = AORicochet;
    }
    v.outcome = o;
    const ArmorMaths::Scale sc = ArmorMaths::Scales((ArmorMaths::Outcome)o, v.kind, v.external, ve->light,
                                                    !si.modules.empty(), v.pen, v.eff);
    v.directScale = C().noDamage ? 0.0f : sc.direct;
    v.componentScale = C().noDamage ? 0.0f : sc.component;

    if (o == AORicochet)
    {
        const float d3[3] = {dW.X(), dW.Y(), dW.Z()};
        const float n3[3] = {v.normal.X(), v.normal.Y(), v.normal.Z()};
        const float jit[3] = {Rnd() - 0.5f, Rnd() - 0.5f, Rnd() - 0.5f};
        float out[3];
        ArmorMaths::RicochetOut(d3, n3, v.speed, aGlance, ae->ricochet, Rnd(), jit, out);
        v.out = Vector3(out[0], out[1], out[2]);
    }
    LogVerdict(shot->IsLocal() ? "hit" : "hit (copy)", target, RString(shot->Type()->GetName()), v);
    if (C().log > 1)
        LOG_INFO(World, "armour:   fire normal {} ({:.0f} deg), model point {:.2f},{:.2f},{:.2f}",
                 haveFire ? "yes" : "box face", angle, pt[0].X(), pt[0].Y(), pt[0].Z());
    return true;
}

void Commit(Shot* shot, Object* target, const ArmorVerdict& v, bool local)
{
    if (!target)
        return;
    Object* shooter = shot ? shot->GetOwner() : nullptr;
    const RString ammo = shot ? RString(shot->Type()->GetName()) : RString();
    Effects(v, false);
    Events(shooter, target, v);
    if (v.outcome == AOPen && !v.small)
    {
        Remember(target, shooter, target->IsDammageDestroyed());
        const AmmoEntry* ae = shot ? AmmoFor(shot->Type()) : nullptr;
        NotePen(target, v, ammo, ae ? ae->spall : 1.0f);
    }
    // stage 2: behind the armour, where the vehicle is local (a bullet: on its own copy there)
    if (v.outcome == AOPen && target->IsLocal())
    {
        const AmmoEntry* ae = shot ? AmmoFor(shot->Type()) : nullptr;
        ApplySpall(target, v, ae ? ae->spall : 1.0f, shooter, ammo);
    }
    if (local && !v.small)
    {
        GetNetworkManager().ArmorHit(target, shot, shooter, ammo, PackInfo(v), v.pos, v.vel,
                                     v.outcome == AORicochet ? v.out : v.normal, v.eff, v.pen);
    }
}

void Hold(Shot* shot, Object* target, Vector3Par pos)
{
    if (!shot)
        return;
    auto& h = HeldList();
    const float now = Now();
    h.erase(std::remove_if(h.begin(), h.end(), [now](const Held& x) { return !x.shot || x.until < now - 5; }), h.end());
    for (auto& x : h)
        if (x.key == shot)
            return;
    Held x;
    x.shot = shot;
    x.key = shot;
    x.until = now + 1.5f;
    h.push_back(x);
    shot->Move(pos);
    if (C().log > 0)
        LOG_INFO(World, "armour: copy of {} waits at {} for the owner's verdict", (const char*)shot->Type()->GetName(),
                 target ? (const char*)target->GetDebugName() : "?");
}

int HoldState(const Shot* shot)
{
    auto& h = HeldList();
    if (h.empty())
        return 0;
    for (auto& x : h)
        if (x.key == shot)
            return Now() > x.until ? 2 : 1;
    return 0;
}

DamageScope::DamageScope(Object* target, const Shot* shot, const ArmorVerdict& v)
    : _prevTarget(g_scopeTarget), _prevShot(g_scopeShot), _prevDirect(g_scopeDirect), _prevComp(g_scopeComp)
{
    g_scopeTarget = target;
    g_scopeShot = shot;
    g_scopeDirect = target ? v.directScale : 1.0f;
    g_scopeComp = target ? v.componentScale : 1.0f;
}
DamageScope::~DamageScope()
{
    g_scopeTarget = _prevTarget;
    g_scopeShot = _prevShot;
    g_scopeDirect = _prevDirect;
    g_scopeComp = _prevComp;
}

float BlastImpulseFactor(const Object* vehicle)
{
    if (!C().on || !vehicle)
        return 1.0f;
    const VehicleEntry* ve = EntryFor(vehicle);
    if (!ve || !InfoFor(vehicle, ve).ok)
        return 1.0f;
    return ve->blastImpulse;
}

// the modules decide what a hit inside does (Tank::Simulate: no stock engine-kill explosion)
bool HasModules(const Object* vehicle)
{
    if (!C().on || !vehicle)
        return false;
    const VehicleEntry* ve = EntryFor(vehicle);
    if (!ve)
        return false;
    const ShapeInfo& si = InfoFor(vehicle, ve);
    return si.ok && !si.modules.empty();
}

float DamageFactor(const Object* obj, const Shot* shot)
{
    if (!g_scopeTarget || obj != g_scopeTarget || shot != g_scopeShot)
        return 1.0f;
    return g_scopeDirect;
}

float ComponentFactor(const Object* obj, const Shot* shot)
{
    if (!g_scopeTarget || obj != g_scopeTarget || shot != g_scopeShot)
        return 1.0f;
    return g_scopeComp;
}

void OnNet(Object* target, Object* shotObj, Object* shooter, const RString& ammo, int info, Vector3Par pos,
           Vector3Par vel, Vector3Par out, float eff, float pen)
{
    if (!C().on)
        return;
    if ((info & 7) == AOModule)
    {
        // stage 2: a module / crew / fire event from the vehicle's owner
        if (target)
            LocalModEvent(target, (info >> 3) & 15, ((info >> 7) & 15) - 1, (info >> 11) & 7, pos);
        return;
    }
    ArmorVerdict v;
    v.outcome = (ArmorOutcome)(info & 7);
    v.kind = (info >> 3) & 7;
    v.zone = ((info >> 6) & 255) - 1;
    v.turretHit = (info & (1 << 14)) != 0;
    v.external = (info & (1 << 15)) != 0;
    v.small = (info & (1 << 16)) != 0;
    v.pos = pos;
    v.vel = vel;
    v.speed = vel.Size();
    v.eff = eff;
    v.pen = pen;
    const Vector3 d = UnitV(vel, VForward);
    if (v.outcome == AORicochet)
    {
        v.out = out;
        v.normal = UnitV(UnitV(out, -d) - d, -d);
    }
    else
        v.normal = UnitV(out, -d);
    if (target && v.zone >= 0)
    {
        const VehicleEntry* ve = EntryFor(target);
        if (ve && v.zone < (int)ve->zones.size())
            v.zoneName = ve->zones[v.zone].name;
    }
    // the round's copy here: it flies on from the plate, or it stopped there
    Shot* shot = dyn_cast<Shot>(shotObj);
    const bool held = shot && HoldState(shot) != 0;
    if (shot)
    {
        Release(shot);
        if (v.outcome == AORicochet)
        {
            shot->SetSpeed(v.out);
            shot->Move(pos + v.normal * 0.05f);
        }
        else if (held)
            shot->SetDelete();
    }
    LogVerdict(held ? "verdict (copy held)" : "verdict", target, ammo, v);
    Effects(v, held || (Kinetic(v.kind) && !shot));
    Events(shooter, target, v);
    if (v.outcome == AOPen && target)
    {
        Remember(target, shooter, target->IsDammageDestroyed());
        if (target->IsLocal())
        {
            const AmmoType* at = shot ? shot->Type() : nullptr;
            const AmmoEntry* ae = at ? AmmoFor(at) : nullptr;
            const float spall = ae ? ae->spall : SpallOf(ammo);
            NotePen(target, v, ammo, spall);
            ApplySpall(target, v, spall, shooter, ammo); // stage 2: the vehicle is ours
        }
    }
}

void OnDestroyed(Object* vehicle)
{
    if (!C().on || !vehicle)
        return;
    Recent* r = RecentFor(vehicle, 4.0f);
    if (!r || r->kill)
        return;
    r->kill = true;
    if (EntityAI* s = dyn_cast<EntityAI>(r->shooter.GetLink()))
    {
        ArmorEvents::Notify(s, ArmorEvents::Ev::ShotKill);
        if (C().log > 0)
            LOG_INFO(World, "armour: event ShotKill for {} ({} destroyed)", (const char*)s->GetDebugName(),
                     (const char*)vehicle->GetDebugName());
    }
}

const PenetrationRecord* LastPenetration(const Object* vehicle)
{
    for (auto it = PenRecs().rbegin(); it != PenRecs().rend(); ++it)
        if (it->key == vehicle && it->veh)
            return &it->p;
    return nullptr;
}

int Modules(const Object* vehicle, ModuleInfo* out, int max)
{
    const VehicleEntry* ve = vehicle ? EntryFor(vehicle) : nullptr;
    if (!ve)
        return 0;
    const ShapeInfo& si = InfoFor(vehicle, ve);
    const ModState* ms = nullptr;
    for (auto& x : ModStates())
        if (x.key == vehicle && x.veh)
            ms = &x;
    int n = 0;
    for (size_t i = 0; i < si.modules.size() && n < max; i++, n++)
    {
        const Module& m = si.modules[i];
        out[n].name = m.name;
        out[n].kind = RString(ArmorData::ModKindName(m.kind));
        out[n].seat = m.seat;
        out[n].health = ms ? ArmorMaths::ModuleHealth(ms->dmg[i], m.hp) : 1.0f;
        out[n].state = ms ? ms->state[i] : 0;
    }
    return n;
}

void FrameTick()
{
    auto& b = Burns();
    if (b.empty())
        return;
    const float now = Now();
    for (size_t i = 0; i < b.size();)
    {
        Burn& x = b[i];
        Object* veh = x.veh;
        const float age = now - x.t0;
        if (!veh || age > (x.blowout ? 6.0f : 7.0f))
        {
            if (veh && !x.blowout)
                Notify2(veh, ArmorEvents::Ev::FireOut, nullptr, nullptr);
            b.erase(b.begin() + i);
            continue;
        }
        // the automatic suppression: the fire is out 2.5 s after it caught
        if (!x.blowout && x.phase == 0 && age >= 2.5f)
        {
            x.phase = 1;
            Notify2(veh, ArmorEvents::Ev::FireAuto, nullptr, nullptr);
        }
        const Vector3 p = veh->PositionModelToTop(x.model);
        if (x.blowout)
        {
            // the vent: a column of flame and black smoke straight up out of the bustle's panels, then the
            // smoke thinning
            const float c[4] = {0.014f, 0.014f, 0.016f, 1.0f};
            if (!x.started)
            {
                x.started = true;
                SpawnFireVolume(p + Vector3(0, 0.6f, 0), 1.6f, 1.0f, 2.2f, FireKindExplosion, c);
                Shower(p + Vector3(0, 0.4f, 0), VUp, VUp, 24.0f, 16.0f, 0.5f, 1.0f, 0.04f);
            }
            ReportFireVolume(veh, p + Vector3(0, 0.3f, 0), age < 3.0f ? 1.4f : 0.9f, age < 3.0f ? 1.0f : 0.35f, 1.0f,
                             FireKindWreck, c);
        }
        else if (x.phase == 0)
        {
            const float c[4] = {0.014f, 0.014f, 0.016f, 1.0f};
            ReportFireVolume(veh, p + Vector3(0, 0.2f, 0), 0.9f, 0.9f, 0.9f, FireKindWreck, c);
        }
        else
        {
            // put out: the extinguisher's white cloud, thinning smoke
            const float c[4] = {0.5f, 0.5f, 0.5f, 0.6f};
            ReportFireVolume(veh, p + Vector3(0, 0.3f, 0), 0.7f, 0.0f, 0.4f, FireKindSmoke, c);
        }
        i++;
    }
}
} // namespace VehicleArmor
} // namespace Poseidon

