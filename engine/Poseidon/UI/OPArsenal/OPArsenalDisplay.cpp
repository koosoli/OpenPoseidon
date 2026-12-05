// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/UI/OPArsenal/OPArsenalDisplay.hpp>
#include <Poseidon/UI/OPArsenal/OPArsenalCatalog.hpp>

#include <Poseidon/AI/EntityAI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/resincl.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Draw/Font.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>
#include <Poseidon/UI/Controls/UIControlsWidgets.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>
#include <Poseidon/UI/OptionsUICommon.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/World.hpp>

#include <SDL3/SDL_clipboard.h>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_stdinc.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using namespace Poseidon;
using namespace Poseidon::OPArsenal;

namespace
{

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool SameClass(const char* a, const std::string& b)
{
    return a && Lower(a) == Lower(b);
}

// A class name inside a script string ("..." doubles its quotes).
std::string Quoted(const std::string& s)
{
    std::string out = "\"";
    for (char c : s)
    {
        out += c;
        if (c == '"')
            out += '"';
    }
    return out + "\"";
}

std::string Num(float v)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.3f", v);
    return buffer;
}

// ---------------------------------------------------------------------------------------------
// The catalogue of what is loaded now, built once per session and generation (the configs do not
// change while a game runs; --arma1/2/3 is decided at start).
const std::vector<Item>& Catalog()
{
    static std::vector<Item> items;
    static int builtFor = -1;
    const int generation = Arma1Compat::Active() ? Arma1Compat::Generation() : 0;
    if (builtFor != generation)
    {
        builtFor = generation;
        items = Collect(&Pars, generation > 0 ? Arma1Compat::ConfigRoot() : nullptr, generation);
        // the classes the Arma import generates into CWA's CfgWeapons ("A1x_M4AIM") are the mounted
        // game's items, listed already under their own names
        if (generation > 0)
            items.erase(std::remove_if(items.begin(), items.end(),
                                       [](const Item& item)
                                       {
                                           return item.origin == Origin::CWA &&
                                                  !SameClass(
                                                      Arma1Compat::ScriptClassName(RString(item.className.c_str())),
                                                      item.className);
                                       }),
                        items.end());
        int counts[kCategoryCount] = {};
        for (const Item& item : items)
            counts[static_cast<int>(item.category)]++;
        std::string line;
        for (int c = 0; c < kCategoryCount; c++)
            if (counts[c] > 0)
                line += std::string(line.empty() ? "" : ", ") + CategoryLabel(static_cast<Category>(c)) + " " +
                        std::to_string(counts[c]);
        LOG_INFO(UI, "OP arsenal: catalogue of {} items ({}): {}", items.size(),
                 generation > 0 ? Arma1Compat::Label() : "CWA", line);
    }
    return items;
}

// A config's text as shown: "$STR_..." from the stringtables (the mounted game's first for its items).
std::string Shown(const std::string& text, Origin origin)
{
    if (text.size() > 1 && text[0] == '$')
    {
        const RString out =
            origin == Origin::CWA ? LocalizeString(text.c_str() + 1) : LocalizeArma1String(text.c_str() + 1);
        if (out.GetLength() > 0)
            return static_cast<const char*>(out);
    }
    return text;
}

std::string NameOf(const Item& item)
{
    const std::string name = Shown(item.displayName, item.origin);
    return name.empty() ? item.className : name;
}

// Our own category icon (assets\inventory, drawn for Open Poseidon) for an item whose config
// picture cannot be found.
const char* OwnIcon(Category category)
{
    switch (category)
    {
        case Category::Primary:
            return "rifle";
        case Category::Launcher:
            return "launcher";
        case Category::Handgun:
            return "pistol";
        case Category::Binocular:
            return "binoculars";
        case Category::NightVision:
            return "nvg";
        case Category::Magazine:
            return "magazine";
        case Category::Throwable:
            return "grenade";
        default:
            return nullptr;
    }
}

// The file an item's picture names, found as the game finds it: CWA's "\path\x.paa", or a bare name
// under dtaExt's equip\w\w_<name>.paa (weapons) / equip\m\m_<name>.paa (magazines), as the
// inventory does; a mounted game's path in its own archives. Empty when there is no such file.
std::string PicturePath(const Item& item)
{
    const auto exists = [](const std::string& path) { return !path.empty() && QIFStreamB::FileExist(path.c_str()); };
    std::string picture = item.picture.empty() ? item.className : item.picture;
    if (picture[0] == '#')
        return std::string();
    if (item.origin == Origin::CWA)
    {
        if (picture[0] == '\\')
        {
            const std::string path = static_cast<const char*>(GetPictureName(RString(picture.c_str())));
            return exists(path) ? path : std::string();
        }
        const bool magazine = item.category == Category::Magazine || item.category == Category::Throwable;
        for (const std::string& path :
             {std::string(magazine ? "equip\\m\\m_" : "equip\\w\\w_") + picture + ".paa",
              std::string(static_cast<const char*>(GetPictureName(RString(picture.c_str()))))})
            if (exists(path))
                return path;
        return std::string();
    }
    // the mounted game's archives: lower case, no leading backslash, .paa when it names none
    std::string path = Lower(picture);
    std::replace(path.begin(), path.end(), '/', '\\');
    if (!path.empty() && path[0] == '\\')
        path.erase(0, 1);
    if (path.find('.') == std::string::npos)
        path += ".paa";
    return exists(path) ? path : std::string();
}

Ref<Texture> PictureOf(const Item& item)
{
    // faces and voices have no config picture: the tab's own icon
    if (item.category == Category::Face || item.category == Category::Voice)
        return GlobLoadTexture(RString(AssetPath(std::string("assets\\arsenal\\icons\\") +
                                                 (item.category == Category::Face ? "face" : "voice") + ".paa")
                                           .c_str()));
    std::string path = PicturePath(item);
    if (path.empty())
    {
        static int reported = 0;
        if (reported++ < 60)
            LOG_INFO(UI, "OP arsenal: no picture for {} ({}, picture '{}'), own icon instead", item.className,
                     CategoryLabel(item.category), item.picture);
        if (const char* own = OwnIcon(item.category))
            path = std::string("assets\\inventory\\") + own + ".paa";
    }
    return path.empty() ? nullptr : GlobLoadTexture(RString(path.c_str()));
}

const ParamEntry* MountedClass(const char* root, const std::string& name)
{
    return Arma1Compat::FindConfigClass(root, name.c_str());
}

// Arma 1 and 2 carry the map, compass, watch, radio and GPS (and Arma 2's other items) as weapons:
// addWeapon / hasWeapon / removeWeapon, not Arma 3's linkItem / addItem.
bool CarriedAsWeapon(Category category, Origin origin)
{
    return origin != Origin::Arma3 && (category == Category::LinkedItem || category == Category::Item);
}

// ---------------------------------------------------------------------------------------------
// Dressing a unit: the mission's own script commands, with the unit as _this.
class Outfitter
{
  public:
    explicit Outfitter(Person* unit) : _unit(unit) {}

    Person* Unit() const { return _unit; }

    GameValue Run(const std::string& code) const
    {
        GameState* state = GWorld ? GWorld->GetGameState() : nullptr;
        if (!state || !_unit)
            return GameValue();
        GameVarSpace local(state->GetContext());
        state->BeginContext(&local);
        state->VarSetLocal("_this", GameValueExt(static_cast<Object*>(_unit.GetLink())), false, true);
        GameValue value = state->EvaluateMultiple(code.c_str());
        state->EndContext();
        return value;
    }

    bool RunBool(const std::string& code) const
    {
        const GameValue value = Run(code);
        return value.GetType() == GameBool && static_cast<bool>(value);
    }

    std::string RunText(const std::string& code) const
    {
        const GameValue value = Run(code);
        if (value.GetType() != GameString)
            return std::string();
        const RString text = value;
        return static_cast<const char*>(text);
    }

    // The weapons he carries in the slot of a weapon category, by their script names.
    std::vector<std::string> SlotWeapons(Category category) const
    {
        std::vector<std::string> out;
        if (!_unit)
            return out;
        for (int i = 0; i < _unit->NWeaponSystems(); i++)
        {
            const WeaponType* w = _unit->GetWeaponSystem(i);
            if (!w)
                continue;
            const int t = w->_weaponType;
            const std::string name = Lower(static_cast<const char*>(w->GetName()));
            const bool nightVision =
                name.find("nvg") != std::string::npos || name.find("nightvision") != std::string::npos;
            bool match = false;
            switch (category)
            {
                case Category::Primary:
                    match = (t & MaskSlotPrimary) && !(t & MaskSlotSecondary);
                    break;
                case Category::Launcher:
                    match = (t & MaskSlotSecondary) != 0;
                    break;
                case Category::Handgun:
                    match = (t & MaskSlotHandGun) != 0;
                    break;
                case Category::Binocular:
                    match = (t & MaskSlotBinocular) && !nightVision;
                    break;
                case Category::NightVision:
                    match = (t & MaskSlotBinocular) && nightVision;
                    break;
                default:
                    break;
            }
            if (match)
                out.emplace_back(static_cast<const char*>(Arma1Compat::ScriptClassName(RString(w->GetName()))));
        }
        return out;
    }

