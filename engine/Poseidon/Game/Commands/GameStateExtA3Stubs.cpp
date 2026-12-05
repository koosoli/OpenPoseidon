// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 3 script commands that have nothing to act on in this engine (--arma3 only).
//
// Arma 3's scripts call many commands for things CWA does not have: the user interface
// (ctrl*, lb*, tv*, displays), the Zeus curator, the Eden editor, inventory cosmetics
// (headgear, vests, goggles, weapon attachments, cargo), lights, particles, pylons, sling
// loading, statistics. Each is accepted here so the script around it keeps running, and
// gives what Arma 3 gives when there is nothing to report: nothing for a command that
// only acts, false for a question, an empty array for a list, nil for a value there is no
// stand-in for (scripts test it with isNil).
//
// Which commands, and whether each is nular, unary or binary, was read from how Arma 3's
// own scripts and missions use them (740 commands); the values are the neutral answers
// described above, a few made concrete (productVersion, getResolution, unitPos, ...). A getter whose answer a script
// computes with gives a value of the type Arma 3 gives ([] for a list, 0 for a number, "" for a text, objNull,
// controlNull ...); nil is left only where nothing stands in (Eden, the easing helpers). Each stub is rated in
// docs/verification/arma3-stub-bewertung.md (2026-11-18).
// Every entry is one line of SQF, run like the macro commands of GameStateExtA3.cpp.

#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Evaluator/ScriptDialect.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>

#include <Poseidon/Foundation/Logging/Logging.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <utility>
#include <vector>

