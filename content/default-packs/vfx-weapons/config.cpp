// @OP_VFXWeapons -- test weapons for the VFX project (MrDudeX, 2026-11-21), after the RedefineFX "Niagara MCP"
// destruction playground (Jesse Pitela): the rocket launcher first, the other five of the post later.
// Own classes only; no retail class is changed.
class CfgPatches
{
    class op_vfx_weapons
    {
        units[] = {};
        weapons[] = {"OP_VFX_RocketLauncher"};
        requiredAddons[] = {};
    };
};
class CfgAmmo
{
    class Default;
    class AT3;
    class LAW;
    // The reference's rocket: a slow, glowing yellow-orange ball on a thin smoke trail, flying straight where it
    // is aimed (no guidance: the retail LAW's manualControl steers a camCreated rocket its own way), bursting
    // with a LAW's blast.
    class OP_VFX_Rocket: LAW
    {
        hit = 300;
        indirectHit = 150;
        indirectHitRange = 3;
        simulation = "shotRocket";
        manualControl = 0;
        irLock = 0;
        maxControlRange = 0;
        maneuvrability = 0;
        initTime = 0;
        thrustTime = 1.5;
        thrust = 25;
        maxSpeed = 55;
        // ROCKET-003 (Shots.cpp): the rocket's own light, shown by day too
        opLightColor[] = {3.0, 1.6, 0.45};
        cost = 1000;
    };
};
class CfgWeapons
{
    class Default;
    class LAWLauncher;
    // ROCKET-012 (owner, 2026-11-24: "es ist immer noch unmöglich zu zielen ... nehme den LAW Raketenwerfer als
    // Orientierung"): held as a rifle the rockets left over the shooter's head unless he looked at the ground -- a
    // rocket leaves along the launcher's aim, and the rifle hold does not give one that matches the view. Now the
    // retail LAW's weapon in every respect but the magazine, the ammo and the rate: carried on the shoulder, aimed
    // through the LAW's own sight, the model the LAW's (the own model, generate_vfx_launcher.py, is in the M16's
    // frame and stays in the pack until it is rebuilt in the LAW's).
    class OP_VFX_RocketLauncher: LAWLauncher
    {
        scopeWeapon = 2;
        scopeMagazine = 2;
        valueWeapon = 0;
        valueMagazine = 1;
        displayName = "VFX Raketenwerfer";
        displayNameMagazine = "VFX Raketen";
        shortNameMagazine = "VFX";
        ammo = "OP_VFX_Rocket";
        magazines[] = {"OP_VFX_RocketLauncher"};
        count = 12;
        initSpeed = 35;
        reloadTime = 0.9;
        magazineReloadTime = 3;
        aiRateOfFire = 2;
        aiRateOfFireDistance = 200;
    };
};
