"""Fab-Tunnel: Glanz und Leuchten ueber RVMAT-Materialien (MrDudeX, 12.11.2026).

Die Teile des Pakets sind SP3X-MLOD (der alte Ladeweg; P3DM laeuft ueber den ShapeAdapter, der Texturen vertauscht).
SP3X kennt kein Material je Flaeche. Seit MAT-LEGACY-RVMAT (Shape.cpp, Material.cpp) gibt die Engine einer
SP3X-Flaeche das Material, das CfgTextureToMaterial ihrer Textur zuweist -- wenn es eine .rvmat-DATEI ist.

Dieses Skript schreibt je Material-Schicht des Plans (stage\\texplan.json):
  mNN.rvmat       NormalMapSpecularDIMap ohne Stage1 (die Normalen kommen weiter aus mNN_nohq.paa, Altweg)
  mNN_smdi.paa    SMDI aus der Unreal-ORMH: G = Glanzstaerke (Metall, Rauheit), B = Glanz (1 - Rauheit)
und traegt in stage\\config.cpp eine Klasse CfgTextureToMaterial ein (zwischen Markern, wiederholbar).
Leuchtglas (MI_*_Light): emmisive in Lampenfarbe, keine Spiegelung.

    python fab_rvmat.py <ue-export> <stage>      (OP_FAB_RVMAT_AUS=1: nur den config-Block entfernen)
"""
import json
import os
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fab_demo as fd  # noqa: E402
import paa_dxt5  # noqa: E402
from fab_textures import fit, load, tex  # noqa: E402

SMDI_MAX = 1024
BEG, END = "// >>> fab_rvmat.py (CfgTextureToMaterial)", "// <<< fab_rvmat.py"


def smdi_from_ormh(orm):
    """ORMH (R Verdeckung, G Rauheit, B Metall) -> SMDI (R 1, G Glanzstaerke, B Glanz). Nass wie in Unreal: die Fab-
    Materialien senken die Rauheit unter Naesse (Wet Roughness); hier nur ueber die Kurve, ohne Naessemaske."""
    rough = orm[..., 1].astype(np.float32) / 255.0
    metal = orm[..., 2].astype(np.float32) / 255.0
    gloss = np.clip(1.0 - rough, 0, 1)
    level = np.clip((0.10 + 0.90 * metal) * (0.25 + 0.75 * gloss), 0, 1)
    out = np.zeros(orm.shape[:2] + (3,), np.uint8)
    out[..., 0] = 255
    out[..., 1] = (level * 255 + 0.5).astype(np.uint8)
    out[..., 2] = (np.power(gloss, 0.8) * 255 + 0.5).astype(np.uint8)
    return out, float(metal.mean()), float(rough.mean())


# Leuchtengehaeuse (14.11., Eigentuemer: "bei Nacht, mit Licht der Lampe oder Taschenlampe ist die Lampe schwarz"):
# das Licht der Lampe sitzt IN ihrem Gehaeuse und trifft dessen Aussenflaechen von hinten (N.L < 0), nachts fehlt das
# Umgebungslicht. Ein schwacher Eigenschein unter lights\ (nachts nicht ausgeblendet) zeigt die Textur wie vom Leuchtmittel
# angestrahlt.
LAMP_BODY = {"MI_Prop_Light01a": (0.32, 0.28, 0.22), "MI_Prop_Signal01a": (0.25, 0.22, 0.2)}


def rvmat(stage1=None, stage2=None, specular=(1, 1, 1), power=80.0, emissive=(0, 0, 0)):
    s = ['ambient[] = {1, 1, 1, 1};', 'diffuse[] = {1, 1, 1, 1};', 'forcedDiffuse[] = {0, 0, 0, 0};',
         'emmisive[] = {%g, %g, %g, 1};' % tuple(emissive), 'specular[] = {%g, %g, %g, 1};' % tuple(specular),
         'specularPower = %g;' % power, 'PixelShaderID = "NormalMapSpecularDIMap";', 'VertexShaderID = "NormalMap";']
    if stage1:
        s.append('class Stage1 {texture = "%s"; uvSource = "tex";};' % stage1)
    if stage2:
        s.append('class Stage2 {texture = "%s"; uvSource = "tex";};' % stage2)
    return "\n".join(s) + "\n"