    // Takes off what he holds in a weapon slot, with its magazines (a fresh weapon brings its own).
    void ClearWeaponSlot(Category category) const
    {
        for (const std::string& weapon : SlotWeapons(category))
        {
            std::string code;
            for (const Item& item : Catalog())
                if (IsWeaponCategory(item.category, item.origin) && SameClass(item.className.c_str(), weapon))
                {
                    for (const std::string& mag : item.magazines)
                        code += "_this removeMagazines " + Quoted(mag) + "; ";
                    break;
                }
            code += "_this removeWeapon " + Quoted(weapon);
            Run(code);
        }
    }

    // What the weapon keys do (Man::SimulateActions, UAHandgun): selectWeapon only chooses the
    // weapon; standing, he draws a pistol (HandGunOn, the rifle goes on his back) and takes the
    // rifle back from a pistol (WeaponOn).
    void TakeInHand(Category category) const
    {
        Man* man = _unit ? dyn_cast<Man>(_unit.GetLink()) : nullptr;
        if (!man || man->StanceUpDegree() != ManPosStand)
            return;
        if (category == Category::Handgun && man->IsHandGunSelected() && !man->IsHandGunInMove())
            man->PlayAction(ManActHandGunOn);
        else if ((category == Category::Primary || category == Category::Launcher) && man->IsHandGunInMove())
            man->PlayAction(ManActWeaponOn);
    }

    void Equip(const Item& item) const
    {
        const std::string c = Quoted(item.className);
        if (IsWeaponCategory(item.category, item.origin))
        {
            ClearWeaponSlot(item.category);
            std::string code;
            // a loaded weapon: the magazine goes in first, addWeapon loads it
            if (!item.magazines.empty())
                code += "_this addMagazine " + Quoted(item.magazines.front()) + "; ";
            code += "_this addWeapon " + c;
            if (item.category == Category::Primary || item.category == Category::Launcher ||
                item.category == Category::Handgun)
                code += "; _this selectWeapon " + c;
            Run(code);
            TakeInHand(item.category);
            return;
        }
        if (CarriedAsWeapon(item.category, item.origin))
        {
            Run("_this addWeapon " + c);
            return;
        }
        if (item.category == Category::Face || item.category == Category::Voice)
        {
            SetIdentity(item.category, item.className);
            return;
        }
        switch (item.category)
        {
            case Category::Uniform:
                Run("_this forceAddUniform " + c);
                break;
            case Category::Vest:
                Run("_this addVest " + c);
                break;
            case Category::Headgear:
                Run("_this addHeadgear " + c);
                break;
            case Category::Goggles:
                Run("_this addGoggles " + c);
                break;
            case Category::Backpack:
                // one statement each: a command the mounted game lacks fails only its own line
                Run("removeBackpack _this");
                Run("_this addBackpack " + c);
                break;
            case Category::NightVision: // Arma 3: a linked item
            case Category::LinkedItem:
                Run("_this linkItem " + c);
                break;
            case Category::Optic:
            case Category::Muzzle:
            case Category::Pointer:
            case Category::Bipod:
                Run("_this addPrimaryWeaponItem " + c);
                break;
            case Category::Magazine:
            case Category::Throwable:
                Run("_this addMagazine " + c);
                break;
            case Category::Item:
                Run("_this addItem " + c);
                break;
            default:
                break;
        }
    }

    // Takes off what the category holds; `item` names the one for lists (magazines, items).
    void Remove(Category category, Origin origin, const Item* item) const
    {
        if (IsWeaponCategory(category, origin))
        {
            ClearWeaponSlot(category);
            return;
        }
        const std::string c = item ? Quoted(item->className) : std::string("\"\"");
        if (CarriedAsWeapon(category, origin))
        {
            Run("_this removeWeapon " + c);
            return;
        }
        switch (category)
        {
            case Category::Uniform:
                Run("removeUniform _this");
                break;
            case Category::Vest:
                Run("removeVest _this");
                break;
            case Category::Headgear:
                Run("removeHeadgear _this");
                break;
            case Category::Goggles:
                Run("removeGoggles _this");
                break;
            case Category::Backpack:
                Run("removeBackpack _this");
                break;
            case Category::NightVision:
                Run("_this unlinkItem (hmd _this)");
                break;
            case Category::LinkedItem:
                Run("_this unlinkItem " + c);
                break;
            case Category::Optic:
            case Category::Muzzle:
            case Category::Pointer:
            case Category::Bipod:
                Run("_this removePrimaryWeaponItem " + c);
                break;
            case Category::Magazine:
            case Category::Throwable:
                Run("_this removeMagazines " + c);
                break;
            case Category::Item:
                Run("_this removeItem " + c);
                break;
            default:
                break;
        }
    }

    // Whether he has it now, read back through the script getters.
    bool Has(const Item& item) const
    {
        const std::string c = Quoted(item.className);
        if (IsWeaponCategory(item.category, item.origin) || CarriedAsWeapon(item.category, item.origin))
            return RunBool("_this hasWeapon " + c);
        if (item.category == Category::Face || item.category == Category::Voice)
            return SameClass(Identity(item.category).c_str(), item.className);
        const auto in = [&](const char* list) { return RunBool("({_x == " + c + "} count (" + list + " _this)) > 0"); };
        switch (item.category)
        {
            case Category::Uniform:
                return RunBool("(uniform _this) == " + c);
            case Category::Vest:
                return RunBool("(vest _this) == " + c);
            case Category::Headgear:
                return RunBool("(headgear _this) == " + c);
            case Category::Goggles:
                return RunBool("(goggles _this) == " + c);
            case Category::Backpack:
                return item.origin == Origin::Arma3 ? RunBool("(backpack _this) == " + c)
                                                    : RunBool("(typeOf (unitBackpack _this)) == " + c);
            case Category::NightVision:
                return RunBool("(hmd _this) == " + c);
            case Category::Optic:
            case Category::Muzzle:
            case Category::Pointer:
            case Category::Bipod:
                return in("primaryWeaponItems");
            case Category::LinkedItem:
                return in("assignedItems");
            case Category::Magazine:
            case Category::Throwable:
                return in("magazines");
            case Category::Item:
                return in("items");
            default:
                return false;
        }
    }

    // Whether what was put on has a model to draw: 1 yes, 0 no, -1 nothing to check (magazines,
    // map and compass, the inventory items).
    int ModelShown(const Item& item) const
    {
        if (!_unit)
            return -1;
        Man* man = dyn_cast<Man>(_unit.GetLink());
        if (IsWeaponCategory(item.category, item.origin))
        {
            for (int i = 0; i < _unit->NWeaponSystems(); i++)
                if (const WeaponType* w = _unit->GetWeaponSystem(i);
                    w && SameClass(Arma1Compat::ScriptClassName(RString(w->GetName())), item.className))
                    return w->_model.NotNull() ? 1 : 0;
            return 0;
        }
        if (!man || item.origin != Origin::Arma3)
            return -1;
        switch (item.category)
        {
            case Category::Uniform:
                return man->A3UniformModelLoaded() ? 1 : 0;
            case Category::Vest:
                return man->A3GearModelLoaded(ManType::A3GearVest) ? 1 : 0;
            case Category::Headgear:
                return man->A3GearModelLoaded(ManType::A3GearHeadgear) ? 1 : 0;
            case Category::Goggles:
                return man->A3GearModelLoaded(ManType::A3GearGoggles) ? 1 : 0;
            case Category::Backpack:
                return man->A3GearModelLoaded(ManType::A3GearBackpack) ? 1 : 0;
            case Category::NightVision:
                return man->A3GearModelLoaded(ManType::A3GearNVG) ? 1 : 0;
            case Category::Optic:
            case Category::Muzzle:
            case Category::Pointer:
            case Category::Bipod:
                for (int i = 0; i < _unit->NWeaponSystems(); i++)
                {
                    const WeaponType* w = _unit->GetWeaponSystem(i);
                    if (!w || !(w->_weaponType & MaskSlotPrimary) || (w->_weaponType & MaskSlotSecondary))
                        continue;
                    for (const WeaponType::A3Attachment& a : man->A3AttachmentsOf(w))
                        if (SameClass(a.item, item.className))
                            return a.shape.NotNull() ? 1 : 0;
                }
                return 0;
            default:
                return -1;
        }
    }

    // What he wears in a category, for marking it in the lists (one class; "" for none or a list).
    std::string Current(Category category, Origin origin) const
    {
        if (IsWeaponCategory(category, origin))
        {
            const std::vector<std::string> weapons = SlotWeapons(category);
            return weapons.empty() ? std::string() : weapons.front();
        }
        if (category == Category::Face || category == Category::Voice)
            return Identity(category);
        if (origin != Origin::Arma3)
            return category == Category::Backpack ? RunText("typeOf (unitBackpack _this)") : std::string();
        switch (category)
        {
            case Category::Uniform:
                return RunText("uniform _this");
            case Category::Vest:
                return RunText("vest _this");
            case Category::Headgear:
                return RunText("headgear _this");
            case Category::Goggles:
                return RunText("goggles _this");
            case Category::Backpack:
                return RunText("backpack _this");
            case Category::NightVision:
                return RunText("hmd _this");
            default:
                return std::string();
        }
    }

