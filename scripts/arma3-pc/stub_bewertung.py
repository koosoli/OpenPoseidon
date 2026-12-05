# Writes docs/verification/arma3-stub-bewertung.md: every Arma 3 stub (GameStateExtA3Stubs.cpp) rated "is the neutral
# answer right for the situation?" -- category rules plus hand ratings (OVR), the commands fixed (FIX_NOW,
# FIX_EARLIER) and the audit's mission counts (luecken_stubs.csv).
# Usage: python3 -I scripts/arma3-pc/stub_bewertung.py <repo root> > docs/verification/arma3-stub-bewertung.md
import re, csv, sys
root = sys.argv[1]
s = open(root + '/engine/Poseidon/Game/Commands/GameStateExtA3Stubs.cpp').read()
cur = {}
for m in re.finditer(r'^    \{"(\w+)", \'(\w)\', [^,]+, [^,]+, [^,]+, (.*)\},\s*$', s, re.M):
    cur.setdefault(m.group(1), (m.group(2), m.group(3)))
for m in re.finditer(r'^    \{"(\w+)", \'(\w)\', ', s, re.M):
    cur.setdefault(m.group(1), (m.group(2), '(Code)'))
rows = {r['stub']: r for r in csv.DictReader(open(root + '/docs/verification/arma3-audit-20261111/luecken_stubs.csv'))}
shadowed = set('''assignedTarget assignedVehicle camPrepareFocus clearGroupIcons compileScript createSoundSource ctrlMapCursor
ctrlMapScreenToWorld ctrlMapWorldToScreen ctrlRemoveAllEventHandlers displayRemoveAllEventHandlers enableWeaponDisassembly
expectedDestination getMagazineCargo getWeaponCargo moveTo moveToCompleted nearTargets posScreenToWorld posWorldToScreen
removeAllItems removeGroupIcon setGroupIcon setUnconscious setWaypointVisible supportInfo triggerActivation triggerText
turretUnit waypointVisible'''.split())

