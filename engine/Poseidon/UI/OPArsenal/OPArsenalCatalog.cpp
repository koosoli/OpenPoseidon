// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/UI/OPArsenal/OPArsenalCatalog.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>

#include <algorithm>
#include <cctype>
#include <set>
#include <unordered_map>

namespace Poseidon::OPArsenal
{
namespace
{
// CWA's weapon and magazine slot bits (World/Entities/Weapons/Weapons.hpp), repeated here so the
// catalogue needs no engine header.
constexpr int kSlotPrimary = 0x1, kSlotHandGun = 0x2, kSlotSecondary = 0x10, kSlotHandGunItem = 0xE0, kSlotItem = 0xF00,
              kSlotBinocular = 0x3000, kHardMounted = 0x10000;

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

const ParamEntry* Find(const ParamEntry& cls, const char* name)
{
    return cls.IsClass() ? cls.FindEntry(name) : nullptr;
}

const ParamEntry* FindClass(const ParamEntry& cls, const char* name)
{
    const ParamEntry* e = Find(cls, name);
    return e && e->IsClass() ? e : nullptr;
}

float Num(const ParamEntry& cls, const char* name, float def = 0)
{
    const ParamEntry* e = Find(cls, name);
    if (!e || e->IsClass() || e->IsArray())
        return def;
    return static_cast<float>(*e);
}

std::string Text(const ParamEntry& cls, const char* name)
{
    const ParamEntry* e = Find(cls, name);
    if (!e || e->IsClass() || e->IsArray())
        return std::string();
    const RStringB value = *e;
    return std::string(static_cast<const char*>(value));
}

std::vector<std::string> Strings(const ParamEntry& cls, const char* name)
{
    std::vector<std::string> out;
    const ParamEntry* e = Find(cls, name);
    if (!e || !e->IsArray())
        return out;
    for (int i = 0; i < e->GetSize(); i++)
    {
        const RStringB value = (*e)[i];
        out.emplace_back(static_cast<const char*>(value));
    }
    return out;
}

// Arma 3 arsenals hide a class with scopeArsenal < 2 even when its scope is public.
int Scope(const ParamEntry& cls)
{
    if (const ParamEntry* e = Find(cls, "scopeArsenal"); e && !e->IsClass() && !e->IsArray())
        return static_cast<int>(static_cast<float>(*e));
    return static_cast<int>(Num(cls, "scope"));
}

// CfgPatches: which add-on lists a class (weapons[] and units[]).
std::unordered_map<std::string, std::string> PatchIndex(const ParamEntry& root)
{
    std::unordered_map<std::string, std::string> out;
    const ParamEntry* patches = FindClass(root, "CfgPatches");
    if (!patches)
        return out;
    for (int i = 0; i < patches->GetEntryCount(); i++)
    {
        const ParamEntry& patch = patches->GetEntry(i);
        if (!patch.IsClass())
            continue;
        const std::string name(static_cast<const char*>(patch.GetName()));
        for (const char* list : {"weapons", "units"})
            for (const std::string& cls : Strings(patch, list))
                out.emplace(Lower(cls), name);
    }
    return out;
}

std::string SourceOf(const std::unordered_map<std::string, std::string>& patches, const std::string& cls)
{
    const auto it = patches.find(Lower(cls));
    return it == patches.end() ? std::string() : it->second;
}

// A weapon's magazines: each muzzle's ("this" is the weapon itself), in order, without repeats.
std::vector<std::string> WeaponMagazines(const ParamEntry& weapons, const ParamEntry& weapon)
{
    std::vector<std::string> out;
    std::set<std::string> seen;
    std::vector<std::string> muzzles = Strings(weapon, "muzzles");
    if (muzzles.empty())
        muzzles.emplace_back("this");
    for (const std::string& muzzle : muzzles)
    {
        const ParamEntry* m = Lower(muzzle) == "this" ? &weapon : FindClass(weapon, muzzle.c_str());
        // CWA's Throw / Put name their muzzles after the magazine and keep the class at the root
        if (!m)
            m = FindClass(weapons, muzzle.c_str());
        if (!m)
            continue;
        for (const std::string& mag : Strings(*m, "magazines"))
            if (seen.insert(Lower(mag)).second)
                out.push_back(mag);
    }
    return out;
}

// What Throw and Put take: the throwables (grenades, smoke, satchels, mines).
std::set<std::string> ThrowableMagazines(const ParamEntry& weapons)
{
    std::set<std::string> out;
    for (const char* name : {"Throw", "Put"})
        if (const ParamEntry* w = FindClass(weapons, name))
            for (const std::string& mag : WeaponMagazines(weapons, *w))
                out.insert(Lower(mag));
    return out;
}

bool IsNightVisionName(const std::string& cls)
{
    const std::string l = Lower(cls);
    return l.find("nvg") != std::string::npos || l.find("nightvision") != std::string::npos;
}

// A weapon's first fire mode: the class itself ("this") or its first named mode; for rate and range.
const ParamEntry* FirstMode(const ParamEntry& weapon)
{
    const std::vector<std::string> modes = Strings(weapon, "modes");
    if (modes.empty() || Lower(modes.front()) == "this")
        return &weapon;
    const ParamEntry* m = FindClass(weapon, modes.front().c_str());
    return m ? m : &weapon;
}

void WeaponValues(const ParamEntry& weapon, Item& item)
{
    const ParamEntry* mode = FirstMode(weapon);
    const float reload = Num(*mode, "reloadTime");
    if (reload > 0.001f)
        item.rpm = 60.0f / reload;
    item.range = Num(*mode, "maxRange");
}

// Arma 3 worn gear: the strongest armour among ItemInfo's HitpointsProtectionInfo (or its plain armor).
float ArmorOf(const ParamEntry* info)
{
    if (!info)
        return 0;
    float best = Num(*info, "armor");
    if (const ParamEntry* hp = FindClass(*info, "HitpointsProtectionInfo"))
        for (int i = 0; i < hp->GetEntryCount(); i++)
            if (const ParamEntry& part = hp->GetEntry(i); part.IsClass())
                best = std::max(best, Num(part, "armor"));
    return best;
}

Origin OriginOf(int generation)
{
    return generation == 1 ? Origin::Arma1 : generation == 2 ? Origin::Arma2 : Origin::Arma3;
}

void SortByName(std::vector<Item>& items)
{
    std::stable_sort(items.begin(), items.end(),
                     [](const Item& a, const Item& b)
                     {
                         if (a.category != b.category)
                             return a.category < b.category;
                         return Lower(a.className) < Lower(b.className);
                     });
}
} // namespace

const char* CategoryLabel(Category category)
{
    switch (category)
    {
        case Category::Primary:
            return "Hauptwaffe";
        case Category::Launcher:
            return "Werfer";
        case Category::Handgun:
            return "Pistole";
        case Category::Uniform:
            return "Uniform";
        case Category::Vest:
            return "Weste";
        case Category::Headgear:
            return "Kopfbedeckung";
        case Category::Goggles:
            return "Brille";
        case Category::Backpack:
            return "Rucksack";
        case Category::NightVision:
            return "Nachtsicht";
        case Category::Binocular:
            return "Fernglas";
        case Category::Optic:
            return "Optik";
        case Category::Muzzle:
            return "Mündung";
        case Category::Pointer:
            return "Seitenschiene";
        case Category::Bipod:
            return "Zweibein";
        case Category::LinkedItem:
            return "Karte, Kompass, Funk";
        case Category::Magazine:
            return "Magazine";
        case Category::Throwable:
            return "Granaten, Sprengstoff";
        case Category::Item:
            return "Gegenstände";
        case Category::Face:
            return "Gesicht";
        case Category::Voice:
            return "Stimme";
        case Category::Count:
            break;
    }
    return "?";
}

const char* OriginLabel(Origin origin)
{
    switch (origin)
    {
        case Origin::CWA:
            return "CWA";
        case Origin::Arma1:
            return "Arma 1";
        case Origin::Arma2:
            return "Arma 2";
        case Origin::Arma3:
            return "Arma 3";
    }
    return "?";
}

bool IsWeaponCategory(Category category, Origin origin)
{
    switch (category)
    {
        case Category::Primary:
        case Category::Launcher:
        case Category::Handgun:
        case Category::Binocular:
            return true;
        case Category::NightVision: // Arma 3 links its goggles as an item; the older games carry them as a weapon
            return origin != Origin::Arma3;
        default:
            return false;
    }
}

std::vector<Item> CollectCwa(const ParamEntry& root)
{
    std::vector<Item> out;
    const ParamEntry* weapons = FindClass(root, "CfgWeapons");
    if (!weapons)
        return out;
    const auto patches = PatchIndex(root);
    const std::set<std::string> throwables = ThrowableMagazines(*weapons);
    for (int i = 0; i < weapons->GetEntryCount(); i++)
    {
        const ParamEntry& cls = weapons->GetEntry(i);
        if (!cls.IsClass())
            continue;
        const std::string name(static_cast<const char*>(cls.GetName()));
        const std::string source = SourceOf(patches, name);

        // the weapon role
        const int weaponType = static_cast<int>(Num(cls, "weaponType"));
        if (static_cast<int>(Num(cls, "scopeWeapon")) == 2 && weaponType != 0 && (weaponType & kHardMounted) == 0)
        {
            Category category = Category::Item;
            bool carried = true;
            if (weaponType & kSlotBinocular)
                category = IsNightVisionName(name) ? Category::NightVision : Category::Binocular;
            else if (weaponType & kSlotSecondary)
                category = Category::Launcher;
            else if (weaponType & kSlotPrimary)
                category = Category::Primary;
            else if (weaponType & kSlotHandGun)
                category = Category::Handgun;
            else
                carried = false;
            if (carried)
            {
                Item item;
                item.className = name;
                item.displayName = Text(cls, "displayName");
                item.picture = Text(cls, "picture");
                item.source = source;
                item.category = category;
                item.origin = Origin::CWA;
                item.magazines = WeaponMagazines(*weapons, cls);
                WeaponValues(cls, item);
                out.push_back(std::move(item));
            }
        }

        // the magazine role (the same class can be both)
        const int magazineType = static_cast<int>(Num(cls, "magazineType"));
        const int count = static_cast<int>(Num(cls, "count"));
        if (static_cast<int>(Num(cls, "scopeMagazine")) == 2 && count > 0 &&
            (magazineType & (kSlotItem | kSlotHandGunItem)) != 0)
        {
            Item item;
            item.className = name;
            item.displayName = Text(cls, "displayNameMagazine");
            if (item.displayName.empty())
                item.displayName = Text(cls, "displayName");
            item.picture = Text(cls, "picture");
            item.source = source;
            item.category = throwables.count(Lower(name)) ? Category::Throwable : Category::Magazine;
            item.origin = Origin::CWA;
            item.count = count;
            out.push_back(std::move(item));
        }
    }

    // identity: the faces and voices setFace / setSpeaker know (the new-player screen's lists)
    if (const ParamEntry* faces = FindClass(root, "CfgFaces"))
    {
        for (int i = 0; i < faces->GetEntryCount(); i++)
        {
            const ParamEntry& cls = faces->GetEntry(i);
            const std::string name(static_cast<const char*>(cls.GetName()));
            if (!cls.IsClass() || Find(cls, "disabled") || Lower(name) == "default")
                continue;
            const std::string shown = Text(cls, "name");
            if (shown.empty())
                continue;
            Item item;
            item.className = name;
            item.displayName = shown;
            item.source = SourceOf(patches, name);
            item.category = Category::Face;
            item.origin = Origin::CWA;
            out.push_back(std::move(item));
        }
    }
    if (const ParamEntry* voices = FindClass(root, "CfgVoice"))
    {
        for (const std::string& name : Strings(*voices, "voices"))
        {
            const ParamEntry* cls = FindClass(*voices, name.c_str());
            if (!cls)
                continue;
            Item item;
            item.className = name;
            item.displayName = Text(*cls, "name");
            if (item.displayName.empty())
                item.displayName = name;
            item.category = Category::Voice;
            item.origin = Origin::CWA;
            out.push_back(std::move(item));
        }
    }
    SortByName(out);
    return out;
}

std::vector<Item> CollectMounted(const ParamEntry& root, int generation)
{
    std::vector<Item> out;
    const Origin origin = OriginOf(generation);
    const auto patches = PatchIndex(root);

    if (const ParamEntry* weapons = FindClass(root, "CfgWeapons"))
    {
        for (int i = 0; i < weapons->GetEntryCount(); i++)
        {
            const ParamEntry& cls = weapons->GetEntry(i);
            if (!cls.IsClass() || Scope(cls) != 2)
                continue;
            const std::string name(static_cast<const char*>(cls.GetName()));
            const int type = static_cast<int>(Num(cls, "type"));
            const std::string simulation = Lower(Text(cls, "simulation"));
            const ParamEntry* info = FindClass(cls, "ItemInfo");
            Category category;
            bool weapon = false;
            switch (type)
            {
                case 1:
                case 5: // Arma 1's rifle with a launcher slot
                    category = Category::Primary;
                    weapon = true;
                    break;
                case 2:
                    category = Category::Handgun;
                    weapon = true;
                    break;
                case 4:
                    category = Category::Launcher;
                    weapon = true;
                    break;
                case 4096:
                    category = simulation == "nvgoggles" ? Category::NightVision : Category::Binocular;
                    weapon = true;
                    break;
                case 131072:
                {
                    const int itemType = info ? static_cast<int>(Num(*info, "type")) : 0;
                    switch (itemType)
                    {
                        case 801:
                            category = Category::Uniform;
                            break;
                        case 701:
                            category = Category::Vest;
                            break;
                        case 605:
                            category = Category::Headgear;
                            break;
                        case 616:
                            category = Category::NightVision;
                            break;
                        case 101:
                            category = Category::Muzzle;
                            break;
                        case 201:
                            category = Category::Optic;
                            break;
                        case 301:
                            category = Category::Pointer;
                            break;
                        case 302:
                            category = Category::Bipod;
                            break;
                        default:
                            if (simulation == "itemmap" || simulation == "itemcompass" || simulation == "itemwatch" ||
                                simulation == "itemradio" || simulation == "itemgps" ||
                                simulation == "itemminedetector" || itemType == 621) // UAV terminal: the GPS slot
                                category = Category::LinkedItem;
                            else
                                category = Category::Item;
                            break;
                    }
                    break;
                }
                default:
                    continue; // vehicle weapons (0, 65536), Throw / Put and the like
            }
            Item item;
            item.className = name;
            item.displayName = Text(cls, "displayName");
            item.picture = Text(cls, "picture");
            item.source = SourceOf(patches, name);
            item.category = category;
            item.origin = origin;
            if (const ParamEntry* slots = FindClass(cls, "WeaponSlotsInfo"))
                item.mass = Num(*slots, "mass");
            if (item.mass == 0 && info)
                item.mass = Num(*info, "mass");
            if (weapon)
            {
                item.magazines = WeaponMagazines(*weapons, cls);
                WeaponValues(cls, item);
            }
            item.armor = ArmorOf(info);
            if (info && (category == Category::Uniform || category == Category::Vest))
                if (const ParamEntry* vehicles = FindClass(root, "CfgVehicles"))
                    if (const std::string container = Text(*info, "containerClass"); !container.empty())
                        if (const ParamEntry* supply = FindClass(*vehicles, container.c_str()))
                            item.load = Num(*supply, "maximumLoad");
            out.push_back(std::move(item));
        }
    }

    if (const ParamEntry* magazines = FindClass(root, "CfgMagazines"))
    {
        const ParamEntry* weapons = FindClass(root, "CfgWeapons");
        const std::set<std::string> throwables = weapons ? ThrowableMagazines(*weapons) : std::set<std::string>();
        for (int i = 0; i < magazines->GetEntryCount(); i++)
        {
            const ParamEntry& cls = magazines->GetEntry(i);
            if (!cls.IsClass() || Scope(cls) != 2 || Num(cls, "count") <= 0)
                continue;
            const std::string name(static_cast<const char*>(cls.GetName()));
            Item item;
            item.className = name;
            item.displayName = Text(cls, "displayName");
            item.picture = Text(cls, "picture");
            item.source = SourceOf(patches, name);
            item.category = throwables.count(Lower(name)) ? Category::Throwable : Category::Magazine;
            item.origin = origin;
            item.mass = Num(cls, "mass");
            item.count = static_cast<int>(Num(cls, "count"));
            out.push_back(std::move(item));
        }
    }

    // Arma 3's goggles (Arma 2 has CfgGlasses too, but only as faces' glasses no script puts on)
    if (const ParamEntry* glasses = generation >= 3 ? FindClass(root, "CfgGlasses") : nullptr)
    {
        for (int i = 0; i < glasses->GetEntryCount(); i++)
        {
            const ParamEntry& cls = glasses->GetEntry(i);
            if (!cls.IsClass() || Scope(cls) != 2 || Text(cls, "model").empty())
                continue;
            const std::string name(static_cast<const char*>(cls.GetName()));
            Item item;
            item.className = name;
            item.displayName = Text(cls, "displayName");
            item.picture = Text(cls, "picture");
            item.source = SourceOf(patches, name);
            item.category = Category::Goggles;
            item.origin = origin;
            item.mass = Num(cls, "mass");
            out.push_back(std::move(item));
        }
    }

    // backpacks (Arma 2 OA and Arma 3)
    if (const ParamEntry* vehicles = generation >= 2 ? FindClass(root, "CfgVehicles") : nullptr)
    {
        for (int i = 0; i < vehicles->GetEntryCount(); i++)
        {
            const ParamEntry& cls = vehicles->GetEntry(i);
            if (!cls.IsClass() || Num(cls, "isBackpack") != 1 || Scope(cls) != 2)
                continue;
            const std::string name(static_cast<const char*>(cls.GetName()));
            Item item;
            item.className = name;
            item.displayName = Text(cls, "displayName");
            item.picture = Text(cls, "picture");
            item.source = SourceOf(patches, name);
            item.category = Category::Backpack;
            item.origin = origin;
            item.mass = Num(cls, "mass");
            item.load = Num(cls, "maximumLoad");
            out.push_back(std::move(item));
        }
    }

    SortByName(out);
    return out;
}

std::vector<Item> Collect(const ParamEntry* cwa, const ParamEntry* mounted, int generation)
{
    std::vector<Item> out = cwa ? CollectCwa(*cwa) : std::vector<Item>();
    if (mounted && generation >= 1)
    {
        std::vector<Item> more = CollectMounted(*mounted, generation);
        out.insert(out.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    }
    std::stable_sort(out.begin(), out.end(), [](const Item& a, const Item& b) { return a.category < b.category; });
    return out;
}

bool AttachmentFits(const ParamEntry& weapon, const std::string& attachment)
{
    const ParamEntry* slots = FindClass(weapon, "WeaponSlotsInfo");
    if (!slots)
        return false;
    const std::string want = Lower(attachment);
    for (const char* slotName : {"CowsSlot", "MuzzleSlot", "PointerSlot", "UnderBarrelSlot"})
    {
        const ParamEntry* slot = FindClass(*slots, slotName);
        const ParamEntry* items = slot ? Find(*slot, "compatibleItems") : nullptr;
        if (!items)
            continue;
        if (items->IsArray())
        {
            for (int i = 0; i < items->GetSize(); i++)
            {
                const RStringB value = (*items)[i];
                if (Lower(static_cast<const char*>(value)) == want)
                    return true;
            }
        }
        else if (items->IsClass())
        {
            const ParamEntry* entry = items->FindEntry(attachment.c_str());
            if (entry && !entry->IsClass() && !entry->IsArray() && static_cast<float>(*entry) > 0)
                return true;
        }
    }
    return false;
}
} // namespace Poseidon::OPArsenal
