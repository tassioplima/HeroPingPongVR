"""Gera o icone do Hero Ping Pong VR a partir da key art do jogo.

Recorta o momento do impacto (raquete vermelha + bola de fogo com aneis de vento) da
key art em docs/media/key_art.png e exporta os icones de launcher Android/Quest.

Uso:  python scripts/generate_icon.py [caminho/da/key_art]
Saida: app/src/main/res/mipmap-*/ic_launcher.png, ic_launcher_round.png
       docs/media/icon_512.png
"""
import os
import sys

from PIL import Image, ImageDraw, ImageEnhance

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_ART = os.path.join(ROOT, "docs", "media", "key_art.png")

# Recorte quadrado (em coordenadas da key art 1344x756) centrado no impacto bola/raquete
CROP_1344 = (668, 200, 1224, 756)


def load_crop(path):
    art = Image.open(path).convert("RGB")
    sx = art.width / 1344.0
    sy = art.height / 756.0
    x0, y0, x1, y1 = CROP_1344
    box = (int(x0 * sx), int(y0 * sy), int(x1 * sx), int(y1 * sy))
    side = min(box[2] - box[0], box[3] - box[1])
    img = art.crop((box[0], box[1], box[0] + side, box[1] + side))
    # Leve reforco de cor/contraste para ler bem em tamanho pequeno
    img = ImageEnhance.Color(img).enhance(1.12)
    img = ImageEnhance.Contrast(img).enhance(1.06)
    return img.resize((1024, 1024), Image.LANCZOS)


def masked(img, size, shape):
    out = img.resize((size, size), Image.LANCZOS).convert("RGBA")
    m = Image.new("L", (size, size), 0)
    d = ImageDraw.Draw(m)
    if shape == "round":
        d.ellipse([0, 0, size - 1, size - 1], fill=255)
    else:
        d.rounded_rectangle([0, 0, size - 1, size - 1], radius=int(size * 0.18), fill=255)
    out.putalpha(m)
    return out


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_ART
    art = load_crop(src)
    sizes = {"mdpi": 48, "hdpi": 72, "xhdpi": 96, "xxhdpi": 144, "xxxhdpi": 192}
    for dpi, px in sizes.items():
        d = os.path.join(ROOT, "app", "src", "main", "res", f"mipmap-{dpi}")
        os.makedirs(d, exist_ok=True)
        masked(art, px, "square").save(os.path.join(d, "ic_launcher.png"))
        masked(art, px, "round").save(os.path.join(d, "ic_launcher_round.png"))
    media = os.path.join(ROOT, "docs", "media")
    os.makedirs(media, exist_ok=True)
    art.resize((512, 512), Image.LANCZOS).save(os.path.join(media, "icon_512.png"))
    print("icons written from", src)


if __name__ == "__main__":
    main()