    // How many of a cargo item he carries (magazines, items), or whether an attachment or a linked
    // item is on (0 / 1); for the counts and marks in the right-hand list.
    int Count(const Item& item) const
    {
        const std::string c = Quoted(item.className);
        if (CarriedAsWeapon(item.category, item.origin))
            return RunBool("_this hasWeapon " + c) ? 1 : 0;
        const char* list = nullptr;
        switch (item.category)
        {
            case Category::Magazine:
            case Category::Throwable:
                list = "magazines";
                break;
            case Category::Item:
                list = "items";
                break;
            case Category::LinkedItem:
                list = "assignedItems";
                break;
            case Category::Optic:
            case Category::Muzzle:
            case Category::Pointer:
            case Category::Bipod:
                list = "primaryWeaponItems";
                break;
            default:
                return 0;
        }
        const GameValue value = Run("{_x == " + c + "} count (" + list + " _this)");
        return value.GetType() == GameScalar ? static_cast<int>(static_cast<float>(value)) : 0;
    }

    // One magazine or item less (Arma 3's "-" in a cargo list).
    void RemoveOne(const Item& item) const
    {
        const std::string c = Quoted(item.className);
        if (CarriedAsWeapon(item.category, item.origin))
            Run("_this removeWeapon " + c);
        else if (item.category == Category::Magazine || item.category == Category::Throwable)
            Run("_this removeMagazine " + c);
        else if (item.category == Category::Item)
            Run("_this removeItem " + c);
    }

    // His face or voice as the engine keeps it (AIUnitInfo; "face" and "speaker" are stubs for
    // scripts). Empty when he has none set.
    std::string Identity(Category category) const
    {
        if (!_unit)
            return std::string();
        const AIUnitInfo& info = _unit->GetInfo();
        const RString& value = category == Category::Face ? info._face : info._speaker;
        return std::string(static_cast<const char*>(value));
    }

    // setFace / setSpeaker as a mission would; the face is also recorded where setIdentity puts it,
    // so it is read back and kept when the unit is saved.
    void SetIdentity(Category category, const std::string& name) const
    {
        if (!_unit || name.empty())
            return;
        if (category == Category::Face)
        {
            Run("_this setFace " + Quoted(name));
            _unit->GetInfo()._face = RString(name.c_str());
        }
        else
            Run("_this setSpeaker " + Quoted(name));
    }

    std::string LoadoutText() const
    {
        const GameValue value = Run("getUnitLoadout _this");
        return value.GetType() == GameArray ? std::string(static_cast<const char*>(value.GetText())) : std::string();
    }

    bool ApplyLoadout(const std::string& text) const
    {
        GameState* state = GWorld ? GWorld->GetGameState() : nullptr;
        if (!state || !_unit || text.empty())
            return false;
        const GameValue loadout = state->Evaluate(text.c_str());
        if (loadout.GetType() != GameArray)
            return false;
        GameVarSpace local(state->GetContext());
        state->BeginContext(&local);
        GameArrayType args;
        args.Add(GameValueExt(static_cast<Object*>(_unit.GetLink())));
        args.Add(loadout);
        state->VarSetLocal("_this", GameValue(args), false, true);
        state->EvaluateMultiple("(_this select 0) setUnitLoadout (_this select 1)");
        state->EndContext();
        return true;
    }

  private:
    LLink<Person> _unit;
};

// ---------------------------------------------------------------------------------------------
// Saved loadouts: one per line, "name<TAB>getUnitLoadout array".
std::string LoadoutFile()
{
    return std::string(static_cast<const char*>(GetUserDirectory())) + "Config/op-arsenal-loadouts.txt";
}

std::vector<std::pair<std::string, std::string>> ReadLoadouts()
{
    std::vector<std::pair<std::string, std::string>> out;
    std::ifstream in(LoadoutFile());
    for (std::string line; std::getline(in, line);)
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const size_t tab = line.find('\t');
        if (tab != std::string::npos && tab > 0 && tab + 1 < line.size())
            out.emplace_back(line.substr(0, tab), line.substr(tab + 1));
    }
    return out;
}

void WriteLoadouts(const std::vector<std::pair<std::string, std::string>>& loadouts)
{
    const std::string file = LoadoutFile();
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(file).parent_path(), ec);
    std::ofstream out(file, std::ios::trunc);
    for (const auto& [name, text] : loadouts)
        out << name << '\t' << text << '\n';
}

// ---------------------------------------------------------------------------------------------
// The screen, laid out as Arma 3's Virtual Arsenal (RscDisplayArsenal) is: a column of icon tabs
// at each edge, the list of the open tab beside it, the item's values and name at the bottom
// centre, a bar of buttons along the bottom, a message line at the top, the unit free in the
// middle. Our own icons (assets\arsenal\icons, scripts/default-content/make_arsenal_icons.py) and
// Open Poseidon's blue where Arma 3 uses its orange; nothing of Arma 3's interface data is used.

// Open Poseidon blue (the logo's), a lighter one for hover, the panels' black.
const PackedColor kBlue(30, 144, 255, 255);
const PackedColor kBlueLight(110, 185, 255, 255);
const PackedColor kPanel(0, 0, 0, 150);
const PackedColor kWhite(255, 255, 255, 255);
const PackedColor kGrey(150, 156, 166, 255);

PackedColor Alpha(PackedColor c, float a)
{
    return PackedColor(c.R8(), c.G8(), c.B8(), static_cast<int>(c.A8() * std::clamp(a, 0.0f, 1.0f)));
}

void Fill(float x, float y, float w, float h, PackedColor color)
{
    Texture* white = GLOB_SCENE->Preloaded(TextureWhite);
    Draw2DPars pars;
    pars.mip = GLOB_ENGINE->TextBank()->UseMipmap(white, 0, 0);
    pars.SetColor(color);
    pars.spec = NoZBuf | IsAlpha;
    pars.SetU(0, 1);
    pars.SetV(0, 1);
    const float sw = GLOB_ENGINE->Width2D(), sh = GLOB_ENGINE->Height2D();
    GLOB_ENGINE->Draw2D(pars, Rect2DPixel(x * sw, y * sh, w * sw, h * sh));
}

void Picture(Texture* tex, float x, float y, float w, float h, PackedColor tint)
{
    if (!tex)
        return;
    Draw2DPars pars;
    pars.mip = GLOB_ENGINE->TextBank()->UseMipmap(tex, 0, 0);
    pars.SetColor(tint);
    pars.spec = NoZBuf | IsAlpha;
    pars.SetU(0, 1);
    pars.SetV(0, 1);
    const float sw = GLOB_ENGINE->Width2D(), sh = GLOB_ENGINE->Height2D();
    GLOB_ENGINE->Draw2D(pars, Rect2DPixel(x * sw, y * sh, w * sw, h * sh));
}

Font* UiFont()
{
    static Ref<Font> font = GLOB_ENGINE->LoadFont(GetFontID("tahomaB24"));
    return font;
}

void Text(const std::string& text, float x, float y, float size, PackedColor color, int align = 0)
{
    if (text.empty())
        return;
    float tx = x;
    if (align != 0)
    {
        const float w = GLOB_ENGINE->GetTextWidth(size, UiFont(), text.c_str());
        tx = align > 0 ? x - w : x - w * 0.5f;
    }
    GLOB_ENGINE->DrawText(Point2DFloat(tx, y), size, UiFont(), color, text.c_str());
}

const char* IconName(Category c)
{
    static const char* const names[kCategoryCount] = {"primary",  "launcher",  "handgun",  "uniform",     "vest",
                                                      "headgear", "goggles",   "backpack", "nightvision", "binocular",
                                                      "optic",    "muzzle",    "pointer",  "bipod",       "linkeditem",
                                                      "magazine", "throwable", "item",     "face",        "voice"};
    return names[static_cast<int>(c)];
}

// The tabs at each edge, Arma 3's order: what a man wears and holds on the left, what goes on the
// weapon and into the containers on the right.
const Category kLeftTabs[] = {Category::Primary,     Category::Launcher,  Category::Handgun,    Category::Uniform,
                              Category::Vest,        Category::Backpack,  Category::Headgear,   Category::Goggles,
                              Category::NightVision, Category::Binocular, Category::LinkedItem, Category::Face,
                              Category::Voice};
const Category kRightTabs[] = {Category::Optic,    Category::Pointer,   Category::Muzzle, Category::Bipod,
                               Category::Magazine, Category::Throwable, Category::Item};

bool IsCargo(Category c)
{
    return c == Category::Magazine || c == Category::Throwable || c == Category::Item;
}

