// Thunder recordings -- the @OP_Thunder default content pack, archive op_thunder.pbo, prefix "op_thunder".
// THUNDER-SOUND (owner, 2026-11-22: the synthesised thunder was "a distorted mess"): the lightning storm
// (LIGHTNING-002, LightningDirector.cpp) plays one of these real recordings per flash, picked by the distance
// of the nearest piece of the channel -- near[] for a ground strike within ~1.2 km (a tearing crack, then the
// rumble), mid[] to ~3 km, far[] beyond (a low, slow rumble) -- and varies it (pitch, level, a second roll
// layered in for a long channel, never the same clip twice in a row). The delay (distance / 343 m/s) and the
// air absorption beyond each band's recording distance are the engine's. Without this class the engine falls
// back to its procedural thunder; POSEIDON_THUNDER_BANK=0 forces that. Cut by
// scripts/default-content/make_thunder_bank.py; sources and licences (all CC0 1.0): CREDITS.md.
// Names start with a backslash: GetSoundName puts "sound\" in front of any other name.
class CfgPatches
{
	class op_thunder
	{
		units[] = {};
		weapons[] = {};
		requiredVersion = 1.0;
		requiredAddons[] = {};
	};
};
class CfgOPThunder
{
	near[] = {"\op_thunder\near_1.ogg", "\op_thunder\near_2.ogg", "\op_thunder\near_3.ogg", "\op_thunder\near_4.ogg"};
	mid[] = {"\op_thunder\mid_1.ogg", "\op_thunder\mid_2.ogg", "\op_thunder\mid_3.ogg", "\op_thunder\mid_4.ogg"};
	far[] = {"\op_thunder\far_1.ogg", "\op_thunder\far_2.ogg", "\op_thunder\far_3.ogg", "\op_thunder\far_4.ogg"};
};
