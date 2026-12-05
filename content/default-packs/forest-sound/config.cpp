// Forest day sound -- the @OP_ForestSound default content pack, archive op_forest_sound.pbo, prefix "op_forest_sound".
// Replaces only the DAY loop of CfgEnvSounds >> Trees; soundNight[] is deliberately not mentioned, so the stock
// night forest stays (ParamClass::Update merges the class and leaves the entries this does not define).
// Disable the pack (disabled default-content ids) to get the stock forest day sound back. Credits: CREDITS.md.
// The path MUST start with a backslash: GetSoundName (ParamFileExt.cpp) puts "sound\" in front of any other name, and
// "sound\op_forest_sound\forest_day.ogg" is no file -- the loop then silently never plays (owner, 2026-11-14).
// Volume is -6 dB under the stock Trees level (db-75 = 0.000178 -> 0.00009), owner 2026-11-14: the loop was audible far
// from any forest. The engine mixes an ambience by sound-map cell only (no distance radius; Trees reach ~1-2 cells past a
// forest), but SoundScene's ear accommodation (an auto-gain, cap x4) climbs from 0.5 to 4.0 within ~60 s of quiet
// (measured on Malden) and lifts every ambience with it, so a continuous recording that leaks a little weight into a
// quiet area stays audible. Inside a forest the same auto-gain makes up the 6 dB (loud scene = low accommodation), so
// the wood sounds as before and the leak falls by half.
// The earlier note: volume was the stock Trees level, db-75 = 0.000178 (bin\config.bin; the stock loop and this one are both ~-24.7 dBFS
// RMS). The old 0.2 was ~61 dB above every stock ambience and would have pushed the ear accommodation to its floor.
class CfgPatches
{
	class op_forest_sound
	{
		units[] = {};
		weapons[] = {};
		requiredVersion = 1.0;
		requiredAddons[] = {};
	};
};
class CfgEnvSounds
{
	class Trees
	{
		sound[] = {"\op_forest_sound\forest_day.ogg", 0.00009, 1};
	};
};