// Layout (screen fractions; the tab squares are as tall as they are wide on any aspect).
constexpr float kTabW = 0.032f, kTabGap = 0.006f, kTabTop = 0.07f, kEdge = 0.006f;
constexpr float kListW = 0.27f, kListTop = 0.07f, kListH = 0.72f, kHeaderH = 0.034f;
constexpr float kLeftListX = kEdge + kTabW + 0.006f;
constexpr float kRightListX = 1.0f - kEdge - kTabW - 0.006f - kListW;
constexpr float kMidX = 0.33f, kMidW = 0.34f, kStatsY = 0.715f, kStatsH = 0.12f, kInfoY = 0.84f, kInfoH = 0.08f;
constexpr float kBarY = 0.952f, kBarH = 0.044f;

// idcs
constexpr int kLeftList = 62401, kRightList = 62402, kLoadouts = 62403, kName = 62404, kMinus = 62405, kPlus = 62406,
              kClose = 62410, kHide = 62411, kRandom = 62412, kSave = 62413, kLoad = 62414, kExport = 62415,
              kImport = 62416, kCamReset = 62417, kTplSave = 62420, kTplLoad = 62421, kTplDelete = 62422,
              kTplClose = 62423;
// the controls only the templates panel shows / the panels behind the lists
constexpr int kTplPanel = 62430, kLeftPanel = 62431, kRightPanel = 62432, kStatsPanel = 62433, kInfoPanel = 62434,
              kBarPanel = 62435, kMsgPanel = 62436;

class ArsenalButton : public CButton
{
  public:
    ArsenalButton(ControlsContainer* parent, int id, const ParamEntry& cls) : CButton(parent, id, cls)
    {
        _color1 = GetPackedColor(cls >> "colorBackground");
        _color2 = GetPackedColor(cls >> "colorActive");
        _color3 = _color1;
        _color4 = _color2;
        _color5 = _color1;
    }
};

class ArsenalDisplay;
ArsenalDisplay* GOpen = nullptr;

class ArsenalDisplay : public Display
{
  public:
    ArsenalDisplay(ControlsContainer* parent, Person* unit, bool topLevel)
        : Display(parent), _outfit(unit), _topLevel(topLevel)
    {
        _idd = kIdd;
        GOpen = this;
        if (_topLevel)
            InputSubsystem::Instance().ChangeGameFocus(+1);
        for (int c = 0; c < kCategoryCount; c++)
            _icons[c] = GlobLoadTexture(
                RString(AssetPath(std::string("assets\\arsenal\\icons\\") + IconName(static_cast<Category>(c)) + ".paa")
                            .c_str()));
        for (const Item& item : Catalog())
            _counts[static_cast<int>(item.category)]++;
        Build();
        ShowTemplates(false);
        CloseRight();
        OpenTab(Category::Primary);
        CameraOpen();
        Message("Arsenal: links und rechts Reiter wählen, Klick legt an. Rechte Maustaste dreht, Mausrad zoomt.");
        LOG_INFO(UI, "OP arsenal: opened on {}", unit ? static_cast<const char*>(unit->GetDebugName()) : "?");
    }

    ~ArsenalDisplay() override
    {
        Close();
        if (_topLevel)
            InputSubsystem::Instance().ChangeGameFocus(-1);
        if (GOpen == this)
            GOpen = nullptr;
    }

    void DestroyHUD(int exit) override
    {
        Close();
        if (_topLevel)
            GWorld->DestroyUserDialog();
    }

    Control* OnCreateCtrl(int type, int idc, const ParamEntry& cls) override
    {
        if (type == CT_BUTTON)
            return new ArsenalButton(this, idc, cls);
        return Display::OnCreateCtrl(type, idc, cls);
    }

    void OnButtonClicked(int idc) override
    {
        switch (idc)
        {
            case kClose:
            case IDC_CANCEL:
                Exit(IDC_CANCEL);
                return;
            case kHide:
                SetHidden(true);
                return;
            case kRandom:
                Randomize();
                return;
            case kSave:
                ShowTemplates(true, true);
                return;
            case kLoad:
                ShowTemplates(true, false);
                return;
            case kExport:
                ExportLoadout();
                return;
            case kImport:
                ImportLoadout();
                return;
            case kCamReset:
                CameraReset();
                return;
            case kMinus:
                CargoStep(-1);
                return;
            case kPlus:
                CargoStep(+1);
                return;
            case kTplSave:
                SaveLoadout();
                return;
            case kTplLoad:
                LoadLoadout();
                return;
            case kTplDelete:
                DeleteLoadout();
                return;
            case kTplClose:
                ShowTemplates(false);
                return;
            default:
                Display::OnButtonClicked(idc);
                return;
        }
    }

    void OnLBSelChanged(int idc, int curSel) override
    {
        if (_filling)
            return;
        if (idc == kLeftList)
            Choose(_left, curSel);
        else if (idc == kRightList)
            Choose(_right, curSel);
        else
            Display::OnLBSelChanged(idc, curSel);
    }

    void OnLBDblClick(int idc, int curSel) override
    {
        if (idc == kRightList && IsCargo(_right.category))
            CargoStep(+1);
        else if (idc == kLoadouts)
            LoadLoadout();
        else
            Display::OnLBDblClick(idc, curSel);
    }

    void OnSimulate(EntityAI* vehicle) override
    {
        auto& input = InputSubsystem::Instance();
        if (!_outfit.Unit() || _outfit.Unit()->IsDammageDestroyed())
        {
            Exit(IDC_CANCEL);
            return;
        }
        if (_topLevel && input.ConsumeKeyPress(SDL_SCANCODE_ESCAPE))
        {
            if (_hidden)
                SetHidden(false);
            else if (_templates)
                ShowTemplates(false);
            else
            {
                Exit(IDC_CANCEL);
                return;
            }
        }
        // Arma 3: Backspace hides the interface and shows it again (not while a name is typed)
        if (!_templates && input.ConsumeKeyPress(SDL_SCANCODE_BACKSPACE))
            SetHidden(!_hidden);
        input.SetSuppressRightButtonActions(true);
        const float mx = 0.5f + input.GetCursorX() * 0.5f;
        const float my = 0.5f + input.GetCursorY() * 0.5f;
        const bool lDown = input.IsMouseLeftDown();
        if (lDown && !_lastLDown && !_hidden && !_templates)
            ClickTabs(mx, my);
        _lastLDown = lDown;
        OrbitCamera(input, mx, my);
        if (_selfTestPending && Glob.uiTime - _opened > 1.5f)
        {
            _selfTestPending = false;
            RunSelfTest();
        }
        Display::OnSimulate(vehicle);
    }

    void OnDraw(EntityAI* vehicle, float alpha) override
    {
        Display::OnDraw(vehicle, alpha);
        if (_hidden)
        {
            Text("Rücktaste: Oberfläche einblenden", 0.5f, 0.965f, 0.022f, Alpha(kWhite, 0.7f * alpha), -1);
            return;
        }
        DrawTabs(kLeftTabs, std::size(kLeftTabs), kEdge, _left.category, true, alpha);
        DrawTabs(kRightTabs, std::size(kRightTabs), 1.0f - kEdge - kTabW,
                 _rightOpen ? _right.category : Category::Count, false, alpha);
        DrawHeader(_left, kLeftListX, alpha);
        if (_rightOpen)
            DrawHeader(_right, kRightListX, alpha);
        DrawStats(alpha);
        DrawInfo(alpha);
        if (!_message.empty())
            Text(_message, 0.5f, 0.017f, 0.021f, Alpha(kWhite, alpha), -1);
        if (_templates)
            Text("Gespeicherte Ausrüstung", kMidX + 0.01f, 0.205f, 0.026f, Alpha(kWhite, alpha));
    }

    void RequestSelfTest() { _selfTestPending = true; }
    std::vector<std::array<int, 4>> RunSelfTest();

  private:
    struct Side
    {
        Category category = Category::Count;
        int listIdc = 0;
        std::vector<int> rows; // catalogue indices in the list
    };

    // --- building -------------------------------------------------------------------------------
    void AddControl(const char* base, const char* name, int id, const char* text, float x, float y, float w, float h,
                    PackedColor background, float size = 0.026f)
    {
        const ParamEntry* inherited = Res.FindEntry(base);
        if (!inherited || !inherited->IsClass())
            return;
        ParamClass* cls = _resources.AddClass(name);
        cls->Add("idc", id);
        cls->Add("text", RString(text));
        cls->Add("x", x);
        cls->Add("y", y);
        cls->Add("w", w);
        cls->Add("h", h);
        cls->Add("sizeEx", size);
        if (const ParamEntry* inheritedSize = inherited->FindEntry("size"))
            cls->Add("size", static_cast<float>(*inheritedSize) * size / 0.02f);
        cls->Add("rowHeight", 0.042f);
        const auto color = [&](const char* key, PackedColor c)
        {
            ParamEntry* values = cls->AddArray(key);
            for (float value : {c.R8() / 255.0f, c.G8() / 255.0f, c.B8() / 255.0f, c.A8() / 255.0f})
                values->AddValue(value);
        };
        color("colorText", kWhite);
        color("colorSelect", kWhite);
        color("colorSelectBackground", Alpha(kBlue, 0.85f));
        color("colorActive", kBlue);
        color("colorBackground", background);
        if (std::string(base) == "RscButton")
            cls->Add("style", ST_CENTER);
        cls->SetBase(inherited->GetClassInterface());
        LoadControl(*cls);
    }

