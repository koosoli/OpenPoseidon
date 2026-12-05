// The editor screen's built-in English texts - see EditorStrings.hpp. Written for this project (the
// fork's own texts are in its data, which is not ours to ship).
#include <Poseidon/UI/Editor/EditorStrings.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/UI/Locale/Stringtable/Stringtable.hpp>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

namespace Poseidon::EditorStrings
{
const Entry kScreenStrings[] = {
    // top bar
    {"STR_OP_ME_UNTITLED", "Untitled mission"},
    {"STR_OP_ME_SAVEDAT", "saved %s"},
    {"STR_OP_ME_AUTOSAVE", "autosave on"},
    {"STR_OP_ME_AUTOSAVEDAT", "autosaved %s"},
    {"STR_OP_ME_PH_BRIEF", "Briefing"},
    {"STR_OP_ME_PH_MISSION", "Mission"},
    {"STR_OP_ME_PH_INTRO", "Intro"},
    {"STR_OP_ME_PH_OUTRO", "Outro"},
    {"STR_OP_ME_WEATHER", "%02d.%02d  %02d:%02d  ·  clouds %d %%  ·  fog %d %%"},
    {"STR_OP_ME_EXIT", "Exit"},
    {"STR_OP_ME_PREVIEW", "Preview"},
    {"STR_OP_ME_PREVIEW_HERE", "Preview from a point on the map"},
    {"STR_OP_ME_CHECK", "Check"},
    {"STR_OP_ME_SAVE", "Save"},
    {"STR_OP_ME_SAVE_QUICK", "Save  (Ctrl+S)"},
    {"STR_OP_ME_SAVE_AS", "Save as..."},
    {"STR_OP_ME_MERGE", "Merge another mission..."},
    {"STR_OP_ME_OPEN", "Open"},
    {"STR_OP_ME_SAVED", "Saved at %s"},
    {"STR_OP_ME_UNDONE", "Undone"},
    {"STR_OP_ME_REDONE", "Redone"},
    // more menu
    {"STR_OP_ME_MODE_ADV", "Mode: advanced (switch to easy)"},
    {"STR_OP_ME_MODE_EASY", "Mode: easy (switch to advanced)"},
    {"STR_OP_ME_SHOWIDS", "Show object IDs"},
    {"STR_OP_ME_TEXTURES", "Satellite textures"},
    {"STR_OP_ME_SLOTS", "Multiplayer slots"},
    {"STR_OP_ME_TIMELINE", "Trigger timeline"},
    {"STR_OP_ME_PASTE", "Paste  (Ctrl+V)"},
    {"STR_OP_ME_CONTINUE", "Continue the preview"},
    {"STR_OP_ME_CLEAR", "Clear the mission"},
    // tool rail
    {"STR_OP_ME_TOOL_1", "Units"},
    {"STR_OP_ME_TOOL_2", "Groups"},
    {"STR_OP_ME_TOOL_3", "Triggers"},
    {"STR_OP_ME_TOOL_4", "Waypoints"},
    {"STR_OP_ME_TOOL_5", "Sync"},
    {"STR_OP_ME_TOOL_6", "Markers"},
    {"STR_OP_ME_TOOL_7", "Strikes"},
    {"STR_OP_ME_TOOL_8", "Objects"},
    {"STR_OP_ME_TOOL_9", "Templates"},
    {"STR_OP_ME_NOSTRIKES", "Strikes (F7) are not part of this game"},
    {"STR_OP_ME_HINT_1", "Pick a unit, then double-click the map to place it. Double-click a unit to edit it."},
    {"STR_OP_ME_HINT_2", "Pick a group, then double-click the map. R turns it before placing."},
    {"STR_OP_ME_HINT_3", "Double-click the map to add a trigger. The list shows the mission's triggers."},
    {"STR_OP_ME_HINT_4", "Select a group, then double-click the map to add a waypoint to its route."},
    {"STR_OP_ME_HINT_5", "Drag from a waypoint or trigger to another to synchronise them."},
    {"STR_OP_ME_HINT_6", "Double-click the map to add a marker."},
    {"STR_OP_ME_HINT_7", "Not available in this game."},
    {"STR_OP_ME_HINT_8", "Pick an object, then double-click the map for its settings."},
    {"STR_OP_ME_HINT_9", "Your saved compositions and the ready groups. Double-click the map to place one."},
    {"STR_OP_ME_FOOT_1", "Esc drops the picked unit · 1-5 switch the side"},
    {"STR_OP_ME_FOOT_2", "Esc drops the picked group · 1-3 switch the side"},
    {"STR_OP_ME_FOOT_3", "Click a trigger to show it, double-click to edit it"},
    {"STR_OP_ME_FOOT_4", "Click a group to select it and see its route"},
    {"STR_OP_ME_FOOT_5", "Groups with synchronised waypoints"},
    {"STR_OP_ME_FOOT_6", "Click a marker to show it on the map"},
    {"STR_OP_ME_FOOT_7", ""},
    {"STR_OP_ME_FOOT_8", "Objects are placed as empty vehicles"},
    {"STR_OP_ME_FOOT_9", ""},
    {"STR_OP_ME_SEARCH", "Search..."},
    {"STR_OP_ME_SIDE_W", "BLUFOR"},
    {"STR_OP_ME_SIDE_E", "OPFOR"},
    {"STR_OP_ME_SIDE_G", "Resistance"},
    {"STR_OP_ME_SIDE_C", "Civilian"},
    {"STR_OP_ME_SIDE_L", "Logic"},
    {"STR_OP_ME_SIDE_EMPTY", "Empty"},
    {"STR_OP_ME_SIDE_ASIS", "Side as saved"},
    {"STR_OP_ME_ANYSIDE", "Any side"},
    {"STR_OP_ME_CAT_INF", "Infantry"},
    {"STR_OP_ME_CAT_VEH", "Vehicles"},
    {"STR_OP_ME_CAT_AIR", "Air"},
    {"STR_OP_ME_CAT_STATIC", "Static"},
    {"STR_OP_ME_CFGGROUPS", "Groups from the config"},
    {"STR_OP_ME_NUNITS", "%d units"},
    {"STR_OP_ME_ROTATE", "Rotation"},
    {"STR_OP_ME_ROT_R", "R"},
    {"STR_OP_ME_SPREAD", "Spread"},
    {"STR_OP_ME_EMPTYLIST", "Nothing here yet"},
    {"STR_OP_ME_GROUPN", "Group %d"},
    {"STR_OP_ME_UNITN", "unit %d"},
    {"STR_OP_ME_TRIGN", "Trigger %d"},
    {"STR_OP_ME_WPN", "Waypoint %d"},
    {"STR_OP_ME_NWP", "%d WP"},
    {"STR_OP_ME_NSYNC", "%d sync"},
    // templates
    {"STR_OP_ME_TPL_NONE", "No saved templates yet. Select units on the map and save them as a template."},
    {"STR_OP_ME_TPL_BUILTIN", "Ready groups"},
    {"STR_OP_ME_TPL_SUM", "%d men, %d vehicles, %d waypoints, %d triggers, %d markers"},
    {"STR_OP_ME_MINE", "mine"},
    {"STR_OP_ME_TPL_SAVESEL", "Save the selection as a template"},
    {"STR_OP_ME_TPL_DEFNAME", "Template (%d units)"},
    {"STR_OP_ME_TPL_NAME", "Name"},
    {"STR_OP_ME_TPL_DESC", "Description"},
    {"STR_OP_ME_TPL_SAVED", "Template \"%s\" saved"},
    {"STR_OP_ME_TPL_FAIL", "The template could not be saved"},
    {"STR_OP_ME_TPL_PLACED", "Template placed"},
    {"STR_OP_ME_TPL_FOOT", "Templates are kept in your profile and work in every mission"},
    {"STR_OP_ME_TPLW_DESC", "Description"},
    {"STR_OP_ME_TPLW_HINT", "The template keeps the units' classes, gear, init lines and routes. "
                            "It is placed centred on the cursor."},
    {"STR_OP_ME_TPLW_PARTS", "What goes in"},
    {"STR_OP_ME_TPLW_UNITS", "Units and crewed vehicles"},
    {"STR_OP_ME_TPLW_EMPTY", "Empty vehicles and objects"},
    {"STR_OP_ME_TPLW_ROUTES", "Waypoints"},
    {"STR_OP_ME_TPLW_TRIGGERS", "Triggers"},
    {"STR_OP_ME_TPLW_MARKERS", "Markers"},
    {"STR_OP_ME_TPLW_PREVIEW", "Preview"},
    {"STR_OP_ME_TPLW_SIDE", "Side:"},
    {"STR_OP_ME_TPLW_SAVE", "Save template"},
    {"STR_OP_ME_TPLW_FOOT", "Saved as a mission.sqm class in your profile's EditorTemplates folder"},
    // right panel
    {"STR_OP_ME_MISSION", "Mission"},
    {"STR_OP_ME_MSUM", "%d men · %d vehicles · %d groups · %d triggers"},
    {"STR_OP_ME_T_EMPTY", "Empty vehicles"},
    {"STR_OP_ME_T_TRIGGERS", "Triggers"},
    {"STR_OP_ME_T_MARKERS", "Markers"},
    {"STR_OP_ME_PLAYER", "Player"},
    {"STR_OP_ME_PLAYABLE", "Playable"},
    {"STR_OP_ME_AI", "AI"},
    {"STR_OP_ME_EMPTYMISSION", "The mission is empty"},
    {"STR_OP_ME_SELECTED", "Selected"},
    {"STR_OP_ME_NOSEL", "Nothing selected."},
    {"STR_OP_ME_NOSEL2", "Click a unit, trigger or marker on the map, or a row of the tree above. Drag a box to "
                         "select several."},
    {"STR_OP_ME_NSEL", "%d selected"},
    {"STR_OP_ME_K_FIRST", "First"},
    {"STR_OP_ME_K_POS", "Position"},
    {"STR_OP_ME_K_RANK", "Rank"},
    {"STR_OP_ME_K_CTRL", "Control"},
    {"STR_OP_ME_K_SKILL", "Skill"},
    {"STR_OP_ME_K_STATE", "Health · fuel · ammo"},
    {"STR_OP_ME_K_AZ", "Azimuth"},
    {"STR_OP_ME_K_PRES", "Presence"},
    {"STR_OP_ME_K_RANDOM", "Random start"},
    {"STR_OP_ME_K_AREA", "Area"},
    {"STR_OP_ME_K_COND", "Condition"},
    {"STR_OP_ME_K_ACT", "On activation"},
    {"STR_OP_ME_K_ACTBY", "Activated by"},
    {"STR_OP_ME_K_TIMEOUT", "Timeout"},
    {"STR_OP_ME_K_SYNC", "Synchronised"},
    {"STR_OP_ME_K_GROUP", "Group"},
    {"STR_OP_ME_K_TEXT", "Text"},
    {"STR_OP_ME_K_TYPE", "Type"},
    {"STR_OP_ME_K_COUNT", "Count"},
    {"STR_OP_ME_TRIGGER", "Trigger"},
    {"STR_OP_ME_SETTINGS", "Settings..."},
    {"STR_OP_ME_COPY", "Copy"},
    {"STR_OP_ME_TOGROUP", "To group"},
    {"STR_OP_ME_DELETE", "Delete"},
    {"STR_OP_ME_RANK0", "Private"},
    {"STR_OP_ME_RANK1", "Corporal"},
    {"STR_OP_ME_RANK2", "Sergeant"},
    {"STR_OP_ME_RANK3", "Lieutenant"},
    {"STR_OP_ME_RANK4", "Captain"},
    {"STR_OP_ME_RANK5", "Major"},
    {"STR_OP_ME_RANK6", "Colonel"},
    // status bar
    {"STR_OP_ME_CURSOR", "Cursor"},
    {"STR_OP_ME_HEIGHT", "height"},
    {"STR_OP_ME_SELCOUNT", "%d selected"},
    {"STR_OP_ME_CHK_OK", "Mission check: no problems"},
    {"STR_OP_ME_CHK_ERR", "%d errors, %d warnings"},
    {"STR_OP_ME_CHK_WARN", "%d warnings"},
    {"STR_OP_ME_CHK_NOPLAYER", "The mission has no player"},
    {"STR_OP_ME_PICK_JOIN", "Click a unit of the group to join"},
    {"STR_OP_ME_PICK_PREVIEW", "Click where the preview starts"},
    {"STR_OP_ME_PICK_RULER", "Click two points to measure"},
    {"STR_OP_ME_PICK_NONE", "No unit there"},
    {"STR_OP_ME_JOINED", "Joined the group"},
    {"STR_OP_ME_COPIED", "Copied"},
    {"STR_OP_ME_DUPLICATED", "Duplicated"},
    {"STR_OP_ME_HIDDEN", "Interface hidden - press H to show it"},
    // map widgets
    {"STR_OP_ME_LAYERS", "LAYERS"},
    {"STR_OP_ME_L_GRID", "Grid"},
    {"STR_OP_ME_L_RELIEF", "Relief"},
    {"STR_OP_ME_L_FOREST", "Forest"},
    {"STR_OP_ME_L_ROUTES", "Routes"},
    {"STR_OP_ME_L_TRIGGERS", "Triggers"},
    {"STR_OP_ME_L_LABELS", "Labels"},
    {"STR_OP_ME_RULER", "Ruler"},
    {"STR_OP_ME_SHORTCUTS", "Double-click: place · Del: delete · Ctrl+Z: undo · R: rotate · F10: all keys"},
    // modal panels
    {"STR_OP_ME_CLOSE", "Close"},
    {"STR_OP_ME_CANCEL", "Cancel"},
    {"STR_OP_ME_ISSUES", "Mission check"},
    {"STR_OP_ME_COL_SIDE", "Side"},
    {"STR_OP_ME_COL_UNIT", "Unit"},
    {"STR_OP_ME_COL_DESC", "Description"},
    {"STR_OP_ME_COL_CTRL", "Control"},
    {"STR_OP_ME_NOSLOTS", "No playable units. Set a unit's control to Playable in its settings."},
    {"STR_OP_ME_BRIEFING", "Briefing"},
    {"STR_OP_ME_BRIEF_NAME", "Name"},
    {"STR_OP_ME_BRIEF_DESC", "Description"},
    {"STR_OP_ME_BRIEF_UNSAVED", "Save the mission first"},
    {"STR_OP_ME_BRIEF_NONE", "not written yet (Open creates it)"},
    {"STR_OP_ME_BRIEF_OPEN", "Open briefing.html"},
    {"STR_OP_ME_BRIEF_INTEL", "Intel..."},
    {"STR_OP_ME_BRIEF_HINT", "The briefing is the mission folder's briefing.html; name and description are in Intel."},
    {"STR_OP_ME_OBJ_TITLE", "Place an object"},
    {"STR_OP_ME_OBJ_CATS", "Categories"},
    {"STR_OP_ME_OBJ_PICK", "Object"},
    {"STR_OP_ME_OBJ_SET", "Settings"},
    {"STR_OP_ME_OBJ_NAME", "Name"},
    {"STR_OP_ME_OBJ_HEALTH", "Health"},
    {"STR_OP_ME_OBJ_HINT", "The object is saved as an empty vehicle of the mission."},
    {"STR_OP_ME_OBJ_PLACE", "Place"},
    {"STR_OP_ME_HELP", "Keys"},
    {"STR_OP_ME_FIND", "Find"},
    {"STR_OP_ME_FIND_HINT", "Name, class or text..."},
    // help window
    {"STR_OP_ME_HKS_MAP", "Map and tools"},
    {"STR_OP_ME_HKS_EDIT", "Selection and editing"},
    {"STR_OP_ME_HKS_VIEW", "View and panels"},
    {"STR_OP_ME_HKS_UNIT", "Unit window"},
    {"STR_OP_ME_HKS_SCRIPT", "Init editor"},
    {"STR_OP_ME_HKS_DIALOGS", "Waypoint and trigger windows"},
    {"STR_OP_ME_HKK_DBLCLICK", "Double-click"},
    {"STR_OP_ME_HKK_CLICK", "Click"},
    {"STR_OP_ME_HKK_DRAG", "Drag"},
    {"STR_OP_ME_HKK_WHEEL", "Wheel"},
    {"STR_OP_ME_HK_TOOLS", "Tools"},
    {"STR_OP_ME_HK_SIDES", "Side tab of the browser"},
    {"STR_OP_ME_HK_PLACE", "Place the picked item"},
    {"STR_OP_ME_HK_ROTPLACE", "Turn what you place"},
    {"STR_OP_ME_HK_FIND", "Find on the map"},
    {"STR_OP_ME_HK_PREVIEW", "Preview (from the cursor)"},
    {"STR_OP_ME_HK_SAVE", "Save"},
    {"STR_OP_ME_HK_ESC", "Drop the pick, close a panel"},
    {"STR_OP_ME_HK_SEL", "Select"},
    {"STR_OP_ME_HK_SELGRP", "Select the whole group"},
    {"STR_OP_ME_HK_BOX", "Box selection / move"},
    {"STR_OP_ME_HK_ALL", "Select all of the tool"},
    {"STR_OP_ME_HK_COPY", "Copy / paste"},
    {"STR_OP_ME_HK_DUP", "Duplicate"},
    {"STR_OP_ME_HK_DEL", "Delete"},
    {"STR_OP_ME_HK_UNDO", "Undo / redo"},
    {"STR_OP_ME_HK_ROT", "Turn the selection 15°"},
    {"STR_OP_ME_HK_ROTWHEEL", "Turn the selection 5°"},
    {"STR_OP_ME_HK_ROTDRAG", "Turn the selection freely"},
    {"STR_OP_ME_HK_HIDE", "Hide the interface"},
    {"STR_OP_ME_HK_PANELS", "Fold the side panels"},
    {"STR_OP_ME_HK_ZOOM", "Zoom"},
    {"STR_OP_ME_HK_HELP", "This help"},
    {"STR_OP_ME_HK_UW_TAB", "Next field"},
    {"STR_OP_ME_HK_UW_COPY", "Copy / paste the unit's settings"},
    {"STR_OP_ME_HK_UW_GROUP", "Apply to the group"},
    {"STR_OP_ME_HK_UW_SCRIPT", "Init editor"},
    {"STR_OP_ME_HK_OKCANCEL", "OK / Cancel"},
    {"STR_OP_ME_HK_SE_SUGGEST", "Suggest a command"},
    {"STR_OP_ME_HK_SE_ACCEPT", "Take the suggestion"},
    {"STR_OP_ME_HK_SE_FIND", "Find in the text"},
    {"STR_OP_ME_HK_SE_PASTE", "Paste"},
    {"STR_OP_ME_HK_SE_CLOSE", "Close the editor"},
    {"STR_OP_ME_HK_DW_FIELD", "Edit a field"},
    {"STR_OP_ME_HK_DW_LIST", "Scroll a list"},
    {nullptr, nullptr},
};

namespace
{
const std::unordered_map<std::string, const char*>& Builtin()
{
    static std::unordered_map<std::string, const char*> map = []
    {
        std::unordered_map<std::string, const char*> m;
        for (const Entry* t : {kScreenStrings, kUnitWindowStrings})
            for (const Entry* e = t; e->key; e++)
                m.emplace(e->key, e->text);
        return m;
    }();
    return map;
}
} // namespace

std::string Get(const char* key)
{
    if (!key || !*key)
        return std::string();
    RString s = LocalizeString(key);
    if (s.GetLength() > 0 && strcmp((const char*)s, key) != 0)
        return (const char*)s;
    const auto& m = Builtin();
    const auto it = m.find(key);
    return it != m.end() ? std::string(it->second) : std::string(key);
}

std::string Format(const char* key, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, key);
    vsnprintf(buf, sizeof(buf), Get(key).c_str(), ap);
    va_end(ap);
    return buf;
}
} // namespace Poseidon::EditorStrings
