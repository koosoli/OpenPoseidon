"""Open Poseidon's own arsenal tab icons (engine/Poseidon/UI/OPArsenal): white silhouettes on a
transparent ground, drawn here from simple shapes (own work, CC0), tinted by the engine (blue when
selected). One per arsenal category, the order of OPArsenalCatalog's Category enum.

    python make_arsenal_icons.py <out dir>     # writes <name>.png and <name>.paa (DXT5) per icon

Needs Pillow and numpy; the PAA is written by paa_dxt5.py beside this script.
"""

import sys
from pathlib import Path

from PIL import Image, ImageDraw

sys.path.insert(0, str(Path(__file__).resolve().parent))
import paa_dxt5  # noqa: E402

S = 256  # drawn at 4x, saved at 64x64
W = (255, 255, 255, 255)


def canvas():
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    return img, ImageDraw.Draw(img)


def rifle(d):
    d.rectangle([20, 104, 200, 124], fill=W)          # barrel + receiver
    d.rectangle([200, 110, 240, 118], fill=W)         # muzzle
    d.polygon([(20, 104), (20, 150), (60, 150), (70, 124)], fill=W)  # stock
    d.polygon([(110, 124), (128, 124), (122, 170), (104, 170)], fill=W)  # magazine
    d.polygon([(84, 124), (98, 124), (94, 154), (80, 154)], fill=W)  # grip
    d.rectangle([110, 90, 160, 102], fill=W)          # sight rail


def launcher(d):
    d.rectangle([16, 102, 230, 132], fill=W)
    d.polygon([(230, 96), (248, 117), (230, 138)], fill=W)
    d.rectangle([90, 132, 104, 168], fill=W)
    d.rectangle([140, 132, 154, 160], fill=W)
    d.rectangle([60, 86, 90, 102], fill=W)


def handgun(d):
    d.rectangle([50, 90, 200, 120], fill=W)
    d.polygon([(70, 120), (110, 120), (100, 200), (56, 200)], fill=W)
    d.rectangle([116, 120, 130, 140], fill=W)


def uniform(d):
    d.polygon([(90, 40), (166, 40), (226, 90), (200, 120), (176, 100), (176, 220), (80, 220), (80, 100),
               (56, 120), (30, 90)], fill=W)
    d.polygon([(108, 40), (148, 40), (128, 70)], fill=(0, 0, 0, 0))


def vest(d):
    d.polygon([(70, 40), (110, 40), (128, 80), (146, 40), (186, 40), (200, 220), (56, 220)], fill=W)
    for y in (130, 175):
        d.rectangle([78, y, 112, y + 30], fill=(0, 0, 0, 0))
        d.rectangle([144, y, 178, y + 30], fill=(0, 0, 0, 0))
        d.rectangle([82, y + 4, 108, y + 26], fill=W)
        d.rectangle([148, y + 4, 174, y + 26], fill=W)


def backpack(d):
    d.rounded_rectangle([60, 50, 196, 226], radius=30, fill=W)
    d.rounded_rectangle([86, 120, 170, 200], radius=14, fill=(0, 0, 0, 0))
    d.rounded_rectangle([92, 126, 164, 194], radius=10, fill=W)
    d.arc([96, 20, 160, 80], 180, 360, fill=W, width=12)


def headgear(d):
    d.pieslice([40, 50, 216, 226], 180, 360, fill=W)
    d.rectangle([30, 134, 226, 152], fill=W)


def goggles(d):
    d.rounded_rectangle([24, 96, 118, 160], radius=24, fill=W)
    d.rounded_rectangle([138, 96, 232, 160], radius=24, fill=W)
    d.rectangle([110, 112, 146, 128], fill=W)


def nvg(d):
    d.rounded_rectangle([60, 70, 196, 120], radius=12, fill=W)
    d.rectangle([76, 120, 116, 200], fill=W)
    d.rectangle([140, 120, 180, 200], fill=W)
    d.rectangle([120, 40, 136, 70], fill=W)


def binocular(d):
    d.rounded_rectangle([40, 70, 112, 210], radius=20, fill=W)
    d.rounded_rectangle([144, 70, 216, 210], radius=20, fill=W)
    d.rectangle([112, 110, 144, 140], fill=W)


def linked(d):  # compass
    d.ellipse([36, 36, 220, 220], outline=W, width=16)
    d.polygon([(128, 60), (150, 128), (128, 196), (106, 128)], fill=W)


def optic(d):
    d.rectangle([30, 110, 226, 140], fill=W)
    d.ellipse([16, 96, 70, 154], fill=W)
    d.ellipse([186, 96, 240, 154], fill=W)
    d.rectangle([100, 140, 116, 170], fill=W)
    d.rectangle([150, 140, 166, 170], fill=W)


def pointer(d):  # flashlight
    d.rectangle([40, 108, 170, 148], fill=W)
    d.polygon([(170, 96), (222, 80), (222, 176), (170, 160)], fill=W)


def muzzle(d):  # suppressor
    d.rounded_rectangle([30, 100, 226, 156], radius=20, fill=W)
    for x in (80, 130, 180):
        d.rectangle([x, 100, x + 6, 156], fill=(0, 0, 0, 0))


def bipod(d):
    d.rectangle([40, 70, 216, 92], fill=W)
    d.line([(128, 92), (60, 220)], fill=W, width=16)
    d.line([(128, 92), (196, 220)], fill=W, width=16)


def magazine(d):
    d.polygon([(96, 40), (160, 40), (176, 220), (112, 220)], fill=W)
    d.rectangle([92, 28, 164, 40], fill=W)


def throwable(d):  # grenade
    d.ellipse([60, 80, 196, 230], fill=W)
    d.rectangle([108, 50, 156, 84], fill=W)
    d.arc([140, 20, 210, 90], 90, 300, fill=W, width=12)


def item(d):  # first aid
    d.rounded_rectangle([40, 60, 216, 210], radius=20, fill=W)
    d.rectangle([116, 84, 140, 186], fill=(0, 0, 0, 0))
    d.rectangle([76, 123, 180, 147], fill=(0, 0, 0, 0))


def face(d):  # head and shoulders
    d.ellipse([84, 30, 172, 130], fill=W)
    d.pieslice([40, 140, 216, 316], 180, 360, fill=W)


def voice(d):  # speaker with sound waves
    d.rectangle([40, 100, 80, 156], fill=W)
    d.polygon([(80, 100), (130, 60), (130, 196), (80, 156)], fill=W)
    d.arc([110, 88, 170, 168], 300, 60, fill=W, width=14)
    d.arc([110, 58, 220, 198], 300, 60, fill=W, width=14)


ICONS = [
    ("primary", rifle), ("launcher", launcher), ("handgun", handgun), ("uniform", uniform), ("vest", vest),
    ("backpack", backpack), ("headgear", headgear), ("goggles", goggles), ("nightvision", nvg),
    ("binocular", binocular), ("optic", optic), ("muzzle", muzzle), ("pointer", pointer), ("bipod", bipod),
    ("linkeditem", linked), ("magazine", magazine), ("throwable", throwable), ("item", item),
    ("face", face), ("voice", voice),
]


def main():
    out = Path(sys.argv[1] if len(sys.argv) > 1 else ".")
    out.mkdir(parents=True, exist_ok=True)
    for name, draw in ICONS:
        img, d = canvas()
        draw(d)
        small = img.resize((64, 64), Image.LANCZOS)
        png = out / f"{name}.png"
        small.save(png)
        paa_dxt5.write_paa(png, out / f"{name}.paa")
        print(name)


if __name__ == "__main__":
    main()