    void Build()
    {
        const PackedColor none(0, 0, 0, 0);
        const PackedColor button(10, 22, 36, 230);
        // panels first: controls draw in the order they were made
        AddControl("RscText", "LeftPanel", kLeftPanel, "", kLeftListX, kListTop, kListW, kListH, kPanel);
        AddControl("RscText", "RightPanel", kRightPanel, "", kRightListX, kListTop, kListW, kListH, kPanel);
        AddControl("RscText", "StatsPanel", kStatsPanel, "", kMidX, kStatsY, kMidW, kStatsH, kPanel);
        AddControl("RscText", "InfoPanel", kInfoPanel, "", kMidX, kInfoY, kMidW, kInfoH, kPanel);
        AddControl("RscText", "MsgPanel", kMsgPanel, "", 0.2f, 0.008f, 0.6f, 0.04f, kPanel);
        AddControl("RscText", "BarPanel", kBarPanel, "", 0.0f, kBarY - 0.004f, 1.0f, kBarH + 0.008f, kPanel);
        AddControl("RscListBox", "LeftList", kLeftList, "", kLeftListX + 0.004f, kListTop + kHeaderH, kListW - 0.008f,
                   kListH - kHeaderH - 0.006f, none);
        AddControl("RscListBox", "RightList", kRightList, "", kRightListX + 0.004f, kListTop + kHeaderH,
                   kListW - 0.008f, kListH - kHeaderH - 0.05f, none);
        AddControl("RscButton", "Minus", kMinus, "-", kRightListX + 0.004f, kListTop + kListH - 0.042f, 0.06f, 0.036f,
                   button, 0.03f);
        AddControl("RscButton", "Plus", kPlus, "+", kRightListX + kListW - 0.064f, kListTop + kListH - 0.042f, 0.06f,
                   0.036f, button, 0.03f);
        // the bar along the bottom: Arma 3's Close / Hide / Random left, the loadouts right
        float x = 0.008f;
        for (const auto& [id, label] : {std::pair<int, const char*>{kClose, "Schließen"},
                                        {kHide, "Ausblenden"},
                                        {kRandom, "Zufall"},
                                        {kCamReset, "Kamera"}})
        {
            AddControl("RscButton", label, id, label, x, kBarY, 0.095f, kBarH - 0.004f, button);
            x += 0.1f;
        }
        x = 1.0f - 0.008f - 4 * 0.1f + 0.005f;
        for (const auto& [id, label] : {std::pair<int, const char*>{kSave, "Speichern"},
                                        {kLoad, "Laden"},
                                        {kExport, "Export"},
                                        {kImport, "Import"}})
        {
            AddControl("RscButton", label, id, label, x, kBarY, 0.095f, kBarH - 0.004f, button);
            x += 0.1f;
        }
        // the templates panel (Arma 3's "Save" / "Load" dialog), hidden until asked for
        AddControl("RscText", "TplPanel", kTplPanel, "", kMidX, 0.19f, kMidW, 0.5f, PackedColor(0, 0, 0, 215));
        AddControl("RscEdit", "TplName", kName, "", kMidX + 0.01f, 0.245f, kMidW - 0.02f, 0.04f,
                   PackedColor(20, 30, 45, 255));
        AddControl("RscListBox", "TplList", kLoadouts, "", kMidX + 0.01f, 0.295f, kMidW - 0.02f, 0.32f, none, 0.024f);
        x = kMidX + 0.01f;
        for (const auto& [id, label] : {std::pair<int, const char*>{kTplSave, "Speichern"},
                                        {kTplLoad, "Laden"},
                                        {kTplDelete, "Löschen"},
                                        {kTplClose, "Zurück"}})
        {
            AddControl("RscButton", label, id, label, x, 0.63f, 0.077f, 0.04f, button);
            x += 0.081f;
        }
        _left.listIdc = kLeftList;
        _right.listIdc = kRightList;
    }

    CListBox* List(int idc) { return dynamic_cast<CListBox*>(GetCtrl(idc)); }
    void Show(int idc, bool shown)
    {
        if (IControl* c = GetCtrl(idc))
            c->ShowCtrl(shown);
    }

    void Message(const std::string& text) { _message = text; }

    // --- tabs and lists --------------------------------------------------------------------------
    float TabH() const
    {
        const float sw = GLOB_ENGINE->Width2D(), sh = GLOB_ENGINE->Height2D();
        return sh > 0 ? kTabW * sw / sh : kTabW;
    }

    void DrawTabs(const Category* tabs, size_t n, float x, Category open, bool left, float alpha)
    {
        const float h = TabH();
        auto& input = InputSubsystem::Instance();
        const float mx = 0.5f + input.GetCursorX() * 0.5f, my = 0.5f + input.GetCursorY() * 0.5f;
        for (size_t i = 0; i < n; i++)
        {
            const float y = kTabTop + i * (h + kTabGap);
            const Category c = tabs[i];
            const bool has = _counts[static_cast<int>(c)] > 0;
            const bool sel = c == open;
            const bool hover = has && mx >= x && mx <= x + kTabW && my >= y && my <= y + h;
            Fill(x, y, kTabW, h, sel ? Alpha(kBlue, 0.9f * alpha) : Alpha(kPanel, alpha));
            if (sel) // the line joining the tab to its list, as Arma 3 draws it
                Fill(left ? x + kTabW : x - 0.006f, y + h * 0.45f, 0.006f, h * 0.1f, Alpha(kBlue, alpha));
            const PackedColor tint = !has            ? Alpha(kGrey, 0.35f * alpha)
                                     : hover && !sel ? Alpha(kBlueLight, alpha)
                                                     : Alpha(kWhite, alpha);
            Picture(_icons[static_cast<int>(c)], x + kTabW * 0.12f, y + h * 0.12f, kTabW * 0.76f, h * 0.76f, tint);
            if (hover)
                Text(CategoryLabel(c), left ? x + kTabW + 0.008f : x - 0.008f, y + h * 0.2f, 0.02f,
                     Alpha(kWhite, alpha), left ? 0 : 1);
        }
    }

    // The list's title: the tab's name and how many it lists, over a blue line (Arma 3's header).
    void DrawHeader(const Side& side, float x, float alpha)
    {
        if (side.category == Category::Count)
            return;
        Text(CategoryLabel(side.category), x + 0.008f, kListTop + 0.006f, 0.024f, Alpha(kWhite, alpha));
        Text(std::to_string(side.rows.size()), x + kListW - 0.008f, kListTop + 0.008f, 0.02f, Alpha(kGrey, alpha), 1);
        Fill(x, kListTop + kHeaderH - 0.004f, kListW, 0.002f, Alpha(kBlue, alpha));
    }

    void ClickTabs(float mx, float my)
    {
        const float h = TabH();
        const auto hit = [&](const Category* tabs, size_t n, float x) -> int
        {
            if (mx < x || mx > x + kTabW)
                return -1;
            for (size_t i = 0; i < n; i++)
            {
                const float y = kTabTop + i * (h + kTabGap);
                if (my >= y && my <= y + h)
                    return static_cast<int>(i);
            }
            return -1;
        };
        if (const int i = hit(kLeftTabs, std::size(kLeftTabs), kEdge); i >= 0)
            OpenTab(kLeftTabs[i]);
        else if (const int j = hit(kRightTabs, std::size(kRightTabs), 1.0f - kEdge - kTabW); j >= 0)
        {
            if (_rightOpen && _right.category == kRightTabs[j])
                CloseRight();
            else
                OpenTab(kRightTabs[j]);
        }
    }

  public:
    void OpenTab(Category c)
    {
        if (_counts[static_cast<int>(c)] == 0)
        {
            Message(std::string(CategoryLabel(c)) + ": nichts geladen.");
            return;
        }
        const bool right = std::find(std::begin(kRightTabs), std::end(kRightTabs), c) != std::end(kRightTabs);
        Side& side = right ? _right : _left;
        side.category = c;
        if (right)
        {
            _rightOpen = true;
            Show(kRightPanel, true);
            Show(kRightList, true);
            Show(kMinus, IsCargo(c));
            Show(kPlus, IsCargo(c));
        }
        FillList(side);
        _focus = &side;
    }

  private:
    void CloseRight()
    {
        _rightOpen = false;
        for (int idc : {kRightPanel, kRightList, kMinus, kPlus})
            Show(idc, false);
        _focus = &_left;
    }

