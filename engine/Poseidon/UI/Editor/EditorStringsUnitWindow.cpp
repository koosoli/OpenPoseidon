// The built-in English texts of the mission editor's unit window (UI/Map/UnitWindow.cpp).
//
// The keys and the way of using them come from the VBS1 Remastered fork (GPL-3.0-or-later), which
// keeps its texts in a stringtable of its own data; the texts here are written for this project. A
// stringtable that defines a key wins (EditorStrings::Get).
#include <Poseidon/UI/Editor/EditorStrings.hpp>

const Poseidon::EditorStrings::Entry Poseidon::EditorStrings::kUnitWindowStrings[] = {
    // window and footer
    {"STR_OP_UW_OK", "OK"},
    {"STR_OP_UW_CANCEL", "Cancel"},
    {"STR_OP_UW_COPY", "Copy unit"},
    {"STR_OP_UW_PASTE", "Paste unit"},
    {"STR_OP_UW_COPIED", "Unit copied"},
    {"STR_OP_UW_PASTED", "Unit pasted"},
    {"STR_OP_UW_HOTKEYS",
     "Enter: OK   Esc: cancel   Ctrl+C / Ctrl+V: copy / paste unit   Ctrl+F: search   Ctrl+E: init editor"},

    // header
    {"STR_OP_UW_SUB_NAMEHINT", "Soldier"},
    {"STR_OP_UW_SUB_GROUP", "Group %d, unit %d"},
    {"STR_OP_UW_SUB_NEW", "New unit"},
    {"STR_OP_UW_SUB_VAR", "variable %s"},
    {"STR_OP_UW_T_INF", "Infantry"},
    {"STR_OP_UW_T_VEH", "Vehicles"},
    {"STR_OP_UW_T_AIR", "Air"},
    {"STR_OP_UW_T_STATIC", "Static"},
    {"STR_OP_UW_C_PLAYER", "Player"},
    {"STR_OP_UW_C_PLAYABLE", "Playable"},
    {"STR_OP_UW_C_AI", "AI"},

    // left column
    {"STR_OP_UW_S_SIDE", "Side"},
    {"STR_OP_UW_S_SOLDIER", "Soldier"},
    {"STR_OP_UW_S_VEHICLE", "Vehicle"},
    {"STR_OP_UW_SEARCH", "Search..."},
    {"STR_OP_UW_NOCLASSES", "Nothing of this type for the side."},

    // centre
    {"STR_OP_UW_S_PREVIEW", "Preview"},
    {"STR_OP_UW_S_WEAPONS", "Weapons"},
    {"STR_OP_UW_S_WEAPONS_HINT", "from the class"},
    {"STR_OP_UW_S_MAGAZINES", "Magazines"},
    {"STR_OP_UW_NOWEAPONS", "This class carries no weapons."},
    {"STR_OP_UW_NOMAGS", "This class carries no magazines."},
    {"STR_OP_UW_S_CREW", "Crew and passengers"},
    {"STR_OP_UW_V_COMMANDER", "Commander"},
    {"STR_OP_UW_V_GUNNER", "Gunner"},
    {"STR_OP_UW_V_DRIVER", "Driver"},
    {"STR_OP_UW_V_PILOT", "Pilot"},
    {"STR_OP_UW_V_CARGO", "Cargo"},
    {"STR_OP_UW_V_CARGO_N", "%d seats"},
    {"STR_OP_UW_V_CARGO_NONE", "none"},
    {"STR_OP_UW_V_EMPTYNOW", "empty"},
    {"STR_OP_UW_V_FILL", "Crew it"},
    {"STR_OP_UW_V_EMPTY", "Leave it empty"},

    // right column: the unit
    {"STR_OP_UW_S_UNIT", "Unit"},
    {"STR_OP_UW_S_VEHUNIT", "Vehicle"},
    {"STR_OP_UW_F_RANK", "Rank"},
    {"STR_OP_UW_F_CONTROL", "Control"},
    {"STR_OP_UW_F_NAME", "Name (variable)"},
    {"STR_OP_UW_F_DESC", "MP description"},
    {"STR_OP_UW_F_AGE", "Age"},
    {"STR_OP_UW_F_LOCK", "Lock"},
    {"STR_OP_UW_S_STATE", "State"},
    {"STR_OP_UW_F_SKILL", "Skill"},
    {"STR_OP_UW_F_HEALTH", "Health"},
    {"STR_OP_UW_F_AMMO", "Ammunition"},
    {"STR_OP_UW_F_FUEL", "Fuel"},
    {"STR_OP_UW_F_FUEL_NA", "Fuel (vehicles only)"},
    {"STR_OP_UW_S_PLACE", "Placement"},
    {"STR_OP_UW_F_AZIMUTH", "Azimuth"},
    {"STR_OP_UW_F_SPECIAL", "Special"},
    {"STR_OP_UW_F_RADIUS", "Placement radius"},
    {"STR_OP_UW_F_PRESENCE", "Probability of presence"},
    {"STR_OP_UW_F_CONDITION", "Condition of presence"},

    // right column: behaviour presets
    {"STR_OP_UW_S_BEHAVIOUR", "Behaviour"},
    {"STR_OP_UW_S_BEH_HINT", "adds a line to the init"},
    {"STR_OP_UW_B_HOLD", "Hold position"},
    {"STR_OP_UW_B_CARELESS", "Careless"},
    {"STR_OP_UW_B_CAPTIVE", "Captive (not shot at)"},
    {"STR_OP_UW_B_INVULN", "Invulnerable"},
    {"STR_OP_UW_B_INFAMMO", "Unlimited ammunition"},
    {"STR_OP_UW_B_MARKERS", "Random position on markers"},

    // init
    {"STR_OP_UW_S_INIT", "Init script"},
    {"STR_OP_UW_INIT_EMPTY", "Empty. Click to write script that runs on this unit when the mission starts."},
    {"STR_OP_UW_EXPAND", "Open editor (Ctrl+E)"},

    // the init editor
    {"STR_OP_UW_E_TITLE", "Init script"},
    {"STR_OP_UW_E_SUB", "Script of %s: this is the unit"},
    {"STR_OP_UW_E_OK", "Syntax OK"},
    {"STR_OP_UW_E_ERR", "Error: %s"},
    {"STR_OP_UW_COLLAPSE", "Back to the unit"},
    {"STR_OP_UW_E_SEARCH", "Search commands..."},
    {"STR_OP_UW_E_NOCMD", "No command \"%s\""},
    {"STR_OP_UW_E_KEYS", "Ctrl+Space: complete   Ctrl+F: search   Tab: insert"},
    {"STR_OP_UW_E_HELP", "Help"},
    {"STR_OP_UW_E_EXAMPLE", "Example"},
    {"STR_OP_UW_E_INSERT", "Insert example"},
    {"STR_OP_UW_E_SNIPPETS", "Snippets"},
    {"STR_OP_UW_E_FOOT", "%d commands known to this game"},
    {"STR_OP_UW_E_DONE", "Done"},
    {"STR_OP_UW_SN_DOWN", "Lie down"},
    {"STR_OP_UW_SN_STEALTH", "Stealth"},
    {"STR_OP_UW_SN_DAMAGE", "Half damage"},
    {"STR_OP_UW_SN_FUEL", "Low fuel"},
    {"STR_OP_UW_SN_BINOC", "Add binoculars"},
    {"STR_OP_UW_SN_EVENT", "Killed handler"},

    {nullptr, nullptr}};