FIX_EARLIER = {
 'addMusicEventHandler': 'Musik-Ereignisse, 3043307d (13.11.)', 'removeMusicEventHandler': 'Musik-Ereignisse, 3043307d (13.11.)',
 'removeAllMusicEventHandlers': 'Musik-Ereignisse, 3043307d (13.11.)', 'removeAllPrimaryWeaponItems': 'vor diesem Lauf',
 'commandArtilleryFire': 'Mörser, 75553947/3dd5851f', 'doArtilleryFire': 'Mörser, 75553947/3dd5851f',
 'getArtilleryAmmo': 'Mörser, 75553947/15b37390', 'getArtilleryETA': 'Flugzeit des Bogens, 3dd5851f',
 'inRangeOfArtillery': 'Reichweite des Bogens, 3dd5851f', 'isBurning': 'Feuerstelle brennt; Menschen/Fahrzeuge brennen hier nicht, ba792f14',
 'forceWeatherChange': 'vorgemerktes Wetter sofort, ba792f14', 'setSimpleTaskType': 'Typ bei der Aufgabe, ba792f14',
 'taskType': 'Typ bei der Aufgabe, ba792f14', 'getEnvSoundController': 'rain/night/sea/windy/Höhen, ba792f14',
 'sunOrMoon': '1 - Nachtwirkung des Sonnenlichts, ba792f14', 'everyBackpack': 'aus everyContainer, ba792f14',
 'firstBackpack': 'aus everyContainer, ba792f14',
}
FIX_NOW = {
 'windDir': 'aus dem Wind der Engine', 'windStr': 'Windstärke aus dem Wind der Engine (10 m/s = 1)', 'fogParams': '[fog, 0, 0]',
 'moonPhase': 'beleuchteter Anteil des Mondes heute Nacht', 'formationLeader': 'Gruppenführer', 'eyeDirection': 'Blickrichtung = vectorDir',
 'unitAimPositionVisual': 'aimPos', 'isAbleToBreathe': 'false nur mit Augen unter dem Meer (war immer false)',
 'getBleedingRemaining': '0 (kein Bluten in der Engine; war nil)', 'currentCommand': '"" (war nil)', 'nameSound': '"" (war nil)',
 'missileTarget': 'objNull (war nil)', 'configOf': 'Konfigurationspfad der Klasse', 'isLightOn': 'Straßenlampe an oder Automatik bei Nacht',
 'setUnitTrait': 'gespeichert', 'getUnitTrait': 'gesetzt, sonst aus der Soldatenklasse (attendant, engineer, ...)',
 'addScoreSide': 'Punkte je Seite gespeichert', 'scoreSide': 'gespeicherte Punkte', 'getPlayerScores': '[0,0,0,0,0, score]',
 'weaponsItems': 'Waffen mit Aufsätzen (war [] = keine Waffen)', 'weaponsItemsCargo': 'aus der Waffenladung',
 'magazinesAmmoCargo': 'aus der Magazinladung', 'weaponsTurret': 'Waffen des CWA-Trägers für [0]/[-1]',
 'magazinesTurret': 'Magazine des CWA-Trägers für [0]/[-1]', 'currentWeaponTurret': 'currentWeapon für [0]/[-1]',
 'magazinesAllTurrets': 'Magazine mit Turm [0]', 'setPylonLoadout': 'Belegung gespeichert und lesbar (keine Pylonen-Waffensimulation)',
 'setAmmoOnPylon': 'Munition je Pylon gespeichert', 'getPylonMagazines': 'gespeicherte/konfigurierte Belegung',
 'getAllPylonsInfo': 'gespeicherte/konfigurierte Belegung', 'matrixMultiply': 'echte Matrixmultiplikation (war nil)',
 'getShotParents': '[Schütze, Abzug]', 'attachedTo': 'aus attachTo', 'attachedObjects': 'aus attachTo',
 'allVariables': 'Variablen von Objekt/Gruppe/uiNamespace', 'allTurrets': 'Turmpfade aus der Arma-3-Konfiguration',
 'unitIsUAV': 'isUav der Klasse', 'forceWeaponFire': 'fire [Mündung, Modus]', 'setVehicleAmmoDef': 'setVehicleAmmo',
 'selectWeaponTurret': 'selectWeapon', 'addWeaponItem': 'Aufsatz an die passende Waffe', 'addWeaponWithAttachmentsCargo': 'addWeaponCargo (ohne Aufsätze)',
 'lockedDriver': 'locked >= 2 (war Rückgabe nichts)', 'lockedCargo': 'locked >= 2 (war Rückgabe nichts)', 'lockedTurret': 'locked >= 2 (war Rückgabe nichts)',
 'unitTurret': '[0] Schütze, [-1] Fahrer (war Rückgabe nichts)', 'assignAsTurret': 'assignAsGunner', 'commandGetOut': 'doGetOut',
 'doSuppressiveFire': 'doFire auf ein Ziel-Objekt', 'setPosASLW': 'setPosASL', 'commandChat': 'groupChat', 'commandRadio': 'groupRadio',
 'customChat': 'globalChat', 'customRadio': 'groupRadio',
 'triggerStatements': 'aus dem Auslöser (Bedingung, Aktivierung, Deaktivierung)', 'triggerTimeout': 'aus dem Auslöser (min, mittel, max, unterbrechbar)',
 'setDiaryRecordText': 'Tagebuch-Eintrag über seine Kennung umschreiben',
 'setWindDir': 'Windrichtung der Mission (WindModel-Bedingungen); sofort, ohne Übergangszeit', 'setWindStr': 'mittlere Windstärke (1 = 10 m/s); sofort, ohne Übergangszeit',
 'setWindForce': 'wie setWindStr (Böen nicht getrennt)',
 'ctrlIDD': 'IDD der Anzeige (Anzeigen sind hier nach IDD nummeriert; Ersatzanzeigen -1)',
 'diarySubjectExists': 'createDiarySubject merkt sich das Thema; auch Themen mit Einträgen und "Diary"', 'removeDiaryRecord': 'Tagebuch-Eintrag über seine Kennung entfernen', 'taskNull': 'isNull taskNull ist jetzt true (war false: Skripte hielten die Null-Aufgabe für eine echte)',
}
TYPED = set('''selectionNames agents agent actionIDs activatedAddons admin assert assignedTeam ctrlFontHeight ctrlTextColor ctrlModelScale ctrlURL
ctrlHTMLLoaded ctrlParentControlsGroup ctCurSel ctRowCount ctValue ctData ctHeaderControls ctAddRow ctAddHeader tvValue lnbGetColumnsPosition
menuData menuHover menuShortcutText menuSize getTextWidth displayParent diag_activeSQFScripts diag_codePerformance diag_list distributionRegion
getAllOwnedMines getCustomSoundControllerCount getDLCAssetsUsageByName getFieldManualStartPage getGraphValues getObjectFOV getObjectMaterials
getPersonUsedDLCs getPilotCameraTarget getRotorBrakeRTD rotorsRpmRTD weightRTD getUserMFDValue getVehicleTIPars groupFromNetId groupOwner
HUDMovementLevels infoPanel libraryCredits markAsFinishedOnSteam pitch preloadTitleRsc ropeAttachedObjects ropeAttachedTo systemOfUnits
turretLocal turretOwner vehicleReceiveRemoteTargets vehicleReportOwnPosition vehicleReportRemoteTargets waypointShow getCenterOfMass getModelInfo
curatorCameraArea curatorMouseOver curatorRegisteredObjects curatorSelected shownChat shownCuratorCompass'''.split())