    // Arma 3 lists the attachments the held weapon takes, and the cargo it can use first.
    std::vector<int> RowsOf(Category c) const
    {
        std::vector<int> rows;
        const auto& items = Catalog();
        const std::vector<std::string> primary = _outfit.SlotWeapons(Category::Primary);
        const ParamEntry* primaryCls = primary.empty() ? nullptr : MountedClass("CfgWeapons", primary.front());
        const bool attachment =
            c == Category::Optic || c == Category::Muzzle || c == Category::Pointer || c == Category::Bipod;
        std::vector<std::string> usable; // the magazines of what he carries
        if (c == Category::Magazine)
            for (Category w : {Category::Primary, Category::Launcher, Category::Handgun})
                for (const std::string& held : _outfit.SlotWeapons(w))
                    for (const Item& item : items)
                        if (IsWeaponCategory(item.category, item.origin) && SameClass(item.className.c_str(), held))
                            usable.insert(usable.end(), item.magazines.begin(), item.magazines.end());
        std::vector<int> later;
        for (int i = 0; i < static_cast<int>(items.size()); i++)
        {
            const Item& item = items[i];
            if (item.category != c)
                continue;
            if (attachment && primaryCls && item.origin == Origin::Arma3 &&
                !AttachmentFits(*primaryCls, item.className))
                continue;
            const bool first =
                c == Category::Magazine && std::any_of(usable.begin(), usable.end(), [&](const std::string& m)
                                                       { return SameClass(m.c_str(), item.className); });
            (first || c != Category::Magazine ? rows : later).push_back(i);
        }
        rows.insert(rows.end(), later.begin(), later.end());
        return rows;
    }

    void FillList(Side& side)
    {
        side.rows = RowsOf(side.category);
        CListBox* list = List(side.listIdc);
        if (!list)
            return;
        _filling = true;
        list->RemoveAll();
        for (int i : side.rows)
        {
            const int row = list->AddString(RString(Label(Catalog()[i]).c_str()));
            list->SetData(row, RString(Catalog()[i].className.c_str()));
            if (Ref<Texture> picture = PictureOf(Catalog()[i]))
                list->SetTexture(row, picture);
        }
        _filling = false;
        Mark(side);
    }

    std::string Label(const Item& item) const
    {
        std::string label = NameOf(item);
        if (item.origin != Origin::CWA)
            label += std::string("  [") + OriginLabel(item.origin) + "]";
        return label;
    }

    // What he wears or carries of the side's category: green text and the list's selection.
    void Mark(Side& side)
    {
        CListBox* list = List(side.listIdc);
        if (!list || side.rows.empty())
            return;
        const Item& first = Catalog()[side.rows.front()];
        const bool cargo = IsCargo(side.category);
        const std::string worn = cargo ? std::string() : _outfit.Current(side.category, first.origin);
        const PackedColor normal = list->GetFtColor();
        _filling = true;
        for (int r = 0; r < static_cast<int>(side.rows.size()); r++)
        {
            const Item& item = Catalog()[side.rows[r]];
            bool on = !worn.empty() && SameClass(item.className.c_str(), worn);
            if (cargo || side.category == Category::Optic || side.category == Category::Muzzle ||
                side.category == Category::Pointer || side.category == Category::Bipod ||
                side.category == Category::LinkedItem)
            {
                const int n = _outfit.Count(item);
                on = n > 0;
                if (cargo)
                    list->Set(r).text =
                        (RString(((n > 0 ? std::to_string(n) + "x  " : std::string()) + Label(item)).c_str()));
            }
            list->SetFtColor(r, on ? kBlueLight : normal);
            if (on && !cargo && list->GetCurSel() < 0)
                list->SetCurSel(r, false);
        }
        _filling = false;
    }

    // The item the values and the name at the bottom are about: the chosen row, else what he wears.
    const Item* ShownItem() const
    {
        const Side* side = _focus ? _focus : &_left;
        CListBox* list = const_cast<ArsenalDisplay*>(this)->List(side->listIdc);
        const int row = list ? list->GetCurSel() : -1;
        return row >= 0 && row < static_cast<int>(side->rows.size()) ? &Catalog()[side->rows[row]] : nullptr;
    }

    // --- values and name -------------------------------------------------------------------------
    // The highest value of a kind in a category, for bars relative to their kind (as Arma 3's are).
    float MaxOf(Category c, float Item::*field) const
    {
        float best = 0;
        for (const Item& item : Catalog())
            if (item.category == c)
                best = std::max(best, item.*field);
        return best;
    }

    void DrawStats(float alpha)
    {
        const Item* item = ShownItem();
        if (!item)
            return;
        struct Bar
        {
            const char* label;
            float Item::*field;
        };
        std::vector<Bar> bars;
        switch (item->category)
        {
            case Category::Primary:
            case Category::Launcher:
            case Category::Handgun:
                bars = {{"Feuerrate", &Item::rpm}, {"Reichweite", &Item::range}, {"Masse", &Item::mass}};
                break;
            case Category::Uniform:
            case Category::Vest:
            case Category::Headgear:
                bars = {{"Panzerung", &Item::armor}, {"Tragkraft", &Item::load}, {"Masse", &Item::mass}};
                break;
            case Category::Backpack:
                bars = {{"Tragkraft", &Item::load}, {"Masse", &Item::mass}};
                break;
            case Category::Magazine:
            case Category::Throwable:
                bars = {{"Masse", &Item::mass}};
                break;
            default:
                bars = {{"Masse", &Item::mass}};
                break;
        }
        float y = kStatsY + 0.012f;
        for (const Bar& bar : bars)
        {
            const float max = MaxOf(item->category, bar.field);
            const float value = item->*bar.field;
            Text(bar.label, kMidX + 0.01f, y - 0.004f, 0.02f, Alpha(kWhite, alpha));
            const float bx = kMidX + 0.1f, bw = kMidW - 0.11f, bh = 0.014f;
            Fill(bx, y, bw, bh, Alpha(PackedColor(255, 255, 255, 40), alpha));
            if (max > 0 && value > 0)
                Fill(bx, y, bw * std::clamp(value / max, 0.02f, 1.0f), bh, Alpha(kBlue, alpha));
            else
                Text("-", bx + 0.004f, y - 0.006f, 0.02f, Alpha(kGrey, alpha));
            y += 0.034f;
        }
        if (item->count > 0)
            Text(std::to_string(item->count) + " Schuss", kMidX + kMidW - 0.01f, kStatsY + kStatsH - 0.032f, 0.02f,
                 Alpha(kGrey, alpha), 1);
    }

    void DrawInfo(float alpha)
    {
        const Item* item = ShownItem();
        if (!item)
            return;
        Text(NameOf(*item), kMidX + 0.012f, kInfoY + 0.008f, 0.03f, Alpha(kWhite, alpha));
        std::string from = std::string(OriginLabel(item->origin)) +
                           (item->source.empty() ? "" : "  ·  " + item->source) + "  ·  " + item->className;
        Text(from, kMidX + 0.012f, kInfoY + 0.046f, 0.019f, Alpha(kBlueLight, alpha));
    }

    // --- choosing ----------------------------------------------------------------------------------
  public:
    void Choose(Side& side, int row)
    {
        _focus = &side;
        if (row < 0 || row >= static_cast<int>(side.rows.size()))
            return;
        const Item& item = Catalog()[side.rows[row]];
        if (IsCargo(item.category)) // as Arma 3: a cargo row is chosen, "+" and "-" add and take
        {
            Message(NameOf(item) + ": " + std::to_string(_outfit.Count(item)) + "  (+ / - oder Doppelklick)");
            return;
        }
        _outfit.Equip(item);
        const bool has = _outfit.Has(item);
        Message((has ? "Angelegt: " : "Nicht angelegt: ") + NameOf(item));
        if (!has)
            LOG_INFO(UI, "OP arsenal: {} ({}) did not go on", item.className, CategoryLabel(item.category));
        Mark(side);
        // a new weapon changes what fits on it and what it fires
        if (item.category == Category::Primary && _rightOpen)
            FillList(_right);
    }

    // Choose a catalogue item through its tab and row, as a click does (the self-test).
    bool Select(int catalogIndex)
    {
        const Item& item = Catalog()[catalogIndex];
        OpenTab(item.category);
        const bool right =
            std::find(std::begin(kRightTabs), std::end(kRightTabs), item.category) != std::end(kRightTabs);
        Side& side = right ? _right : _left;
        const auto it = std::find(side.rows.begin(), side.rows.end(), catalogIndex);
        if (it == side.rows.end())
            return false;
        const int row = static_cast<int>(it - side.rows.begin());
        if (CListBox* list = List(side.listIdc))
        {
            _filling = true;
            list->SetCurSel(row, false);
            _filling = false;
        }
        Choose(side, row);
        return true;
    }

    const Outfitter& Outfit() const { return _outfit; }

  private:
    void CargoStep(int step)
    {
        CListBox* list = List(kRightList);
        const int row = list ? list->GetCurSel() : -1;
        if (!_rightOpen || !IsCargo(_right.category) || row < 0 || row >= static_cast<int>(_right.rows.size()))
            return;
        const Item& item = Catalog()[_right.rows[row]];
        if (step > 0)
            _outfit.Equip(item);
        else
            _outfit.RemoveOne(item);
        Message(NameOf(item) + ": " + std::to_string(_outfit.Count(item)));
        Mark(_right);
    }

