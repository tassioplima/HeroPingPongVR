#!/usr/bin/env python3
"""Gera as imagens do cadastro do app no Meta Horizon Developer Dashboard a partir da key art.

Na biblioteca do Quest, apps VR mostram a arte do cadastro (nao o ic_launcher do APK). Saida em
docs/media/store/:
  icon_512.png               512x512    (Icon)
  cover_landscape_2560.png   2560x1440  (Cover Art Landscape)
  cover_square_1440.png      1440x1440  (Cover Art Square)
  cover_portrait_1008.png    1008x1440  (Cover Art Portrait)
  hero_3000x900.png          3000x900   (Hero Art)
Uso: python scripts/generate_store_art.py
"""
import os

from PIL import Image, ImageFilter

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(REPO, "docs", "media", "key_art.png")
OUT = os.path.join(REPO, "docs", "media", "store")

# Centro do assunto (raquete + bola de fogo) na key art 1344x756 - o mesmo usado no icone
SUBJECT_CX, SUBJECT_CY = 946, 478
ICON_CROP = (668, 200, 1224, 756)


def crop_aspect(im: Image.Image, aspect: float, cx: float, cy: float) -> Image.Image:
    """Maior recorte com a proporcao pedida, centrado no assunto e limitado a imagem."""
    w, h = im.size
    cw, ch = (w, w / aspect) if w / h < aspect else (h * aspect, h)
    cw, ch = min(cw, w), min(ch, h)
    x0 = min(max(cx - cw / 2, 0), w - cw)
    y0 = min(max(cy - ch / 2, 0), h - ch)
    return im.crop((int(round(x0)), int(round(y0)), int(round(x0 + cw)), int(round(y0 + ch))))


def upscale(im: Image.Image, size: tuple) -> Image.Image:
    out = im.resize(size, Image.LANCZOS)
    # leve nitidez para compensar a ampliacao da arte original (1344x756)
    return out.filter(ImageFilter.UnsharpMask(radius=2, percent=60, threshold=3))


def main() -> None:
    os.makedirs(OUT, exist_ok=True)
    im = Image.open(SRC).convert("RGB")
    jobs = {
        "icon_512.png": (im.crop(ICON_CROP), (512, 512)),
        "cover_landscape_2560.png": (crop_aspect(im, 16 / 9, im.width / 2, im.height / 2), (2560, 1440)),
        "cover_square_1440.png": (crop_aspect(im, 1.0, SUBJECT_CX, SUBJECT_CY), (1440, 1440)),
        "cover_portrait_1008.png": (crop_aspect(im, 1008 / 1440, SUBJECT_CX, SUBJECT_CY), (1008, 1440)),
        "hero_3000x900.png": (crop_aspect(im, 3000 / 900, im.width / 2, SUBJECT_CY), (3000, 900)),
    }
    for name, (src, size) in jobs.items():
        upscale(src, size).save(os.path.join(OUT, name), optimize=True)
        print(f"{name}: {size[0]}x{size[1]}")


if __name__ == "__main__":
    main()