OVR = {
 'saveProfileNamespace': ('MP/Profil', 'nur ohne', 'Profil über Spielneustarts: profileNamespace lebt hier nur im Speicher; wohin es gespeichert wird, ist eine Entscheidung des Eigentümers.'),
 'sideEmpty': ('Seiten', 'nur ohne', 'Unterscheidung leer/unbekannt: die Engine kennt keine eigene Seite EMPTY; eine neue Seite ändert KI-Kern (Entscheidung).'),
 'sideAmbientLife': ('Seiten', 'nur ohne', 'eigene Seite der Tiere: hier civilian, Vergleiche mit civilian treffen auch Tiere.'),
 'onTeamSwitch': ('Infanterie', 'ja', 'Teamwechsel gibt es nicht; der Handler würde nie ausgelöst.'),
 'getConnectedUAV': ('Luft/Drohnen', 'nur ohne', 'Drohnensteuerung: kein UAV-Terminal, objNull ist die Antwort ohne verbundene Drohne.'),
 'getAssignedCuratorUnit': ('Zeus', 'nur ohne', 'Zeus: kein Kurator-Modul.'),
 'setMass': ('Fahrzeuge', 'nur ohne', 'Masseänderung: der CWA-Träger behält seine Masse.'),
 'radioChannelCreate': ('Ton/Funk', 'nur ohne', 'eigene Funkkanäle (Mehrspieler).'),
 'callExtension': ('sonstige', 'ja', 'Es wird nie eine Erweiterung geladen; Antwort wie bei fehlender DLL.'),
 'language': ('sonstige', 'ja', 'Englisch, wie der übrige Text.'),
 'disableCollisionWith': ('Fahrzeuge', 'nur ohne', 'Kollisionsausnahmen zwischen zwei Objekten (Physik-Kern).'),
 'getResolution': ('Oberfläche', 'ja', 'feste Werte reichen für die Layout-Rechnung der Skripte.'),
 'currentNamespace': ('sonstige', 'ja', 'Skripte laufen im missionNamespace.'),
 'teamMemberNull': ('sonstige', 'ja', 'Teammitglieder sind hier Einheiten; objNull ist ihr Null-Wert.'),
 'waypointCompletionRadius': ('KI', 'nur ohne', 'eigener Abschlussradius eines Wegpunkts.'),
 'setTimeMultiplier': ('Welt/Wetter', 'nur ohne', 'Zeitraffer der Tageszeit (setAccTime beschleunigt die ganze Simulation, nicht dasselbe).'),
 'timeMultiplier': ('Welt/Wetter', 'nur ohne', 'Zeitraffer der Tageszeit.'),
 'setGusts': ('Welt/Wetter', 'nur ohne', 'Böen per Skript.'),
 'setWaves': ('Welt/Wetter', 'nur ohne', 'Wellenhöhe per Skript.'),
 'setLightnings': ('Welt/Wetter', 'nur ohne', 'Blitze per Skript (die Engine blitzt nach Bewölkung).'),
 'simulWeatherSync': ('Welt/Wetter', 'ja', 'synchronisiert nur Arma 3s Wolkenrenderer.'),
 'formationPosition': ('KI', 'nur ohne', 'Formationsplatz wird nicht berechnet.'),
 'surfaceType': ('Welt/Wetter', 'nur ohne', 'Bodenart: immer Gras, auch auf Straße und Sand.'),
 'getMusicPlayedTime': ('Ton', 'nur ohne', 'Abspielposition der Musik.'),
 'getObjectTextures': ('Fahrzeuge', 'nur ohne', 'Texturen per Skript wechseln/lesen.'),
 'allMines': ('Infanterie', 'nur ohne', 'Minen-Abfragen (CWA-Minen werden nicht gelistet).'),
 'detectedMines': ('Infanterie', 'nur ohne', 'wie allMines.'),
 'allSimpleObjects': ('Welt', 'ja', 'einfache Objekte sind hier gewöhnliche Objekte.'),
 'deleteGroupWhenEmpty': ('KI', 'ja', 'leere Gruppen bleiben, stören den Ablauf aber nicht.'),
 'addForce': ('Fahrzeuge', 'nur ohne', 'Kräfte per Skript (Physik-Kern).'), 'addTorque': ('Fahrzeuge', 'nur ohne', 'wie addForce.'),
 'addWeaponTurret': ('Fahrzeuge', 'nein – offen', 'Turm-Waffen ändern heißt CWA-Trägerwaffen ersetzen (Grundsatzentscheidung).'),
 'addMagazineTurret': ('Fahrzeuge', 'nein – offen', 'wie addWeaponTurret.'), 'removeWeaponTurret': ('Fahrzeuge', 'nein – offen', 'wie addWeaponTurret.'),
 'removeMagazineTurret': ('Fahrzeuge', 'nein – offen', 'wie addWeaponTurret.'), 'removeMagazinesTurret': ('Fahrzeuge', 'nein – offen', 'wie addWeaponTurret.'),
 'magazineTurretAmmo': ('Fahrzeuge', 'nein – offen', 'wie addWeaponTurret.'), 'setMagazineTurretAmmo': ('Fahrzeuge', 'nein – offen', 'wie addWeaponTurret.'),
 'setDriveOnPath': ('KI', 'nein – offen', 'Fahren auf vorgegebenem Pfad braucht die KI-Wegfindung (eigenes Projekt).'),
 'enableFatigue': ('Infanterie', 'ja', 'Soldaten ermüden hier nicht.'), 'isStressDamageEnabled': ('Infanterie', 'ja', 'kein Stressschaden.'),
 'enableStressDamage': ('Infanterie', 'ja', 'kein Stressschaden.'),
 'setAnimSpeedCoef': ('Infanterie', 'nur ohne', 'Animationsgeschwindigkeit per Skript.'),
 'weaponLowered': ('Infanterie', 'nur ohne', 'gesenkte Waffe wird nicht gemeldet.'),
 'setUnloadInCombat': ('KI', 'nur ohne', 'Absitzen im Gefecht folgt der CWA-KI.'),
 'setConvoySeparation': ('KI', 'nur ohne', 'Abstand in Kolonnen folgt der CWA-KI.'),
 'forceFollowRoad': ('KI', 'nur ohne', 'Straßenbindung folgt der CWA-KI.'),
 'flyInHeightASL': ('Luft/Drohnen', 'nur ohne', 'Flughöhe über NN (flyInHeight wirkt).'),
 'forgetTarget': ('KI', 'nur ohne', 'Ziel vergessen per Skript.'),
 'setPlayerRespawnTime': ('MP/Profil', 'nur ohne', 'Mehrspieler-Wiedereinstieg.'), 'playerRespawnTime': ('MP/Profil', 'ja', 'Einzelspieler: kein Wiedereinstieg.'),
 'forceRespawn': ('MP/Profil', 'nur ohne', 'Mehrspieler-Wiedereinstieg.'),
 'getMousePosition': ('Oberfläche', 'ja', 'Mitte reicht für die Skripte.'),
 'image': ('Oberfläche', 'ja', 'gibt den Bildpfad unverändert weiter (strukturierter Text).'),
 'productVersion': ('sonstige', 'ja', 'feste Arma-3-Version für Versionsabfragen.'),
 'getDLCs': ('Steam/DLC', 'ja', 'alle DLCs als vorhanden.'), 'isDLCAvailable': ('Steam/DLC', 'ja', 'alle DLCs als vorhanden.'),
 'difficulty': ('sonstige', 'ja', 'feste Schwierigkeit.'),
 'landResult': ('Luft/Drohnen', 'ja', 'Landung gilt als gefunden.'),
 'getClientState': ('MP/Profil', 'ja', 'Einzelspieler.'),
 'canAdd': ('Infanterie', 'nur ohne', 'Tragkraft-Prüfung (immer true).'),
 'lockIdentity': ('Infanterie', 'ja', 'Identitäten werden nicht neu verteilt.'),
 'enableMimics': ('Infanterie', 'ja', 'nur Gesichtsanimation.'),
 'setRandomLip': ('Ton', 'ja', 'nur Lippenbewegung.'), 'setSpeech': ('Ton', 'ja', 'nur Sprechertext-Optik.'),
 'directSay': ('Ton', 'nur ohne', 'Sprachausgabe auf eigenem Kanal.'),
 'fadeRadio': ('Ton', 'nur ohne', 'Funk-Lautstärke überblenden.'), 'fadeSpeech': ('Ton', 'nur ohne', 'Sprach-Lautstärke überblenden.'),
 'setNameSound': ('Ton', 'ja', 'Rufname-Sprachsample, nur Ton.'),
 'calculatePlayerVisibilityByFriendly': ('MP/Profil', 'ja', 'nur Optimierungsschalter.'),
 'cameraEffectEnableHUD': ('Film/Effekte', 'ja', 'HUD in Kamerafahrten.'),
 'inGameUISetEventHandler': ('Oberfläche', 'nur ohne', 'Aktionsmenü-Ereignisse.'),
 'setObjectViewDistance': ('Oberfläche', 'ja', 'Sichtweite folgt setViewDistance/Einstellungen.'),
 'getObjectViewDistance': ('Oberfläche', 'ja', 'feste Werte.'),
 'enableVehicleCargo': ('Fahrzeuge', 'nur ohne', 'Fahrzeug-in-Fahrzeug-Transport.'),
 'setPlateNumber': ('Fahrzeuge', 'ja', 'nur Optik.'),
 'enableGunLights': ('Film/Effekte', 'nur ohne', 'Waffenlampen der KI.'),
 'allowCrewInImmobile': ('Fahrzeuge', 'nur ohne', 'Besatzung bleibt bei Fahrunfähigkeit (CWA-KI steigt aus).'),
 'setGroupIconsSelectable': ('Oberfläche', 'ja', 'Gruppen-Symbole.'),
 'getSubtitleOptions': ('Oberfläche', 'ja', 'Untertitel an.'),
 'isTutHintsEnabled': ('Oberfläche', 'ja', 'keine Tutorial-Hinweise.'),
 'removeFromRemainsCollector': ('Welt', 'ja', 'kein Aufräum-Sammler.'), 'addToRemainsCollector': ('Welt', 'ja', 'kein Aufräum-Sammler.'),
 'cancelSimpleTaskDestination': ('Oberfläche', 'ja', 'Rückgabe nur Erfolgsmeldung.'),
 'setSimpleTaskAlwaysVisible': ('Oberfläche', 'nur ohne', 'Aufgabenmarker in 3D.'),
 'setSimpleTaskTarget': ('Oberfläche', 'nur ohne', 'Aufgabenziel als Objekt (Ziel-Position über setSimpleTaskDestination wirkt).'),
 'setSimpleTaskCustomData': ('Oberfläche', 'nur ohne', 'eigene Aufgabensymbole.'),
}