    void Randomize()
    {
        const auto& items = Catalog();
        for (Category c : {Category::Uniform, Category::Vest, Category::Backpack, Category::Headgear, Category::Goggles,
                           Category::Primary, Category::Handgun, Category::Launcher, Category::Face})
        {
            std::vector<int> of;
            for (int i = 0; i < static_cast<int>(items.size()); i++)
                if (items[i].category == c)
                    of.push_back(i);
            if (!of.empty())
                _outfit.Equip(items[of[std::rand() % of.size()]]);
        }
        Message("Zufällige Ausrüstung.");
        FillList(_left);
        if (_rightOpen)
            FillList(_right);
    }

    void SetHidden(bool hidden)
    {
        _hidden = hidden;
        for (int idc : {kLeftPanel, kLeftList, kStatsPanel, kInfoPanel, kMsgPanel, kBarPanel, kClose, kHide, kRandom,
                        kCamReset, kSave, kLoad, kExport, kImport})
            Show(idc, !hidden);
        for (int idc : {kRightPanel, kRightList})
            Show(idc, !hidden && _rightOpen);
        for (int idc : {kMinus, kPlus})
            Show(idc, !hidden && _rightOpen && IsCargo(_right.category));
    }

    // --- loadouts ------------------------------------------------------------------------------
    void ShowTemplates(bool shown, bool saving = false)
    {
        _templates = shown;
        for (int idc : {kTplPanel, kName, kLoadouts, kTplSave, kTplLoad, kTplDelete, kTplClose})
            Show(idc, shown);
        if (!shown)
            return;
        _loadouts = ReadLoadouts();
        if (CListBox* list = List(kLoadouts))
        {
            list->RemoveAll();
            for (const auto& [name, text] : _loadouts)
                list->AddString(RString(name.c_str()));
        }
        if (auto* edit = dynamic_cast<CEdit*>(GetCtrl(kName)); edit && saving)
        {
            std::time_t now = std::time(nullptr);
            char stamp[32] = {};
            std::strftime(stamp, sizeof(stamp), "%d.%m. %H:%M", std::localtime(&now));
            const std::vector<std::string> primary = _outfit.SlotWeapons(Category::Primary);
            edit->SetText(
                RString((std::string("Ausrüstung ") + stamp + (primary.empty() ? "" : " " + primary.front())).c_str()));
            FocusCtrl(kName);
        }
    }

    void SaveLoadout()
    {
        const std::string text = _outfit.LoadoutText();
        auto* edit = dynamic_cast<CEdit*>(GetCtrl(kName));
        std::string name = edit ? std::string(static_cast<const char*>(edit->GetText())) : std::string();
        std::replace(name.begin(), name.end(), '\t', ' ');
        if (text.empty() || name.empty())
        {
            Message("Speichern nicht möglich: kein Name oder keine Ausrüstung.");
            return;
        }
        // the same name again replaces it
        _loadouts.erase(
            std::remove_if(_loadouts.begin(), _loadouts.end(), [&](const auto& l) { return l.first == name; }),
            _loadouts.end());
        _loadouts.emplace_back(name, text);
        WriteLoadouts(_loadouts);
        ShowTemplates(true);
        Message("Gespeichert: " + name);
    }

    int SelectedLoadout()
    {
        CListBox* list = List(kLoadouts);
        const int row = list ? list->GetCurSel() : -1;
        return row >= 0 && row < static_cast<int>(_loadouts.size()) ? row : -1;
    }

    void LoadLoadout()
    {
        const int row = SelectedLoadout();
        if (row < 0)
            return;
        const bool ok = _outfit.ApplyLoadout(_loadouts[row].second);
        Message((ok ? "Geladen: " : "Laden fehlgeschlagen: ") + _loadouts[row].first);
        ShowTemplates(false);
        FillList(_left);
        if (_rightOpen)
            FillList(_right);
    }

    void DeleteLoadout()
    {
        const int row = SelectedLoadout();
        if (row < 0)
            return;
        const std::string name = _loadouts[row].first;
        _loadouts.erase(_loadouts.begin() + row);
        WriteLoadouts(_loadouts);
        ShowTemplates(true);
        Message("Gelöscht: " + name);
    }

    void ExportLoadout()
    {
        const std::string text = _outfit.LoadoutText();
        if (text.empty())
            return;
        const std::string line = "this setUnitLoadout " + text + ";";
        SDL_SetClipboardText(line.c_str());
        Message("In die Zwischenablage kopiert (setUnitLoadout).");
        LOG_INFO(UI, "OP arsenal: export {}", line);
    }

    // The clipboard's setUnitLoadout array (an exported line or the bare array), as Arma 3's Import.
    void ImportLoadout()
    {
        char* clip = SDL_GetClipboardText();
        std::string text = clip ? clip : "";
        SDL_free(clip);
        const size_t open = text.find('['), close = text.rfind(']');
        if (open == std::string::npos || close == std::string::npos || close < open)
        {
            Message("Import: keine Ausrüstung in der Zwischenablage.");
            return;
        }
        const bool ok = _outfit.ApplyLoadout(text.substr(open, close - open + 1));
        Message(ok ? "Ausrüstung aus der Zwischenablage geladen." : "Import fehlgeschlagen.");
        FillList(_left);
        if (_rightOpen)
            FillList(_right);
    }

    // --- camera --------------------------------------------------------------------------------
    void CameraOpen()
    {
        _opened = Glob.uiTime;
        _outfit.Run(
            "OP_arsenalCam = \"camera\" camCreate (getPos _this); OP_arsenalCam cameraEffect [\"internal\", \"back\"]");
        _cameraOn = true;
        CameraReset();
    }

    void CameraReset()
    {
        _yaw = 0;
        _pitch = 8;
        _distance = 3.4f;
        CameraUpdate();
    }

    void CameraUpdate()
    {
        if (!_cameraOn)
            return;
        constexpr float kDeg = 3.14159265f / 180.0f;
        const float r = _distance * std::cos(_pitch * kDeg);
        const float z = _distance * std::sin(_pitch * kDeg);
        const float height = 1.0f; // Arma 3 keeps the unit in the middle, between both lists
        const std::string code = "_p = getPos _this; _d = (getDir _this) + " + Num(_yaw) +
                                 "; OP_arsenalCam camSetTarget [(_p select 0), (_p select 1), (_p select 2) + " +
                                 Num(height) + "]; OP_arsenalCam camSetPos [(_p select 0) + (sin _d) * " + Num(r) +
                                 ", (_p select 1) + (cos _d) * " + Num(r) + ", (_p select 2) + " + Num(height + z) +
                                 "]; OP_arsenalCam camCommit 0";
        _outfit.Run(code);
    }

    bool OverPanels(float mx, float my) const
    {
        if (my >= kBarY - 0.01f || mx < kLeftListX + kListW || (_rightOpen && mx > kRightListX) ||
            mx > 1.0f - kEdge - kTabW)
            return true;
        return mx > kMidX && mx < kMidX + kMidW && my > kStatsY;
    }

    void OrbitCamera(InputSubsystem& input, float mx, float my)
    {
        const bool free = !_templates && (_hidden || !OverPanels(mx, my));
        const bool down = input.IsMouseRightDown() || (input.IsMouseLeftDown() && free);
        bool changed = false;
        if (down && _dragging)
        {
            const float dx = mx - _lastX, dy = my - _lastY;
            if (dx != 0 || dy != 0)
            {
                _yaw -= dx * 360.0f;
                _pitch = std::clamp(_pitch + dy * 120.0f, -15.0f, 70.0f);
                changed = true;
            }
        }
        _dragging = down && (_dragging || free || input.IsMouseRightDown());
        _lastX = mx;
        _lastY = my;
        if (free)
            if (const float wheel = input.GetMouseWheel(); wheel != 0)
            {
                _distance = std::clamp(_distance * (wheel > 0 ? 0.9f : 1.0f / 0.9f), 1.0f, 8.0f);
                changed = true;
            }
        if (changed)
            CameraUpdate();
    }

    void Close()
    {
        if (!_cameraOn)
            return;
        _cameraOn = false;
        InputSubsystem::Instance().SetSuppressRightButtonActions(false);
        _outfit.Run("OP_arsenalCam cameraEffect [\"terminate\", \"back\"]; camDestroy OP_arsenalCam");
        LOG_INFO(UI, "OP arsenal: closed");
    }

    ParamFile _resources;
    Outfitter _outfit;
    bool _topLevel;
    bool _filling = false;
    bool _cameraOn = false;
    bool _dragging = false;
    bool _lastLDown = false;
    bool _selfTestPending = false;
    bool _hidden = false;
    bool _templates = false;
    bool _rightOpen = false;
    float _lastX = 0, _lastY = 0;
    float _yaw = 0, _pitch = 8, _distance = 3.4f;
    Foundation::UITime _opened;
    Side _left, _right;
    Side* _focus = nullptr;
    std::string _message;
    int _counts[kCategoryCount] = {};
    Ref<Texture> _icons[kCategoryCount];
    std::vector<std::pair<std::string, std::string>> _loadouts;
};