def main():
    exp, stage = Path(sys.argv[1]), Path(sys.argv[2])
    cfg_p = stage / "config.cpp"
    cfg = cfg_p.read_text(encoding="latin-1")
    cfg = re.sub(re.escape(BEG) + r".*?" + re.escape(END) + r"\n?", "", cfg, flags=re.S)
    if os.environ.get("OP_FAB_RVMAT_AUS") == "1":
        cfg_p.write_text(cfg, encoding="latin-1")
        print("CfgTextureToMaterial entfernt")
        return
    mats = json.loads((exp / "materials.json").read_text())
    plan = json.loads((stage / "texplan.json").read_text())
    texdir = exp / "textures"
    entries, notes = [], []
    stats_p = stage / "rvmat-stats.json"
    stats = json.loads(stats_p.read_text()) if stats_p.exists() else {}
    for e in plan:
        if e.get("aus"):  # Aus-Fassung einer Lampe (fab_demo LAMP): Standardmaterial, kein Eigenleuchten
            continue
        m, L, short, base = e["mat"], e["layer"], e["short"], e["base"]
        md = mats.get(base, {})
        sc = md.get("_scalars", {})
        em = float(sc.get("Emissve Strength", sc.get("Emissive Strength", 0.0)) or 0.0)
        name = f"{fd.PREFIX}\\{short}"
        if m == "UEWater":  # Wasserflaeche (fab_demo.add_water, 14.11.): starker, enger Glanz
            body = rvmat(stage2="#(argb,8,8,3)color(1,0.9,0.95,1,SMDI)", specular=(0.9, 0.9, 0.9), power=220)
            notes.append(f"{short} {m}: Wasser, Glanz 0,9 / 220")
        elif em > 0 and (m.endswith("_Light") or "Emissive" in m):
            col = (1.0, 0.25, 0.12) if "Signal" in m else (1.0, 0.72, 0.42)  # rotes Signal / 2500-K-Gluehlampe
            body = rvmat(specular=(0, 0, 0), power=1, emissive=col)
            notes.append(f"{short} {m}: leuchtet {col}")
        else:
            _, _, orm, _ = fd.mat_layers(md)[L] if L in fd.mat_layers(md) else (None, None, None, None)
            src = tex(texdir, orm)
            if src:
                if orm in stats:  # Kennwerte zwischengespeichert: die 4K-TGA nicht jedes Mal lesen
                    metal, rough = stats[orm]
                else:
                    _, metal, rough = smdi_from_ormh(load(src, (256, 256)))
                    stats[orm] = (metal, rough)
                    stats_p.write_text(json.dumps(stats))
                if rough < 0.03:  # G leer: diese ORM-Karte hat die Rauheit nicht in G -> wie ohne ORMH
                    src = None
                    notes.append(f"{short} {m}: {orm} ohne Rauheit in G")
            if src:
                out = stage / f"{short}_smdi.paa"
                if not out.exists():  # wiederholbar in Teilen (Laufzeitgrenze der Werkzeug-VM)
                    smdi, _, _ = smdi_from_ormh(load(src, fit(Image.open(src).size, SMDI_MAX)))
                    out.write_bytes(paa_dxt5.paa_bytes(smdi, dxt1=True))
                # 12.11.: ohne Metall nur schwacher Glanz -- mit vollem Wert lag ein milchiger Schein auf Beton und Ziegel
                spec = round(min(1.0, 0.35 + 4.0 * metal), 2)
                power = 40.0 + 160.0 * (1.0 - rough)
                body = rvmat(stage2=f"{name}_smdi.paa", specular=(spec, spec, spec), power=round(power, 1),
                             emissive=LAMP_BODY.get(base, (0, 0, 0)))
                notes.append(f"{short} {m}: SMDI aus {orm} (Metall {metal:.2f}, Rauheit {rough:.2f}, Potenz {power:.0f})")
            else:
                # ohne ORMH (Waende nur mit Farbe): feuchter Beton, schwach und breit
                body = rvmat(stage2="#(argb,8,8,3)color(1,0.04,0.3,1,SMDI)", specular=(0.3, 0.3, 0.3), power=40,
                             emissive=LAMP_BODY.get(base, (0, 0, 0)))
                notes.append(f"{short} {m}: ohne ORMH, feuchter Beton (fest)")
        if "emmisive[] = {0, 0, 0, 1}" in body:
            (stage / f"{short}.rvmat").write_text(body, encoding="latin-1", newline="\r\n")
            entries.append((short, name, f"{name}.rvmat"))
        else:
            # Leuchtglas unter "\lights\": die Engine haelt nur Materialien bekannter Leuchten-Familien fuer echte
            # Lichtquellen (EngineWgpu.cpp StaticEmitterRadianceTarget/MaterialEmitsAtNight); jedes andere emmisive
            # blendet der Shader mit der Sonne aus (gpu_driven.wgsl emissive_night, Vorgabe 0) -- also immer.
            (stage / "lights").mkdir(exist_ok=True)
            (stage / "lights" / f"{short}.rvmat").write_text(body, encoding="latin-1", newline="\r\n")
            entries.append((short, name, f"{fd.PREFIX}\\lights\\{short}.rvmat"))
    block = [BEG, "class CfgTextureToMaterial", "{"]
    for short, name, mat in entries:
        block.append(f'\tclass {fd.CLS}_{short} {{textures[] = {{"{name}.paa"}}; material = "{mat}";}};')
    block += ["};", END, ""]
    cfg_p.write_text(cfg.rstrip("\n") + "\n" + "\n".join(block), encoding="latin-1", newline="\r\n")
    (stage / "rvmat.txt").write_text("\n".join(notes) + "\n", encoding="utf-8")
    print(f"{len(entries)} Materialien, CfgTextureToMaterial in config.cpp")


if __name__ == "__main__":
    main()
