# Renders sce_sys/pic1.png (the system launch screen; pic0 is the home-screen background) as the first frame of the V2 splash
# (src/splash.cpp: SplashShow("Starting...", 0.1)), so the hand-over to the app is not visible.
import sys
from PIL import Image, ImageDraw, ImageFont

root = sys.argv[1] if len(sys.argv) > 1 else "."
W, H, ICON, IY = 1920, 1080, 300, 260
font_path = f"{root}/assets/fonts/NotoSans-Regular.ttf"

bg = Image.open(f"{root}/assets/images/background.png").convert("RGB").resize((W, H), Image.BILINEAR)
bg = bg.point(lambda v: v * 45 // 100)

icon = Image.open(f"{root}/assets/images/icon0.png").convert("RGBA").resize((ICON, ICON), Image.BILINEAR)
bg.paste(icon, ((W - ICON) // 2, IY), icon)

draw = ImageDraw.Draw(bg)

def centered(text, top, size, color):
    font = ImageFont.truetype(font_path, size)
    ascent = font.getmetrics()[0]
    width = sum(round(font.getlength(c)) for c in text)  # Font::Measure adds rounded advances
    draw.text((W // 2 - width // 2, top + ascent), text, font=font, fill=color, anchor="ls")

centered("FPKGi V2", IY + ICON + 30, 56, (240, 241, 246))
centered("Starting...", IY + ICON + 120, 28, (165, 171, 188))

bw, by = 600, IY + ICON + 180
bx = (W - bw) // 2
draw.rectangle([bx, by, bx + bw - 1, by + 7], fill=(45, 50, 64))
draw.rectangle([bx, by, bx + int(bw * 0.1) - 1, by + 7], fill=(0, 140, 255))

bg.save(f"{root}/sce_sys/pic1.png", optimize=True)
# The system shows pic1.dds (DXT1, no mipmaps) when present, so keep it in step:
#   convert sce_sys/pic1.png -define dds:compression=dxt1 -define dds:mipmaps=0 sce_sys/pic1.dds
#   (then copy the 128-byte DDS header of a Sony-built one, see build notes)
# Better (no banding): python3 tools/dither_dds.py sce_sys/pic1.png sce_sys/pic1.dds (same for pic0)