// ---------------------------------------------------------------------------------------------
// The self-test: containers first (the inventory items and magazines need somewhere to go),
// then what goes on the body, the weapons, an attachment on a weapon it fits, the rest.
std::vector<std::array<int, 4>> ArsenalDisplay::RunSelfTest()
{
    static const Category kOrder[] = {
        Category::Uniform,     Category::Vest,      Category::Backpack, Category::Headgear, Category::Goggles,
        Category::NightVision, Category::Binocular, Category::Handgun,  Category::Launcher, Category::Primary,
        Category::Optic,       Category::Muzzle,    Category::Pointer,  Category::Bipod,    Category::LinkedItem,
        Category::Magazine,    Category::Throwable, Category::Item,     Category::Face,     Category::Voice};
    const auto& items = Catalog();
    const std::string before = _outfit.LoadoutText();
    const std::string faceBefore = _outfit.Identity(Category::Face);
    const std::string voiceBefore = _outfit.Identity(Category::Voice);
    const std::string poseBefore = _outfit.RunText("animationState _this");
    std::vector<std::array<int, 4>> results; // category, n, ok, model loaded (of those checked)
    std::vector<std::string> lines;
    std::string okList, nList, modelList, catList;
    int totalN = 0, totalOk = 0;
    for (Category category : kOrder)
    {
        int n = 0, ok = 0, modelChecked = 0, modelOk = 0, skipped = 0;
        std::vector<std::string> failed;
        for (int i = 0; i < static_cast<int>(items.size()); i++)
        {
            const Item& item = items[i];
            if (item.category != category)
                continue;
            n++;
            // an Arma 3 attachment goes on a primary whose WeaponSlotsInfo lists it
            const bool attachment = category == Category::Optic || category == Category::Muzzle ||
                                    category == Category::Pointer || category == Category::Bipod;
            if (attachment && item.origin == Origin::Arma3)
            {
                const std::vector<std::string> held = _outfit.SlotWeapons(Category::Primary);
                const ParamEntry* heldCls = held.empty() ? nullptr : MountedClass("CfgWeapons", held.front());
                if (!heldCls || !AttachmentFits(*heldCls, item.className))
                {
                    int carrier = -1;
                    for (int w = 0; w < static_cast<int>(items.size()) && carrier < 0; w++)
                        if (items[w].category == Category::Primary && items[w].origin == Origin::Arma3)
                            if (const ParamEntry* cls = MountedClass("CfgWeapons", items[w].className);
                                cls && AttachmentFits(*cls, item.className))
                                carrier = w;
                    if (carrier < 0)
                    {
                        skipped++;
                        continue; // no weapon takes it: not counted as a failure
                    }
                    _outfit.Equip(items[carrier]); // straight on: switching the lists would reload them
                }
            }
            Select(i);
            if (IsCargo(item.category))
                CargoStep(+1); // a cargo row is only chosen; "+" puts one in, as a player does
            const bool has = _outfit.Has(item);
            ok += has;
            if (!has && failed.size() < 12)
                failed.push_back(item.className);
            if (const int model = _outfit.ModelShown(item); model >= 0)
            {
                modelChecked++;
                modelOk += model;
            }
            // what piles up comes off again
            if (category == Category::Magazine || category == Category::Throwable || category == Category::Item)
                _outfit.Remove(category, item.origin, &item);
        }
        if (n == 0)
            continue;
        n -= skipped;
        results.push_back({static_cast<int>(category), n, ok, modelOk});
        totalN += n;
        totalOk += ok;
        std::string fail;
        for (const std::string& f : failed)
            fail += (fail.empty() ? "" : ",") + f;
        char buffer[512];
        std::snprintf(buffer, sizeof(buffer), "OPARSENAL cat=%s n=%d ok=%d model=%d/%d skipped=%d fail=[%s]",
                      CategoryLabel(category), n, ok, modelOk, modelChecked, skipped, fail.c_str());
        lines.emplace_back(buffer);
        LOG_INFO(UI, "{}", buffer);
        const auto join = [](std::string& list, const std::string& v) { list += (list.empty() ? "" : ",") + v; };
        join(okList, std::to_string(ok));
        join(nList, std::to_string(n));
        join(modelList, std::to_string(modelOk) + "/" + std::to_string(modelChecked));
        join(catList, CategoryLabel(category));
    }
    const std::string poseAfter = _outfit.RunText("animationState _this");
    _outfit.ApplyLoadout(before);
    _outfit.SetIdentity(Category::Face, faceBefore);
    _outfit.SetIdentity(Category::Voice, voiceBefore);
    const std::string poseRestored = _outfit.RunText("animationState _this");
    const std::string summary = "OPARSENAL ok=[" + okList + "] n=[" + nList + "] model=[" + modelList +
                                "] categories=[" + catList + "] total=" + std::to_string(totalOk) + "/" +
                                std::to_string(totalN) + " pose=" + poseBefore + "/" + poseAfter + "/" + poseRestored +
                                " game=" + (Arma1Compat::Active() ? Arma1Compat::Label() : "CWA");
    lines.push_back(summary);
    LOG_INFO(UI, "{}", summary);
    // the result file a test harness waits for (Scripts\Test-OPArsenal.ps1)
    const std::string file =
        std::string(static_cast<const char*>(GetUserDirectory())) + "Config/op-arsenal-selftest.txt";
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(file).parent_path(), ec);
    std::ofstream out(file, std::ios::trunc);
    for (const std::string& l : lines)
        out << l << '\n';
    Message("Selbsttest: " + std::to_string(totalOk) + " von " + std::to_string(totalN) + " angelegt");
    OpenTab(Category::Primary);
    return results;
}

ControlsContainer* TopUserDialog()
{
    auto* top = GWorld ? dynamic_cast<ControlsContainer*>(GWorld->UserDialog()) : nullptr;
    while (top && top->Child())
        top = top->Child();
    return top;
}

ArsenalDisplay* OpenDisplay(Person* unit)
{
    if (!GWorld || !unit || GOpen)
        return nullptr;
    ControlsContainer* parent = TopUserDialog();
    auto* display = new ArsenalDisplay(parent, unit, parent == nullptr);
    if (parent)
        parent->CreateChild(display);
    else
        GWorld->SetUserDialog(display);
    // the arsenal mission's automatic test (Test-OPArsenal.ps1 sets it)
    static bool autoTested = false;
    if (const char* env = std::getenv("OP_ARSENAL_SELFTEST"); env && *env == '1' && !autoTested)
    {
        autoTested = true;
        display->RequestSelfTest();
    }
    return display;
}

Person* PersonOf(GameValuePar value)
{
    return dyn_cast<Person>(GetObject(value));
}
} // namespace

namespace Poseidon::OPArsenal
{
std::string AssetPath(const std::string& relative)
{
    // the game folder's assets\ (cwd), as Deploy.ps1 installs them; else the build's own folder:
    // <build>\assets\ or, for a build in <folder>\bin\, <folder>\assets\ (owner, 30.11.: a test
    // build lives only in its own _OpenPoseidon-<Name> folder, nothing is copied into the game)
    if (std::filesystem::exists(relative))
        return relative;
    if (const char* base = SDL_GetBasePath()) // SDL3: owned by SDL, not freed
    {
        const std::filesystem::path exeDir(base);

        for (const std::filesystem::path& root : {exeDir, exeDir.parent_path().parent_path()})
        {
            const std::filesystem::path candidate = root / relative;
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec))
                return candidate.string();
        }
    }
    return relative;
}

std::string MissionFile()
{
    // the Arma 3 version stands an Arma 3 soldier in Arma 3's VR world: CWA's soldiers have no
    // Arma 3 skeleton for its uniforms
    return AssetPath(Arma1Compat::Active() && Arma1Compat::Generation() >= 3
                         ? "assets\\arsenal\\OPArsenalA3.VR\\mission.sqm"
                         : "assets\\arsenal\\OPArsenal.Intro\\mission.sqm");
}

bool Open(Person* unit)
{
    return OpenDisplay(unit) != nullptr;
}

bool IsOpen()
{
    return GOpen != nullptr;
}
} // namespace Poseidon::OPArsenal

// Script commands (registered in GameStateExt.cpp).
GameValue OpArsenalOpen(const GameState* /*state*/, GameValuePar oper1)
{
    return OpenDisplay(PersonOf(oper1)) != nullptr;
}

GameValue OpArsenalIsOpen(const GameState* /*state*/)
{
    return GOpen != nullptr;
}

GameValue OpArsenalSelfTest(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    ArsenalDisplay* display = GOpen ? GOpen : OpenDisplay(PersonOf(oper1));
    if (!display)
        return value;
    for (const auto& [category, n, ok, model] : display->RunSelfTest())
    {
        GameArrayType row;
        row.Add(GameValue(RString(CategoryLabel(static_cast<Category>(category)))));
        row.Add(GameValue(static_cast<float>(n)));
        row.Add(GameValue(static_cast<float>(ok)));
        row.Add(GameValue(static_cast<float>(model)));
        out.Add(GameValue(row));
    }
    return value;
}
