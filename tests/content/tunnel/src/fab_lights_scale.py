"""Lichter der Licht-Sitzung (lights.sqs, Massstab 1:1) auf den Massstab des Fab-Tunnels umrechnen (MrDudeX, 11.11.).

lights.sqs kommt aus der Sitzung "Licht und Anti-Aliasing" (fab_lights.py dort). Die Lage jeder Lampe steht relativ
zum Zellteil (Element 6). fab_demo.py skaliert seit 11.11. die ganze Anlage (OP_FAB_SCALE, 1,2); Zellen und
Klassennamen bleiben gleich, die Zellmitten wandern mit -- darum genuegt es, jede Lage mit dem Massstab zu
multiplizieren. Dazu zwei Regler, die aufbau.sqs vorbelegt und eine Mission vorher setzen kann:
  OP_FAB_LICHT      Faktor auf die Helligkeit (Element 3)
  OP_FAB_LICHT_AMB  Umgebungsanteil je Lampe (vorher fest 0,2)
  OP_FAB_LICHT_ROT  zusaetzlicher Faktor fuer rein rote Lampen (Signale; sie faerbten die Halle ganz rot)

python fab_lights_scale.py <lights-1zu1.sqs> <lights.sqs> [massstab]
"""
import re
import sys
from pathlib import Path

POS = re.compile(r"\[(-?\d+(?:\.\d+)?), (-?\d+(?:\.\d+)?), (-?\d+(?:\.\d+)?)\](?=, \[)")


def scale(text, s):
    if "OP_FAB_LICHT" in text:
        raise SystemExit("schon umgerechnet (OP_FAB_LICHT steht drin) -- die 1:1-Fassung angeben")
    n = [0]

    def f(m):
        n[0] += 1
        return "[" + ", ".join(f"{float(v) * s:.3f}" for v in m.groups()) + "]"
    out = POS.sub(f, text)
    out = re.sub(r"\(_c select (\d)\) \* 0\.2\b", r"(_c select \1) * OP_FAB_LICHT_AMB", out)
    out = out.replace("_l setLightBrightness (_c select 3)",
                      "_f = OP_FAB_LICHT\n?((_c select 1) == 0 && (_c select 2) == 0): _f = OP_FAB_LICHT * OP_FAB_LICHT_ROT\n"
                      "_l setLightBrightness ((_c select 3) * _f)")
    # 12.11.: mehrere Anlagen je Mission -- die Listen wachsen je Aufruf, statt neu zu beginnen
    for v in ("OP_TK_LAMPS", "OP_TK_LB", "OP_TK_LC"):
        out = re.sub(rf"^{v} = \[\]$", f'?(isNil "{v}"): {v} = []', out, flags=re.M)
    head = (f"; Umgerechnet von fab_lights_scale.py: Lagen x {s:g} (Massstab der Anlage), Helligkeit x OP_FAB_LICHT,\n"
            "; Umgebungsanteil OP_FAB_LICHT_AMB (vorbelegt in aufbau.sqs).\n")
    return head + out, n[0]


if __name__ == "__main__":
    src, dst = Path(sys.argv[1]), Path(sys.argv[2])
    s = float(sys.argv[3]) if len(sys.argv) > 3 else 1.2
    txt, n = scale(src.read_text(encoding="latin-1"), s)
    if "OP_FAB_LICHT_AMB" not in txt or "OP_FAB_LICHT_ROT" not in txt:
        raise SystemExit("Muster fuer Helligkeit/Umgebung nicht gefunden -- lights.sqs hat sich geaendert")
    dst.write_text(txt, encoding="latin-1", newline="\r\n")
    print(f"{n} Lampen umgerechnet (x {s:g}) -> {dst}")
