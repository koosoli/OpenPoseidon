"""Megaplants vs Grove vs SWV in game: the comparison add-on and one Everon mission per arm (MEGAPLANTS-COMPARE).

    py -3 mp_compare.py <out-dir>

<out-dir>\\@OP_MPCompare\\AddOns\\op_mpcmp.pbo: two config-only classes whose model is the STOCK tree path, so the
engine's model redirect draws whatever replaces it in that run (Grove by default, SWV with OP_TREES=0
OP_GROVE_SINGLES=0, stock with redirects off). No Fab content, our own config only.
  OP_MPC_Buk     -> data3d\\str buk.p3d     (beech)
  OP_MPC_Rakosi  -> data3d\\ker rakosi.p3d  (reed bed)
The Megaplants classes come from the ue2op add-on (OP_Megaplants_MP_Beech_A, _MP_Beech_A_eq, _MP_Reed_A, _MP_Reed_A_eq).

<out-dir>\\missions\\mpcmp_<arm>.eden\\: the player is parked far away; init.sqs camCreates the plants.
  Site: Everon around (6262, 9862), a 250 m block with no placed objects, ground ~14 m (Grove B0 census).
  look  : beech row z=9930 at x 6247 / 6262 / 6277 = Grove-or-SWV / MP / MP_eq; reed row z=REED_Z at x 6256 / 6262 /
          6268 (Grove bed, 2 m wide MP patch of 5 clumps, same with eq)
  timing arms none / stock-class (grove, swv) / mp / mpeq:
          beech grid 6 x 6, 14 m apart, centre (6262, 9960); reed area 12 x 12 m centred (6262, REED_Z): a 3 x 3
          grid of beds 4 m apart (stock class) or 12 x 12 jittered clumps 1 m apart (Megaplants, a clump is one plant)
Poses (POSEIDON_FREEFLY_AGL=1) are in POSES below; Run-MPCompare.ps1 uses them.
"""
import json
import math
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "tunnel" / "src"))
import generate_tunnel_kit as kit  # noqa: E402

# The layout below is drawn around a reference point (6262, 9862) and shifted to the real site by (DX, DZ).
# 2026-11-17: the first site (the reference point itself, an object-free block in the census) is the Everon lagoon,
# under water; the site is now the Everon meadow of the grass work (5886, 5843, ground ~88 m, a few bushes and
# beeches around it that every arm shares as background).
SITE = (5886.0, 5843.0)
DX, DZ = SITE[0] - 6262.0, SITE[1] - 9862.0
PLAYER = (6262.0, 10400.0)  # parked ~540 m north of the site, out of every view
BEECH_ROW = [6247.0, 6262.0, 6277.0]
REED_ROW = [6256.0, 6262.0, 6268.0]
# name: (x, z, eye AGL, azimuth, elevation)
POSES = {
    "look": [("beech30", 6262, 9890, 2.0, 0, 12), ("beechG10", 6247, 9918, 1.7, 0, 28),
             ("beechM10", 6262, 9918, 1.7, 0, 28), ("beechE10", 6277, 9918, 1.7, 0, 28),
             ("beech100", 6262, 9864, 20.0, 0, -8), ("reed10", 6262, 9859, 3.5, 180, -18),
             ("reed15", 6262, 9864, 4.0, 180, -14), ("reed40", 6262, 9889, 6.0, 180, -7)],
    "timing": [("tbeech30", 6262, 9895, 1.7, 0, 8), ("tbeech100", 6262, 9864, 20.0, 0, -8),
               ("treed10", 6262, 9865, 3.5, 180, -18), ("treed40", 6262, 9895, 6.0, 180, -7)],
}
REED_Z = 9849.0  # reed row / reed area centre (real z 5830: the meadow's clear band)
ARMS = {  # arm: (beech class, reed class) -- swv and grove differ only in the launch environment
    "none": (None, None),
    "stock": ("OP_MPC_Buk", "OP_MPC_Rakosi"),
    "mp": ("OP_Megaplants_MP_Beech_A", "OP_Megaplants_MP_Reed_A"),
    "mpeq": ("OP_Megaplants_MP_Beech_A_eq", "OP_Megaplants_MP_Reed_A_eq"),
}


def config():
    return "\r\n".join([
        "// MEGAPLANTS-COMPARE (mp_compare.py): stock tree models as placeable classes. ERZEUGT / GENERATED.",
        "class CfgPatches", "{", "\tclass op_mpcmp", "\t{", '\t\tunits[] = {"OP_MPC_Buk", "OP_MPC_Rakosi"};',
        "\t\tweapons[] = {};", "\t\trequiredVersion = 1.3;", "\t\trequiredAddons[] = {};", "\t};", "};",
        "class CfgVehicles", "{", "\tclass All {};", "\tclass Static: All {};", "\tclass Building: Static {};",
        "\tclass NonStrategic: Building {};", "\tclass House: NonStrategic {};",
        "\tclass OP_MPC_Buk: House", "\t{", "\t\tscope = 2;", '\t\tmodel = "\\data3d\\str buk";',
        '\t\tdisplayName = "MP compare: str buk";', "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";', "\t};",
        "\tclass OP_MPC_Rakosi: House", "\t{", "\t\tscope = 2;", '\t\tmodel = "\\data3d\\ker rakosi";',
        '\t\tdisplayName = "MP compare: ker rakosi";', "\t\tarmor = 100000;", '\t\tdestrType = "DestructNo";', "\t};",
        "};", ""])