OVR.update({
 'removeAllPrimaryWeaponItems': ('Infanterie', 'ja', 'im Stub-Tisch schon umgesetzt: entfernt die Aufsätze der Hauptwaffe.'),
 'onEachFrame': ('sonstige', 'ja', 'umgesetzt als EachFrame-Missionsereignis.'),
 'disableRemoteSensors': ('Luft/Drohnen', 'ja', 'keine Fernsensoren.'), 'disableTIEquipment': ('Fahrzeuge', 'ja', 'keine Wärmebildoptik.'),
 'disableNVGEquipment': ('Fahrzeuge', 'nur ohne', 'Fahrzeug-Nachtsicht abschalten.'), 'enablePersonTurret': ('Fahrzeuge', 'nur ohne', 'Schießen aus dem Fahrzeug (FFV).'),
 'lockCameraTo': ('Fahrzeuge', 'nur ohne', 'Kameraturm auf ein Ziel sperren.'), 'disableMapIndicators': ('Oberfläche', 'ja', 'keine Kartenanzeiger.'),
 'lockInventory': ('Infanterie', 'nur ohne', 'Inventar sperren.'), 'isInstructorFigureEnabled': ('Oberfläche', 'ja', 'keine Ausbilderfigur.'),
 'agents': ('KI', 'nur ohne', 'Agenten (createAgent) werden nicht gelistet.'), 'agent': ('KI', 'ja', 'Teammitglied ist hier die Einheit selbst.'),
 'actionIDs': ('Oberfläche', 'nur ohne', 'Aktions-IDs einer Einheit werden nicht gelistet.'), 'actionName': ('Oberfläche', 'nur ohne', 'Name einer Aktion.'),
 'activatedAddons': ('sonstige', 'ja', 'keine Arma-3-Addon-Liste.'), 'assignedTeam': ('KI', 'nur ohne', 'Farbteams: alle MAIN.'),
 'selectionNames': ('Fahrzeuge', 'nur ohne', 'Modell-Selektionen.'), 'getCenterOfMass': ('Fahrzeuge', 'nur ohne', 'Schwerpunkt.'),
 'getModelInfo': ('Fahrzeuge', 'nur ohne', 'Modellname/-pfad.'), 'getObjectFOV': ('Oberfläche', 'ja', 'Standard-Sichtfeld.'),
 'getUserMFDValue': ('Luft/Drohnen', 'ja', 'Cockpitanzeigen.'), 'getVehicleTIPars': ('Fahrzeuge', 'ja', 'Wärmebildwerte.'),
 'distributionRegion': ('sonstige', 'ja', 'Vertriebsregion.'), 'systemOfUnits': ('sonstige', 'ja', 'metrisch.'),
 'getGraphValues': ('sonstige', 'ja', 'Hilfsrechnung für Kurven.'), 'decayGraphValues': ('sonstige', 'ja', 'Hilfsrechnung für Kurven.'),
 'allSites': ('sonstige', 'ja', 'kein Orte-Modul.'), 'animationNames': ('Fahrzeuge', 'nur ohne', 'Animationsnamen eines Modells.'),
 'enableAimPrecision': ('Infanterie', 'nur ohne', 'Zielgenauigkeit der Animation.'), 'setCustomAimCoef': ('Infanterie', 'nur ohne', 'Waffenschwanken.'),
 'swimInDepth': ('Infanterie', 'nur ohne', 'Tauchtiefe.'), 'allowSprint': ('Infanterie', 'ja', 'Sprint nicht gesperrt.'),
 'enableCollisionWith': ('Fahrzeuge', 'ja', 'Gegenstück zu disableCollisionWith; ohne Ausnahmen gibt es nichts zurückzunehmen.'),
 'enableDebriefingStats': ('Oberfläche', 'ja', 'Nachbesprechungsstatistik.'), 'disableDebriefingStats': ('Oberfläche', 'ja', 'Nachbesprechungsstatistik.'),
 'finishMissionInit': ('sonstige', 'ja', 'Missionsstart läuft ohnehin durch.'), 'isAutoHoverOn': ('Luft/Drohnen', 'ja', 'kein Auto-Schweben.'),
 'isManualFire': ('Fahrzeuge', 'nur ohne', 'manuelles Feuer als Fahrer.'), 'loadGame': ('MP/Profil', 'nur ohne', 'Laden per Skript.'),
 'playMission': ('sonstige', 'nur ohne', 'Mission aus Skript starten.'), 'playScriptedMission': ('sonstige', 'nur ohne', 'Mission aus Skript starten.'),
 'progressPosition': ('Oberfläche', 'ja', 'Fortschrittsbalken.'), 'resetSubgroupDirection': ('KI', 'ja', 'Formation richtet sich selbst aus.'),
 'runInitScript': ('sonstige', 'ja', 'Missions-Init läuft beim Start.'), 'setAirplaneThrottle': ('Luft/Drohnen', 'nur ohne', 'Schub per Skript.'),
 'setBleedingRemaining': ('Infanterie', 'ja', 'kein Bluten in der Engine.'), 'setCustomMissionData': ('Steam/DLC', 'ja', 'Steam-Missionsdaten.'),
 'setMissileTarget': ('Fahrzeuge', 'nur ohne', 'Lenkflugkörper umlenken.'), 'setMissileTargetPos': ('Fahrzeuge', 'nur ohne', 'Lenkflugkörper umlenken.'),
 'setShotParents': ('sonstige', 'nur ohne', 'Schütze eines Geschosses umschreiben.'), 'setUserMFDValue': ('Luft/Drohnen', 'ja', 'Cockpitanzeigen.'),
 'setWeaponReloadingTime': ('Fahrzeuge', 'nur ohne', 'Nachladezeit per Skript.'), 'squadParams': ('MP/Profil', 'ja', 'Squad-Daten (Mehrspieler).'),
 'unassignTeam': ('KI', 'ja', 'Farbteams.'),
})
UI = re.compile(r'^(ctrl|lb|lnb|tv|ct[A-Z]|menu|cb|display|htmlLoad|drawArrow|drawEllipse|drawIcon|drawLine|drawPolygon|drawRectangle|drawTriangle|allControls|allDisplays|createMissionDisplay|createMPCampaignDisplay|getTextWidth|posScreenToWorld|posWorldToScreen|createTask|ctrlMap|showChat|shownChat|showScoretable|visibleScoretable|visibleWatch|shownHUD|HUDMovementLevels|setHUDMovementLevels|infoPanel|setInfoPanel|getFieldManualStartPage|copyFromClipboard|setMousePosition|isUIContext|isGameFocused|isStreamFriendlyUIEnabled|freeLook|preloadTitleRsc|processDiaryLink|showCuratorCompass|shownCuratorCompass|briefingName)')
def classify(n):
    if n in OVR: return OVR[n]
    if '3DEN' in n: return ('Eden', 'ja', 'Der Eden-Editor läuft in Missionen nicht; neutrale Antwort wie ohne Editor.')
    if re.search(r'[Cc]urator', n): return ('Zeus', 'nur ohne', 'Zeus: diese Engine hat kein Kurator-Modul.')
    if n.endswith('RTD'): return ('Luft/Drohnen', 'ja', 'erweitertes Flugmodell (RTD) gibt es nicht; Antwort des Standardmodells.')
    if re.search(r'UAV|Autonomous|Terminal|RemoteTargets|ReportOwnPosition|Radar|SensorTarget|reportRemoteTarget|setTargetAge|PilotCamera', n):
        return ('Luft/Drohnen', 'nur ohne', 'Drohnen, Sensoren und Datenlink gibt es nicht.')
    if re.search(r'[Rr]ope|SlingLoad|VehicleCargo|isVehicleCargo', n): return ('Fahrzeuge', 'nur ohne', 'Last-/Fahrzeugtransport an Seil oder im Laderaum.')
    if re.search(r'leaderboard|Steam|DLC|StatValue|Youtube|openDS|libraryCredits|modParams|unitAddons|getAssetDLCInfo', n): return ('Steam/DLC', 'ja', 'Steam-/DLC-Dienste gibt es nicht; Antwort wie offline.')
    if re.search(r'^(publicVariable|groupOwner|setGroupOwner|setOwner|turretOwner|turretLocal|serverName|admin|remoteControl|radioChannel|enableChannel|groupFromNetId|selectNoPlayer|profileName|isAutotest|getPlayerUID|addScoreSide)', n): return ('MP/Profil', 'nur ohne', 'Mehrspieler (nicht Teil dieses Auftrags).')
    if re.search(r'^(diag_|assert$|compileScript|isAutotest|screenshot)', n): return ('Diagnose', 'ja', 'Diagnose/Werkzeug; kein Einfluss auf den Ablauf.')
    if re.search(r'^(berp|bounce|ease|quintic|hermite|clamp|string|rectangular)', n): return ('sonstige', 'ja', 'Name aus Skripttext erfasst (Hilfsfunktion/Variable), kein Spielablauf hängt am Befehl.')
    if re.search(r'Light|Particle|CamShake|PiP|ppEffect|Flag|Aperture|ShadowDistance|hideSelection|ObjectScale|ObjectMaterials|ObjectTextures|Collision Light|FeatureType|initAmbientLife|setPiPEffect', n): return ('Film/Effekte', 'ja', 'nur Optik/Effekt; der Ablauf hängt nicht daran.')
    if re.search(r'GroupIcon|groupSelectedUnits|onGroupIcon|onHCGroup|onCommandModeChanged|ItemPool|Scoretable', n): return ('Oberfläche', 'ja', 'Befehlsoberfläche/Symbole, die es hier nicht gibt.')
    if UI.search(n): return ('Oberfläche', 'nur ohne', 'Arma-3-Dialoge: das Steuerelement hat hier keine Darstellung (nur Ersatzanzeigen).')
    if re.search(r'Mine', n): return ('Infanterie', 'nur ohne', 'Minen-Abfragen.')
    if re.search(r'Waypoint|waypoint', n): return ('KI', 'nur ohne', 'Wegpunkt-Feinheiten, die die CWA-Wegpunkte nicht haben.')
    if re.search(r'^(trigger)', n): return ('KI/Auslöser', 'nur ohne', 'Auslöser-Werte lesen.')
    if re.search(r'[Ss]ound|Radio|Speech|speaker|radioVolume|speechVolume|nameSound|face$|pitch$', n): return ('Ton', 'nur ohne', 'Ton-Feinsteuerung; hörbar, aber ohne Einfluss auf den Ablauf.')
    return ('sonstige', 'nur ohne', 'neutrale Antwort; ändert den Ablauf nur, wenn eine Mission genau diese Funktion nutzt (einzeln zu prüfen).')