namespace
{
struct Stub
{
    const char* name;
    char kind; // 'n' nular, 'u' unary, 'b' binary
    GameType retType;
    GameType left;
    GameType right;
    const char* code;
};

const Stub kStubs[] = {
    {"actionIDs", 'u', GameAny, 0, GameAny, "[]"},
    {"actionName", 'u', GameAny, 0, GameAny, "\"\""},
    {"activatedAddons", 'n', GameAny, 0, 0, "[]"},
    {"add3DENConnection", 'u', GameNothing, 0, GameAny, ""},
    {"add3DENEventHandler", 'u', GameAny, 0, GameAny, "0"},
    {"addCamShake", 'u', GameNothing, 0, GameAny, ""},
    {"addCuratorAddons", 'b', GameNothing, GameAny, GameAny, ""},
    {"addCuratorCameraArea", 'b', GameNothing, GameAny, GameAny, ""},
    {"addCuratorEditableObjects", 'b', GameNothing, GameAny, GameAny, ""},
    {"addCuratorEditingArea", 'b', GameNothing, GameAny, GameAny, ""},
    {"addCuratorPoints", 'b', GameNothing, GameAny, GameAny, ""},
    {"addForce", 'b', GameNothing, GameAny, GameAny, ""},
    {"addItemPool", 'u', GameNothing, 0, GameAny, ""},
    {"addMagazineTurret", 'b', GameNothing, GameAny, GameAny, ""},
    {"addOwnedMine", 'b', GameNothing, GameAny, GameAny, ""},
    {"addToRemainsCollector", 'u', GameNothing, 0, GameAny, ""},
    {"addTorque", 'b', GameNothing, GameAny, GameAny, ""},
    {"addWeaponTurret", 'b', GameNothing, GameAny, GameAny, ""},
    {"admin", 'u', GameAny, 0, GameAny, "0"},
    {"agent", 'u', GameAny, 0, GameAny, "_this"},
    {"agents", 'n', GameAny, 0, 0, "[]"},
    // nular in Arma 3 (objects, groups, triggers, systems, waypoints, markers, layers, comments); was unary (05.12.)
    {"all3DENEntities", 'n', GameAny, 0, 0, "[[],[],[],[],[],[],[],[]]"},
    {"allControls", 'u', GameAny, 0, GameAny, "[]"},
    {"allCurators", 'n', GameAny, 0, 0, "[]"},
    {"allDisplays", 'n', GameAny, 0, 0, "[]"},
    {"allMines", 'n', GameAny, 0, 0, "[]"},
    {"allowCrewInImmobile", 'b', GameAny, GameAny, GameAny, "[]"},
    {"allowCuratorLogicIgnoreAreas", 'b', GameAny, GameAny, GameAny, "[]"},
    {"allowSprint", 'b', GameAny, GameAny, GameAny, "[]"},
    {"allSimpleObjects", 'u', GameAny, 0, GameAny, "[]"},
    {"allSites", 'n', GameAny, 0, 0, "[]"},
    {"animationNames", 'u', GameAny, 0, GameAny, "[]"},
    {"assert", 'u', GameAny, 0, GameAny, "true"},
    {"assignCurator", 'b', GameNothing, GameAny, GameAny, ""},
    {"assignedTarget", 'u', GameAny, 0, GameAny, "objNull"},
    {"assignedTeam", 'u', GameAny, 0, GameAny, "\"MAIN\""},
    {"assignedVehicle", 'b', GameNothing, GameAny, GameAny, ""},
    {"berp", 'u', GameAny, 0, GameAny, "nil"},
    {"bounceIn", 'u', GameAny, 0, GameAny, "nil"},
    {"bounceInOut", 'u', GameAny, 0, GameAny, "nil"},
    {"bounceOut", 'u', GameAny, 0, GameAny, "nil"},
    {"briefingName", 'n', GameAny, 0, 0, "\"\""},
    {"calculatePlayerVisibilityByFriendly", 'u', GameAny, 0, GameAny, "nil"},
    // no extension is ever loaded: "" for a string call, the array form's [result, returnCode,
    // errorCode] as Arma 3 gives it for one that is missing (Contact's biext_* readers stop on it)
    {"callExtension", 'b', GameAny, GameAny, GameAny, "if (typeName (_this select 1) == 'ARRAY') then {['', 0, 0]} else {''}"},
    {"cameraEffectEnableHUD", 'u', GameAny, 0, GameAny, "nil"},
    {"camPrepareFocus", 'b', GameNothing, GameAny, GameAny, ""},
    {"canAdd", 'b', GameAny, GameAny, GameAny, "true"},
    {"cancelSimpleTaskDestination", 'u', GameAny, 0, GameAny, "false"},
    {"canVehicleCargo", 'b', GameAny, GameAny, GameAny, "false"},
    {"cbChecked", 'u', GameAny, 0, GameAny, "false"},
    {"cbSetChecked", 'b', GameNothing, GameAny, GameAny, ""},
    {"clamp", 'u', GameAny, 0, GameAny, "nil"},
    {"clear3DENInventory", 'u', GameNothing, 0, GameAny, ""},
    {"clearGroupIcons", 'u', GameNothing, 0, GameAny, ""},
    {"clearItemPool", 'n', GameNothing, 0, 0, ""},
    {"collect3DENHistory", 'u', GameNothing, 0, GameAny, ""},
    {"compileScript", 'u', GameAny, 0, GameAny, "nil"},
    {"confirmSensorTarget", 'b', GameNothing, GameAny, GameAny, ""},
    {"connectTerminalToUAV", 'b', GameNothing, GameAny, GameAny, ""},
    {"copyFromClipboard", 'n', GameAny, 0, 0, "\"\""},
    {"create3DENEntity", 'u', GameNothing, 0, GameAny, ""},
    {"createMissionDisplay", 'b', GameAny, GameAny, GameAny, "nil"},
    {"createMPCampaignDisplay", 'b', GameAny, GameAny, GameAny, "nil"},
    {"createSoundSource", 'u', GameAny, 0, GameAny, "objNull"},
    {"createTask", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctAddHeader", 'u', GameAny, 0, GameAny, "[-1,[]]"},
    {"ctAddRow", 'u', GameAny, 0, GameAny, "[-1,[]]"},
    {"ctClear", 'u', GameAny, 0, GameAny, "nil"},
    {"ctCurSel", 'u', GameAny, 0, GameAny, "-1"},
    {"ctData", 'b', GameAny, GameAny, GameAny, "\"\""},
    {"ctHeaderControls", 'b', GameAny, GameAny, GameAny, "[]"},
    {"ctrlAnimateModel", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlChecked", 'u', GameAny, 0, GameAny, "false"},
    {"ctrlFontHeight", 'u', GameAny, 0, GameAny, "0.04"},
    {"ctrlHTMLLoaded", 'u', GameAny, 0, GameAny, "false"},
    {"ctrlMapAnimClear", 'u', GameAny, 0, GameAny, "nil"},
    {"ctrlMapAnimDone", 'u', GameAny, 0, GameAny, "true"},
    {"ctrlMapCursor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlMapMouseOver", 'u', GameAny, 0, GameAny, "[]"},
    {"ctrlMapScreenToWorld", 'b', GameAny, GameAny, GameAny, "[0,0]"},
    {"ctrlMapWorldToScreen", 'b', GameAny, GameAny, GameAny, "[0.5,0.5]"},
    {"ctrlModelScale", 'u', GameAny, 0, GameAny, "1"},
    {"ctrlParentControlsGroup", 'u', GameAny, 0, GameAny, "controlNull"},
    {"ctrlRemoveAllEventHandlers", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetActiveColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetChecked", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetModel", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetModelDirAndUp", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetModelScale", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetPixelPrecision", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetTooltipColorBox", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetTooltipColorShade", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetTooltipColorText", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlSetURL", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctrlTextColor", 'u', GameAny, 0, GameAny, "[1,1,1,1]"},
    {"ctrlTextWidth", 'u', GameAny, 0, GameAny, "0.1"},
    {"ctrlURL", 'u', GameAny, 0, GameAny, "\"\""},
    {"ctRowCount", 'u', GameAny, 0, GameAny, "0"},
    {"ctSetData", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctSetValue", 'b', GameAny, GameAny, GameAny, "nil"},
    {"ctValue", 'b', GameAny, GameAny, GameAny, "0"},
    {"curatorAddons", 'u', GameAny, 0, GameAny, "[]"},
    {"curatorCamera", 'n', GameObject, 0, 0, "objNull"},
    {"curatorCameraArea", 'u', GameAny, 0, GameAny, "[]"},
    {"curatorCoef", 'b', GameAny, GameAny, GameAny, "0"},
    {"curatorEditableObjects", 'u', GameAny, 0, GameAny, "[]"},
    {"curatorEditingArea", 'u', GameAny, 0, GameAny, "[]"},
    {"curatorMouseOver", 'n', GameAny, 0, 0, "[\"\"]"},
    {"curatorPoints", 'u', GameAny, 0, GameAny, "0"},
    {"curatorRegisteredObjects", 'u', GameAny, 0, GameAny, "[[],[]]"},
    {"curatorSelected", 'n', GameAny, 0, 0, "[[],[],[],[]]"},
    {"current3DENOperation", 'u', GameAny, 0, GameAny, "nil"},
    {"currentNamespace", 'n', GameAny, 0, 0, "missionNamespace"},
    {"customWaypointPosition", 'u', GameAny, 0, GameAny, "[]"},
    {"decayGraphValues", 'u', GameAny, 0, GameAny, "nil"},
    {"delete3DENEntities", 'u', GameNothing, 0, GameAny, ""},
    {"deleteGroupWhenEmpty", 'b', GameNothing, GameAny, GameAny, ""},
    {"detectedMines", 'u', GameAny, 0, GameAny, "[]"},
    {"diag_activeSQFScripts", 'n', GameAny, 0, 0, "[]"},
    {"diag_codePerformance", 'u', GameAny, 0, GameAny, "[0,0]"},
    {"diag_fpsMin", 'n', GameAny, 0, 0, "50"},
    {"diag_list", 'u', GameAny, 0, GameAny, "[]"},
    {"diag_mergeConfigFile", 'u', GameAny, 0, GameAny, "nil"},
    {"difficulty", 'n', GameAny, 0, 0, "1"},
    {"difficulty", 'n', GameAny, 0, 0, "1"},
    {"difficultyEnabledRTD", 'n', GameAny, 0, 0, "false"},
    {"directSay", 'b', GameAny, GameAny, GameAny, "nil"},
    {"disableCollisionWith", 'b', GameNothing, GameAny, GameAny, ""},
    {"disableDebriefingStats", 'n', GameNothing, 0, 0, ""},
    {"disableMapIndicators", 'u', GameNothing, 0, GameAny, ""},
    {"disableNVGEquipment", 'b', GameNothing, GameAny, GameAny, ""},
    {"disableRemoteSensors", 'u', GameNothing, 0, GameAny, ""},
    {"disableTIEquipment", 'b', GameNothing, GameAny, GameAny, ""},
    {"disableUAVConnectability", 'b', GameNothing, GameAny, GameAny, ""},
    {"displayParent", 'u', GameAny, 0, GameAny, "displayNull"},
    {"displayRemoveAllEventHandlers", 'b', GameAny, GameAny, GameAny, "nil"},
    {"distributionRegion", 'n', GameAny, 0, 0, "0"},
    {"do3DENAction", 'u', GameNothing, 0, GameAny, ""},
    {"drawArrow", 'b', GameNothing, GameAny, GameAny, ""},
    {"drawEllipse", 'b', GameNothing, GameAny, GameAny, ""},
    {"drawIcon", 'b', GameNothing, GameAny, GameAny, ""},
    {"drawIcon3D", 'u', GameNothing, 0, GameAny, ""},
    {"drawLine", 'b', GameNothing, GameAny, GameAny, ""},
    {"drawLine3D", 'u', GameNothing, 0, GameAny, ""},
    {"drawPolygon", 'b', GameNothing, GameAny, GameAny, ""},
    {"drawRectangle", 'b', GameNothing, GameAny, GameAny, ""},
    {"drawTriangle", 'b', GameNothing, GameAny, GameAny, ""},
    {"easeIn", 'u', GameAny, 0, GameAny, "nil"},
    {"easeInOut", 'u', GameAny, 0, GameAny, "nil"},
    {"easeOut", 'u', GameAny, 0, GameAny, "nil"},
    {"enableAimPrecision", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableAutoStartUpRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableCamShake", 'u', GameNothing, 0, GameAny, ""},
    {"enableChannel", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableCollisionWith", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableDebriefingStats", 'u', GameNothing, 0, GameAny, ""},
    {"enableFatigue", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableGunLights", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableMimics", 'b', GameNothing, GameAny, GameAny, ""},
    {"enablePersonTurret", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableStressDamage", 'u', GameNothing, 0, GameAny, ""},
    {"enableUAVConnectability", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableUAVWaypoints", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableVehicleCargo", 'b', GameNothing, GameAny, GameAny, ""},
    {"enableWeaponDisassembly", 'b', GameNothing, GameAny, GameAny, ""},
    {"enginesRpmRTD", 'u', GameAny, 0, GameAny, "[0,0]"},
    {"expectedDestination", 'u', GameAny, 0, GameAny, "[[0,0,0],\"DoNotPlan\",false]"},
    {"face", 'u', GameAny, 0, GameAny, "\"\""},
    {"fadeRadio", 'b', GameNothing, GameAny, GameAny, ""},
    {"fadeSpeech", 'b', GameNothing, GameAny, GameAny, ""},
    {"finishMissionInit", 'n', GameAny, 0, 0, "nil"},
    {"flyInHeightASL", 'b', GameNothing, GameAny, GameAny, ""},
    {"forceFlagTexture", 'b', GameNothing, GameAny, GameAny, ""},
    {"forceFollowRoad", 'b', GameNothing, GameAny, GameAny, ""},
    {"forceRespawn", 'u', GameNothing, 0, GameAny, ""},
    {"forgetTarget", 'b', GameNothing, GameAny, GameAny, ""},
    {"formationPosition", 'u', GameAny, 0, GameAny, "[0,0,0]"},
    {"freeLook", 'n', GameAny, 0, 0, "false"},
    {"get3DENActionState", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENAttribute", 'b', GameAny, GameAny, GameAny, "nil"},
    {"get3DENCamera", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENConnections", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENEntity", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENEntityID", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENGrid", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENIconsVisible", 'n', GameAny, 0, 0, "nil"},
    {"get3DENLayerEntities", 'u', GameAny, 0, GameAny, "nil"},
    {"get3DENMissionAttribute", 'b', GameAny, GameAny, GameAny, "nil"},
    {"get3DENMouseOver", 'n', GameAny, 0, 0, "nil"},
    {"get3DENSelected", 'u', GameAny, 0, GameAny, "nil"},
    {"getAllOwnedMines", 'u', GameAny, 0, GameAny, "[]"},
    {"getAssetDLCInfo", 'u', GameAny, 0, GameAny, "nil"},
    {"getAssignedCuratorLogic", 'u', GameAny, 0, GameAny, "objNull"},
    {"getAssignedCuratorUnit", 'u', GameAny, 0, GameAny, "objNull"},
    {"getCenterOfMass", 'u', GameAny, 0, GameAny, "[0,0,0]"},
    {"getClientState", 'n', GameAny, 0, 0, "\"BRIEFING READ\""},
    {"getConnectedUAV", 'u', GameAny, 0, GameAny, "objNull"},
    {"getCustomSoundController", 'u', GameAny, 0, GameAny, "0"},
    {"getCustomSoundControllerCount", 'u', GameAny, 0, GameAny, "0"},
    {"getDLCAssetsUsage", 'n', GameAny, 0, 0, "[]"},
    {"getDLCAssetsUsageByName", 'u', GameAny, 0, GameAny, "[]"},
    // the official DLCs this install plays (Karts, Helicopters, Marksmen, Apex, Laws of War,
    // Jets, Malden, Tac-Ops, Tanks, Contact, Art of War): the owner has them all, and their
    // showcases ask before they start
    {"getDLCs", 'u', GameAny, 0, GameAny, "if (_this == 2) then {[]} else {[288520, 304380, 332350, 395180, 571710, 601670, 639600, 744950, 798390, 1021790, 1325500]}"},
    {"getFieldManualStartPage", 'u', GameAny, 0, GameAny, "[\"\",\"\",\"\"]"},
    {"getGraphValues", 'u', GameAny, 0, GameAny, "[]"},
    {"getMagazineCargo", 'u', GameAny, 0, GameAny, "[[],[]]"},
    {"getMissionDLCs", 'n', GameAny, 0, 0, "[]"},
    {"getModelInfo", 'u', GameAny, 0, GameAny, "[\"\",\"\",false,[0,0,0]]"},
    {"getMousePosition", 'n', GameAny, 0, 0, "[0.5,0.5]"},
    {"getMusicPlayedTime", 'n', GameAny, 0, 0, "0"},
    {"getObjectFOV", 'u', GameAny, 0, GameAny, "0.75"},
    {"getObjectMaterials", 'u', GameAny, 0, GameAny, "[]"},
    {"getObjectTextures", 'u', GameAny, 0, GameAny, "[]"},
    {"getObjectViewDistance", 'n', GameAny, 0, 0, "[1600,100]"},
    {"getPersonUsedDLCs", 'u', GameAny, 0, GameAny, "[]"},
    {"getPilotCameraRotation", 'u', GameAny, 0, GameAny, "[0,0]"},
    {"getPilotCameraTarget", 'u', GameAny, 0, GameAny, "[false,[0,0,0],objNull]"},
    {"getResolution", 'n', GameAny, 0, 0, "[1920,1080,1920,1080,1,0.55]"},
    {"getRotorBrakeRTD", 'u', GameAny, 0, GameAny, "0"},
    {"getStatValue", 'u', GameAny, 0, GameAny, "0"},
    {"getSubtitleOptions", 'n', GameAny, 0, 0, "[true,true,true]"},
    {"getTextWidth", 'b', GameAny, GameAny, GameAny, "0.1"},
    {"getTotalDLCUsageTime", 'n', GameAny, 0, 0, "0"},
    {"getUserMFDValue", 'u', GameAny, 0, GameAny, "[]"},
    {"getVehicleCargo", 'u', GameAny, 0, GameAny, "[]"},
    {"getVehicleTIPars", 'u', GameAny, 0, GameAny, "[0,0,0]"},
    {"getWeaponCargo", 'u', GameAny, 0, GameAny, "[[],[]]"},
    {"groupFromNetId", 'u', GameAny, 0, GameAny, "grpNull"},
    {"groupOwner", 'u', GameAny, 0, GameAny, "2"},
    {"groupSelectedUnits", 'u', GameAny, 0, GameAny, "[]"},
    {"hermite", 'u', GameAny, 0, GameAny, "nil"},
    {"hideSelection", 'b', GameNothing, GameAny, GameAny, ""},
    {"htmlLoad", 'b', GameAny, GameAny, GameAny, "-1"},
    {"HUDMovementLevels", 'n', GameAny, 0, 0, "[]"},
    {"image", 'u', GameAny, 0, GameAny, "_this"},
    {"infoPanel", 'u', GameAny, 0, GameAny, "[]"},
    {"inGameUISetEventHandler", 'u', GameNothing, 0, GameAny, ""},
    {"initAmbientLife", 'n', GameAny, 0, 0, "nil"},
    {"isAutoHoverOn", 'u', GameAny, 0, GameAny, "false"},
    {"isAutotest", 'n', GameAny, 0, 0, "false"},
    {"isDLCAvailable", 'u', GameAny, 0, GameAny, "_this in [288520, 304380, 332350, 395180, 571710, 601670, 639600, 744950, 798390, 1021790, 1325500]"},
    {"isGameFocused", 'n', GameAny, 0, 0, "false"},
    {"isInstructorFigureEnabled", 'n', GameAny, 0, 0, "false"},
    {"isManualFire", 'u', GameAny, 0, GameAny, "false"},
    {"isPiPEnabled", 'n', GameAny, 0, 0, "false"},
    {"isStreamFriendlyUIEnabled", 'n', GameAny, 0, 0, "false"},
    {"isStressDamageEnabled", 'n', GameAny, 0, 0, "false"},
    {"isTutHintsEnabled", 'n', GameAny, 0, 0, "false"},
    {"isUAVConnectable", 'u', GameAny, 0, GameAny, "false"}, // unary in Arma 3: isUAVConnectable [unit, uav, checkAll]
    {"isUAVConnected", 'u', GameAny, 0, GameAny, "false"},
    {"isUIContext", 'n', GameAny, 0, 0, "false"},
    {"isVehicleCargo", 'u', GameAny, 0, GameAny, "false"},
    {"isVehicleRadarOn", 'u', GameAny, 0, GameAny, "false"},
    {"landResult", 'u', GameAny, 0, GameAny, "\"Found\""},
    {"language", 'n', GameAny, 0, 0, "\"English\""},
    {"lbSetColorRight", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetPictureColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetPictureColorSelected", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetPictureRight", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetPictureRightColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetPictureRightColorSelected", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetSelectColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetText", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetTextRight", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSetTooltip", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lbSortByValue", 'u', GameAny, 0, GameAny, "nil"},
    {"lbTextRight", 'b', GameAny, GameAny, GameAny, "nil"},
    {"leaderboardDeInit", 'u', GameNothing, 0, GameAny, ""},
    {"leaderboardGetRows", 'u', GameNothing, 0, GameAny, ""},
    {"leaderboardInit", 'u', GameNothing, 0, GameAny, ""},
    {"leaderboardRequestRowsFriends", 'u', GameNothing, 0, GameAny, ""},
    {"leaderboardRequestRowsGlobal", 'u', GameNothing, 0, GameAny, ""},
    {"leaderboardRequestRowsGlobalAroundUser", 'u', GameNothing, 0, GameAny, ""},
    {"leaderboardState", 'u', GameAny, 0, GameAny, "-1"},
    {"libraryCredits", 'n', GameAny, 0, 0, "[]"},
    {"lnbDeleteRow", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lnbGetColumnsPosition", 'u', GameAny, 0, GameAny, "[]"},
    {"lnbSetPictureColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lnbSetPictureColorSelected", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lnbSetTooltip", 'b', GameAny, GameAny, GameAny, "nil"},
    {"lnbSort", 'b', GameAny, GameAny, GameAny, "nil"},
    {"loadGame", 'n', GameNothing, 0, 0, ""},
    {"lockCameraTo", 'b', GameNothing, GameAny, GameAny, ""},
    {"lockIdentity", 'u', GameBool, 0, GameAny, "true"},
    {"lockInventory", 'b', GameNothing, GameAny, GameAny, ""},
    {"magazineTurretAmmo", 'b', GameAny, GameAny, GameAny, "0"},
    {"markAsFinishedOnSteam", 'n', GameAny, 0, 0, "false"},
    {"menuData", 'b', GameAny, GameAny, GameAny, "\"\""},
    {"menuHover", 'u', GameAny, 0, GameAny, "-1"},
    {"menuShortcutText", 'b', GameAny, GameAny, GameAny, "\"\""},
    {"menuSize", 'b', GameAny, GameAny, GameAny, "0"},
    {"modParams", 'u', GameAny, 0, GameAny, "[]"},
    {"move3DENCamera", 'u', GameNothing, 0, GameAny, ""},
    {"moveTo", 'b', GameNothing, GameAny, GameAny, ""},
    {"moveToCompleted", 'u', GameAny, 0, GameAny, "true"},
    {"nearTargets", 'b', GameAny, GameAny, GameAny, "[]"},
    {"objectCurators", 'u', GameAny, 0, GameAny, "[]"},
    {"onCommandModeChanged", 'u', GameAny, 0, GameAny, "nil"},
    {"onEachFrame", 'u', GameAny, 0, GameAny, "if (!isNil 'op_onEachFrameId') then {removeMissionEventHandler ['EachFrame', op_onEachFrameId]}; op_onEachFrameId = addMissionEventHandler ['EachFrame', _this]"},
    {"onGroupIconClick", 'u', GameAny, 0, GameAny, "nil"},
    {"onGroupIconOverEnter", 'u', GameAny, 0, GameAny, "nil"},
    {"onGroupIconOverLeave", 'u', GameAny, 0, GameAny, "nil"},
    {"onHCGroupSelectionChanged", 'u', GameAny, 0, GameAny, "nil"},
    {"onTeamSwitch", 'u', GameAny, 0, GameAny, "nil"},
    {"openCuratorInterface", 'n', GameNothing, 0, 0, ""},
    {"openDLCPage", 'u', GameNothing, 0, GameAny, ""},
    {"openDSInterface", 'n', GameNothing, 0, 0, ""},
    {"openSteamApp", 'u', GameNothing, 0, GameAny, ""},
    {"openYoutubeVideo", 'u', GameNothing, 0, GameAny, ""},
    {"pitch", 'u', GameAny, 0, GameAny, "1"},
    {"playerRespawnTime", 'n', GameAny, 0, 0, "-1"},
    {"playMission", 'u', GameNothing, 0, GameAny, ""},
    {"playScriptedMission", 'u', GameNothing, 0, GameAny, ""},
    {"posScreenToWorld", 'b', GameAny, GameAny, GameAny, "[0,0]"},
    {"posWorldToScreen", 'b', GameAny, GameAny, GameAny, "[0.5,0.5]"},
    {"ppEffectEnabled", 'u', GameAny, 0, GameAny, "false"},
    {"ppEffectForceInNVG", 'b', GameAny, GameAny, GameAny, "nil"},
    {"preloadTitleRsc", 'u', GameAny, 0, GameAny, "true"},
    {"processDiaryLink", 'u', GameAny, 0, GameAny, "nil"},
    {"productVersion", 'n', GameAny, 0, 0, "[\"Arma 3\",\"Arma3\",220,151187,\"Stable\",false,\"Windows\",\"x64\"]"},
    {"profileName", 'n', GameString, 0, 0, "\"Player\""},
    {"profileNameSteam", 'n', GameAny, 0, 0, "\"Player\""},
    {"progressPosition", 'u', GameAny, 0, GameAny, "0"},
    {"publicVariableClient", 'b', GameNothing, GameAny, GameAny, ""},
    {"publicVariableServer", 'u', GameNothing, 0, GameAny, ""},
    {"quinticIn", 'u', GameAny, 0, GameAny, "nil"},
    {"quinticInOut", 'u', GameAny, 0, GameAny, "nil"},
    {"quinticOut", 'u', GameAny, 0, GameAny, "nil"},
    {"radioChannelAdd", 'b', GameNothing, GameAny, GameAny, ""},
    {"radioChannelCreate", 'u', GameAny, 0, GameAny, "0"},
    {"radioChannelRemove", 'b', GameNothing, GameAny, GameAny, ""},
    {"radioChannelSetCallSign", 'b', GameNothing, GameAny, GameAny, ""},
    {"radioVolume", 'n', GameAny, 0, 0, "1"},
    {"rectangular", 'u', GameAny, 0, GameAny, "nil"},
    {"remoteControl", 'b', GameAny, GameAny, GameAny, "nil"},
    {"remove3DENEventHandler", 'u', GameNothing, 0, GameAny, ""},
    {"removeAllCuratorAddons", 'u', GameNothing, 0, GameAny, ""},
    {"removeAllItems", 'u', GameNothing, 0, GameAny, ""},
    {"removeAllOwnedMines", 'u', GameNothing, 0, GameAny, ""},
    {"removeAllPrimaryWeaponItems", 'u', GameNothing, 0, GameObject,
     "private _u = _this; {_u removePrimaryWeaponItem _x} forEach ((primaryWeaponItems _u) - [''])"},
    {"removeCuratorAddons", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeCuratorCameraArea", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeCuratorEditableObjects", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeCuratorEditingArea", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeFromRemainsCollector", 'u', GameNothing, 0, GameAny, ""},
    {"removeGroupIcon", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeMagazinesTurret", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeMagazineTurret", 'b', GameNothing, GameAny, GameAny, ""},
    {"removeWeaponTurret", 'b', GameNothing, GameAny, GameAny, ""},
    {"reportRemoteTarget", 'b', GameNothing, GameAny, GameAny, ""},
    {"resetCamShake", 'n', GameNothing, 0, 0, ""},
    {"resetSubgroupDirection", 'u', GameNothing, 0, GameAny, ""},
    {"revealMine", 'b', GameNothing, GameAny, GameAny, ""},
    {"rotorsRpmRTD", 'u', GameAny, 0, GameAny, "[]"},
    {"runInitScript", 'n', GameAny, 0, 0, "nil"},
    {"save3DENInventory", 'u', GameNothing, 0, GameAny, ""},
    {"saveProfileNamespace", 'n', GameNothing, 0, 0, ""},
    {"screenshot", 'u', GameAny, 0, GameAny, "nil"},
    {"selectionNames", 'u', GameAny, 0, GameAny, "[]"},
    {"selectNoPlayer", 'n', GameNothing, 0, 0, ""},
    {"serverName", 'n', GameAny, 0, 0, "\"\""},
    {"set3DENAttribute", 'b', GameNothing, GameAny, GameAny, ""},
    {"set3DENAttributes", 'u', GameNothing, 0, GameAny, ""},
    {"set3DENGrid", 'u', GameNothing, 0, GameAny, ""},
    {"set3DENIconsVisible", 'u', GameNothing, 0, GameAny, ""},
    {"set3DENLayer", 'b', GameNothing, GameAny, GameAny, ""},
    {"set3DENLinesVisible", 'u', GameNothing, 0, GameAny, ""},
    {"set3DENMissionAttribute", 'b', GameNothing, GameAny, GameAny, ""},
    {"set3DENModelsVisible", 'u', GameNothing, 0, GameAny, ""},
    {"set3DENSelected", 'u', GameNothing, 0, GameAny, ""},
    {"setAirplaneThrottle", 'b', GameNothing, GameAny, GameAny, ""},
    {"setAnimSpeedCoef", 'b', GameNothing, GameAny, GameAny, ""},
    {"setApertureNew", 'u', GameNothing, 0, GameAny, ""},
    {"setAPURTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setAutonomous", 'b', GameNothing, GameAny, GameAny, ""},
    {"setBatteryRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setBleedingRemaining", 'b', GameNothing, GameAny, GameAny, ""},
    {"setCollisionLight", 'b', GameNothing, GameAny, GameAny, ""},
    {"setConvoySeparation", 'b', GameNothing, GameAny, GameAny, ""},
    {"setCuratorCameraAreaCeiling", 'b', GameNothing, GameAny, GameAny, ""},
    {"setCuratorCoef", 'b', GameNothing, GameAny, GameAny, ""},
    {"setCuratorEditingAreaType", 'b', GameNothing, GameAny, GameAny, ""},
    {"setCustomAimCoef", 'b', GameNothing, GameAny, GameAny, ""},
    {"setCustomMissionData", 'u', GameNothing, 0, GameAny, ""},
    {"setCustomSoundController", 'u', GameNothing, 0, GameAny, ""},
    {"setCustomWeightRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setDriveOnPath", 'b', GameNothing, GameAny, GameAny, ""},
    {"setEngineRPMRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setFeatureType", 'b', GameNothing, GameAny, GameAny, ""},
    {"setGroupIcon", 'b', GameNothing, GameAny, GameAny, ""},
    {"setGroupIconsSelectable", 'u', GameNothing, 0, GameAny, ""},
    {"setGroupOwner", 'b', GameNothing, GameAny, GameAny, ""},
    {"setGusts", 'b', GameNothing, GameAny, GameAny, ""},
    {"setHUDMovementLevels", 'u', GameNothing, 0, GameAny, ""},
    {"setInfoPanel", 'b', GameNothing, GameAny, GameAny, ""},
    {"setInfoPanel", 'u', GameNothing, 0, GameAny, ""},
    {"setLightFlareMaxDistance", 'b', GameNothing, GameAny, GameAny, ""},
    {"setLightFlareSize", 'b', GameNothing, GameAny, GameAny, ""},
    {"setLightnings", 'b', GameNothing, GameAny, GameAny, ""},
    {"setLightUseFlare", 'b', GameNothing, GameAny, GameAny, ""},
    {"setMagazineTurretAmmo", 'b', GameNothing, GameAny, GameAny, ""},
    {"setMass", 'b', GameNothing, GameAny, GameAny, ""},
    {"setMissileTarget", 'b', GameNothing, GameAny, GameAny, ""},
    {"setMissileTargetPos", 'b', GameNothing, GameAny, GameAny, ""},
    {"setMousePosition", 'u', GameNothing, 0, GameAny, ""},
    {"setNameSound", 'b', GameNothing, GameAny, GameAny, ""},
    {"setObjectScale", 'b', GameNothing, GameAny, GameAny, ""},
    {"setObjectViewDistance", 'u', GameNothing, 0, GameAny, ""},
    {"setOwner", 'b', GameNothing, GameAny, GameAny, ""},
    {"setParticleClass", 'b', GameNothing, GameAny, GameAny, ""},
    {"setParticleFire", 'b', GameNothing, GameAny, GameAny, ""},
    {"setPilotLight", 'b', GameNothing, GameAny, GameAny, ""},
    {"setPiPEffect", 'b', GameNothing, GameAny, GameAny, ""},
    {"setPlateNumber", 'b', GameNothing, GameAny, GameAny, ""},
    {"setPlayerRespawnTime", 'u', GameNothing, 0, GameAny, ""},
    {"setRandomLip", 'b', GameNothing, GameAny, GameAny, ""},
    {"setRotorBrakeRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setShadowDistance", 'u', GameNothing, 0, GameAny, ""},
    {"setShotParents", 'b', GameNothing, GameAny, GameAny, ""},
    {"setSimpleTaskAlwaysVisible", 'b', GameNothing, GameAny, GameAny, ""},
    {"setSimpleTaskCustomData", 'b', GameNothing, GameAny, GameAny, ""},
    {"setSimpleTaskTarget", 'b', GameNothing, GameAny, GameAny, ""},
    {"setSpeech", 'b', GameNothing, GameAny, GameAny, ""},
    {"setStarterRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setStatValue", 'u', GameNothing, 0, GameAny, ""},
    {"setTargetAge", 'b', GameNothing, GameAny, GameAny, ""},
    {"setThrottleRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setTimeMultiplier", 'u', GameNothing, 0, GameAny, ""},
    {"setUnconscious", 'b', GameNothing, GameAny, GameAny, ""},
    {"setUnloadInCombat", 'b', GameNothing, GameAny, GameAny, ""},
    {"setUserMFDValue", 'b', GameNothing, GameAny, GameAny, ""},
    {"setVehicleCargo", 'b', GameNothing, GameAny, GameAny, ""},
    {"setVehicleRadar", 'b', GameNothing, GameAny, GameAny, ""},
    {"setVehicleReceiveRemoteTargets", 'b', GameNothing, GameAny, GameAny, ""},
    {"setVehicleReportOwnPosition", 'b', GameNothing, GameAny, GameAny, ""},
    {"setVehicleReportRemoteTargets", 'b', GameNothing, GameAny, GameAny, ""},
    {"setWantedRPMRTD", 'b', GameNothing, GameAny, GameAny, ""},
    {"setWaves", 'b', GameNothing, GameAny, GameAny, ""},
    {"setWaypointLoiterRadius", 'b', GameNothing, GameAny, GameAny, ""},
    {"setWaypointLoiterType", 'b', GameNothing, GameAny, GameAny, ""},
    {"setWaypointVisible", 'b', GameNothing, GameAny, GameAny, ""},
    {"setWeaponReloadingTime", 'b', GameNothing, GameAny, GameAny, ""},
    {"showChat", 'u', GameNothing, 0, GameAny, ""},
    {"showCuratorCompass", 'u', GameNothing, 0, GameAny, ""},
    {"shownChat", 'n', GameAny, 0, 0, "true"},
    {"shownCuratorCompass", 'n', GameAny, 0, 0, "false"},
    {"shownHUD", 'n', GameAny, 0, 0, "[true,true,true,true,true,true,true,true]"},
    {"showScoretable", 'u', GameNothing, 0, GameAny, ""},
    {"sideAmbientLife", 'n', GameAny, 0, 0, "civilian"},
    {"sideEmpty", 'n', GameAny, 0, 0, "sideUnknown"},
    {"simulWeatherSync", 'n', GameAny, 0, 0, "nil"},
    {"speaker", 'u', GameAny, 0, GameAny, "\"\""},
    {"speechVolume", 'n', GameAny, 0, 0, "1"},
    {"squadParams", 'u', GameAny, 0, GameAny, "[]"},
    {"stopEngineRTD", 'u', GameAny, 0, GameAny, "nil"},
    {"string", 'u', GameAny, 0, GameAny, "nil"},
    {"supportInfo", 'u', GameAny, 0, GameAny, "[]"},
    {"surfaceType", 'u', GameAny, 0, GameAny, "\"#GdtGrass\""},
    {"swimInDepth", 'b', GameAny, GameAny, GameAny, "nil"},
    {"systemOfUnits", 'n', GameAny, 0, 0, "0"},
    {"taskNull", 'n', GameAny, 0, 0, "\"::TASK::-1\""},
    {"teamMemberNull", 'n', GameAny, 0, 0, "objNull"},
    {"throttleRTD", 'u', GameAny, 0, GameAny, "0"},
    {"timeMultiplier", 'n', GameAny, 0, 0, "1"},
    {"triggerActivation", 'u', GameAny, 0, GameAny, "[\"NONE\",\"PRESENT\",false]"},
    {"triggerText", 'u', GameAny, 0, GameAny, "\"\""},
    {"turretLocal", 'b', GameAny, GameAny, GameAny, "true"},
    {"turretOwner", 'b', GameAny, GameAny, GameAny, "0"},
    {"turretUnit", 'b', GameAny, GameAny, GameAny, "objNull"},
    {"tvAdd", 'b', GameAny, GameAny, GameAny, "0"},
    {"tvClear", 'u', GameAny, 0, GameAny, "nil"},
    {"tvCollapse", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvCount", 'b', GameAny, GameAny, GameAny, "0"},
    {"tvCurSel", 'u', GameAny, 0, GameAny, "[]"},
    {"tvData", 'b', GameAny, GameAny, GameAny, "\"\""},
    {"tvDelete", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvExpand", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetCurSel", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetData", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetPicture", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetPictureColor", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetPictureColorDisabled", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetPictureColorSelected", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetPictureRight", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetText", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetTooltip", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSetValue", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSort", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvSortByValue", 'b', GameAny, GameAny, GameAny, "nil"},
    {"tvText", 'b', GameAny, GameAny, GameAny, "\"\""},
    {"tvValue", 'b', GameAny, GameAny, GameAny, "0"},
    {"unassignCurator", 'u', GameNothing, 0, GameAny, ""},
    {"unassignTeam", 'u', GameNothing, 0, GameAny, ""},
    {"unitAddons", 'u', GameAny, 0, GameAny, "[]"},
    {"vehicleReceiveRemoteTargets", 'u', GameAny, 0, GameAny, "false"},
    {"vehicleReportOwnPosition", 'u', GameAny, 0, GameAny, "false"},
    {"vehicleReportRemoteTargets", 'u', GameAny, 0, GameAny, "false"},
    {"visibleScoretable", 'n', GameAny, 0, 0, "false"},
    {"visibleWatch", 'n', GameAny, 0, 0, "false"},
    {"waypointAttachedVehicle", 'u', GameObject, 0, GameArray, "objNull"},
    {"waypointCompletionRadius", 'u', GameAny, 0, GameAny, "0"},
    {"waypointShow", 'u', GameAny, 0, GameAny, "\"UNCHANGED\""},
    {"waypointVisible", 'u', GameAny, 0, GameAny, "nil"},
    {"weaponLowered", 'u', GameAny, 0, GameAny, "false"},
    {"weightRTD", 'u', GameAny, 0, GameAny, "[]"},
};

// How often each stub ran: the test census lists the busiest, which says which commands
// the missions lean on that still do nothing here.
constexpr size_t kStubCount = sizeof(kStubs) / sizeof(kStubs[0]);
std::atomic<int> g_stubHits[kStubCount];

template <size_t I>
GameValue StubNular(const GameState* state)
{
    g_stubHits[I]++;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kStubs[I].code);
    state->EndContext();
    return r;
}

template <size_t I>
GameValue StubUnary(const GameState* state, GameValuePar oper1)
{
    g_stubHits[I]++;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    state->VarSetLocal("_this", oper1, false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kStubs[I].code);
    state->EndContext();
    return r;
}

template <size_t I>
GameValue StubBinary(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    g_stubHits[I]++;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    GameArrayType args;
    args.Add(oper1);
    args.Add(oper2);
    state->VarSetLocal("_this", GameValue(args), false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kStubs[I].code);
    state->EndContext();
    return r;
}

// One function per entry (each knows its code by its index), collected without a fold
// expression: 740 entries are more than a compiler nests.
template <size_t... I>
void RegisterStubs(std::index_sequence<I...>)
{
    static const ProcNular nulars[] = {&StubNular<I>...};
    static const ProcUnary unaries[] = {&StubUnary<I>...};
    static const ProcBinary binaries[] = {&StubBinary<I>...};
    for (size_t i = 0; i < sizeof...(I); i++)
    {
        const Stub& s = kStubs[i];
        if (s.kind == 'n')
            GGameState.NewNularOp(GameNular(s.retType, s.name, nulars[i]));
        else if (s.kind == 'u')
            GGameState.NewFunction(GameFunction(s.retType, s.name, unaries[i], s.right));
        else
            GGameState.NewOperator(GameOperator(s.retType, s.name, function, binaries[i], s.left, s.right));
    }
}
} // namespace

// Registered with the other Arma 3 commands (Arma3RegisterScriptCommands, --arma3 only).
void RegisterArma3Stubs()
{
    RegisterStubs(std::make_index_sequence<sizeof(kStubs) / sizeof(kStubs[0])>{});
}

// Test census (--arma3-test-seconds): the stub commands the mission called, busiest first.
void LogArma3StubCensus()
{
    std::vector<std::pair<int, size_t>> hits;
    for (size_t i = 0; i < kStubCount; i++)
        if (const int n = g_stubHits[i].load(); n > 0)
            hits.emplace_back(n, i);
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string line;
    for (size_t k = 0; k < hits.size() && k < 30; k++)
        line += std::string(k ? ", " : "") + kStubs[hits[k].second].name + " " + std::to_string(hits[k].first);
    LOG_INFO(Script, "Arma 3: stub census {} of {} stub commands called: {}", hits.size(), kStubCount, line);
    // The whole list, for the Arma 3 audit's stub inventory (the line above keeps its 30 for the old readers).
    std::string all;
    for (size_t k = 0; k < hits.size(); k++)
        all += std::string(k ? ", " : "") + kStubs[hits[k].second].name + " " + std::to_string(hits[k].first);
    LOG_INFO(Script, "Arma 3: stub census all: {}", all);
}