def mission_sqm():
    x, z = PLAYER[0] + DX, PLAYER[1] + DZ
    return "\r\n".join([
        "version=11;", "class Mission", "{", "\taddOns[]={};", "\taddOnsAuto[]={};", "\trandomSeed=4711;",
        "\tclass Intel", "\t{", "\t\tstartWeather=0.1;", "\t\tforecastWeather=0.1;", "\t\tstartFog=0;",
        "\t\tforecastFog=0;", "\t\tyear=1985;", "\t\tmonth=6;", "\t\tday=21;", "\t\thour=12;", "\t\tminute=0;", "\t};",
        "\tclass Groups", "\t{", "\t\titems=1;", "\t\tclass Item0", "\t\t{", '\t\t\tside="WEST";', "\t\t\tclass Vehicles",
        "\t\t\t{", "\t\t\t\titems=1;", "\t\t\t\tclass Item0", "\t\t\t\t{", f"\t\t\t\t\tposition[]={{{x:g},0,{z:g}}};",
        "\t\t\t\t\tazimut=0;", "\t\t\t\t\tid=0;", '\t\t\t\t\tside="WEST";', '\t\t\t\t\tvehicle="SoldierWB";',
        '\t\t\t\t\tplayer="PLAYER COMMANDER";', "\t\t\t\t\tleader=1;", "\t\t\t\t\tskill=0.6;", '\t\t\t\t\ttext="pl";',
        "\t\t\t\t};", "\t\t\t};", "\t\t};", "\t};", "};", ""])


def put(cls, x, z, d):
    x, z = x + DX, z + DZ
    return [f'_o = "{cls}" camCreate [{x:.2f}, {z:.2f}, 0]', f"_o setDir {d:.1f}", f"_o setPos [{x:.2f}, {z:.2f}, 0]"]


def rnd(i, salt):
    return ((i * 2654435761 + salt * 40503) % 4294967296) / 4294967296.0


def placements(arm):
    beech, reed = ARMS.get(arm, (None, None))
    out = []
    if arm == "lookstock":  # SWV look: stock classes only (SWV + the Megaplants objects ran out of memory on 16 GB)
        out += put("OP_MPC_Buk", BEECH_ROW[0], 9930.0, 200.0)
        out += put("OP_MPC_Rakosi", REED_ROW[0], REED_Z, 0.0)
        return out
    if arm == "look":
        for x, c in zip(BEECH_ROW, ["OP_MPC_Buk", "OP_Megaplants_MP_Beech_A", "OP_Megaplants_MP_Beech_A_eq"]):
            out += put(c, x, 9930.0, 200.0)
        out += put("OP_MPC_Rakosi", REED_ROW[0], REED_Z, 0.0)
        for x, c in zip(REED_ROW[1:], ["OP_Megaplants_MP_Reed_A", "OP_Megaplants_MP_Reed_A_eq"]):
            for k, (dx, dz) in enumerate([(0, 0), (-0.8, 0.5), (0.8, 0.4), (-0.5, -0.7), (0.6, -0.6)]):
                out += put(c, x + dx, REED_Z + dz, 72.0 * k + 15.0)
        return out
    if beech:
        k = 0
        for i in range(6):
            for j in range(6):
                out += put(beech, 6262.0 + (i - 2.5) * 14.0, 9960.0 + (j - 2.5) * 14.0, 360.0 * rnd(k, 1))
                k += 1
    if reed:
        k = 0
        if reed == "OP_MPC_Rakosi":
            for i in range(3):
                for j in range(3):
                    out += put(reed, 6262.0 + (i - 1) * 4.0, REED_Z + (j - 1) * 4.0, 360.0 * rnd(k, 2))
                    k += 1
        else:
            for i in range(12):
                for j in range(12):
                    out += put(reed, 6262.0 + (i - 5.5) + 0.6 * (rnd(k, 3) - 0.5),
                               REED_Z + (j - 5.5) + 0.6 * (rnd(k, 4) - 0.5), 360.0 * rnd(k, 5))
                    k += 1
    return out


def init_sqs(arm):
    x, z = PLAYER[0] + DX, PLAYER[1] + DZ
    return "\r\n".join([f"; MEGAPLANTS-COMPARE arm {arm} (mp_compare.py). GENERATED.",
                        "player setCaptive true", f"player setPos [{x:g}, {z:g}, 0]", "showCinemaBorder false"]
                       + placements(arm) + ["exit", ""])


def main():
    out = Path(sys.argv[1])
    pbo = out / "@OP_MPCompare" / "AddOns"
    pbo.mkdir(parents=True, exist_ok=True)
    (pbo / "op_mpcmp.pbo").write_bytes(kit.pbo_bytes("op_mpcmp", [("config.cpp", config().encode("latin-1"))]))
    for arm in ["look", "lookstock"] + list(ARMS):
        m = out / "missions" / f"mpcmp_{arm}.eden"
        m.mkdir(parents=True, exist_ok=True)
        (m / "mission.sqm").write_text(mission_sqm(), encoding="latin-1", newline="")
        (m / "init.sqs").write_text(init_sqs(arm), encoding="latin-1", newline="")
    poses = {k: [[n, f"{x + DX:g}", f"{z + DZ:g}", f"{h:g}", f"{az:g}", f"{el:g}"] for (n, x, z, h, az, el) in v] for k, v in POSES.items()}
    (out / "poses.json").write_text(json.dumps(poses, indent=1))
    print("ok", out, "site", SITE)


if __name__ == "__main__":
    main()