out = []
for n, (k, code) in cur.items():
    if n in shadowed:
        cat, rat, why = ('(Rückfall)', 'ja', 'echte Umsetzung in der Arma-2/3-Tabelle; der Stub fängt nur andere Operandentypen ab.')
    elif n in TYPED:
        cat, rat, why = classify(n)
        if rat == 'nein – offen': pass
        why = why + ' Rückgabe jetzt mit Arma-3-Typ statt nil/nichts (behoben).'
        rat = rat if rat != 'ja' else 'ja'
    elif n in FIX_NOW:
        cat, rat, why = classify(n)[0], 'nein → behoben', FIX_NOW[n]
    else:
        cat, rat, why = classify(n)
    out.append((cat, n, rat, why))
for n, why in {**FIX_NOW}.items():
    if n not in cur: out.append((classify(n)[0] if n not in OVR else OVR[n][0], n, 'nein → behoben', why))
for n, why in FIX_EARLIER.items():
    if n not in cur: out.append((classify(n)[0] if n not in OVR else OVR[n][0], n, 'nein → behoben (früher)', why))
seen=set(); uniq=[]
for r in out:
    if r[1] in seen: continue
    seen.add(r[1]); uniq.append(r)
out=uniq
def miss(n):
    r = rows.get(n)
    if not r: return ''
    a = r['missionen_laufzeit_60s_ctrl7']
    return a if a and a != '0' else ''
from collections import Counter
cnt = Counter(r[2] for r in out)
order = ['nein → behoben','nein → behoben (früher)','nein – offen','nur ohne','ja']
print('# Arma 3: Bewertung der Stub-Befehle')
print()
print('Stand 2026-11-23, Branch `MrDudeX-arma3-cloud`. Frage je Stub: **Ist die neutrale Antwort richtig für die Lage?**')
print('*ja* = richtig, weil es das in dieser Engine nicht gibt und die Antwort dem Original ohne diese Funktion entspricht;')
print('*nur ohne X* = richtig, solange eine Mission X nicht braucht; *nein* = die Antwort verändert das Spiel.')
print('„Missionen“ = Missionen, die den Stub in den ersten 60 s aufriefen (Kontrolllauf ctrl7 des Audits, 371 Missionen,')
print('`docs/verification/arma3-audit-20261111/luecken_stubs.csv`); leer = nicht gemessen oder 0.')
print()
print('Quelle der Bewertung: Lesen des Codes und der Arma-3-Befehlsbeschreibungen, nicht im Spiel geprüft. Die Kategorie-Regeln')
print('(Eden, Zeus, Steam/DLC, RTD, Drohnen, Oberfläche, Effekte) bewerten gleichartige Stubs gemeinsam; Einzelfälle sind von Hand bewertet.')
print('Erzeugt mit `scripts/arma3-pc/stub_bewertung.py` (Eingabe: GameStateExtA3Stubs.cpp und die Audit-CSV).')
print()
print('## Zusammenfassung')
print()
print('| Bewertung | Zahl |')
print('|---|---:|')
for o in order: print(f'| {o} | {cnt.get(o,0)} |')
print(f'| **gesamt** | {sum(cnt.values())} |')
print()
print('Zusätzlich liefern %d Getter jetzt einen Wert vom Arma-3-Typ statt `nil` (Liste `[]`, Zahl, Text, `objNull`, ...); sie stehen unten mit dem Vermerk „Rückgabe jetzt mit Arma-3-Typ“.' % len([1 for r in out if 'Arma-3-Typ' in r[3]]))
print()
print('Nicht angefasst (Entscheidung offen): Ersatz von CWA-Trägern/-Waffen (Turm-Waffen), Mehrspieler, ODOL 75, .ogv-Videos,')
print('Profil-Speicherort, eigene Seite EMPTY.')
print()
for cat in sorted(set(r[0] for r in out)):
    rs = sorted([r for r in out if r[0] == cat], key=lambda r: (order.index(r[2]), -int(miss(r[1]) or 0), r[1].lower()))
    print(f'## {cat} ({len(rs)})')
    print()
    print('| Befehl | Missionen | Bewertung | Begründung |')
    print('|---|---:|---|---|')
    for c, n, rat, why in rs:
        print(f'| `{n}` | {miss(n)} | {rat} | {why} |')
    print()
