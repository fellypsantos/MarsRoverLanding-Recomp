"""Draws the launcher's icon: an original picture (no game art) of a capsule
descending under its parachute towards Mars.

Usage:
    python scripts/gen_icon.py <out .ico> [<preview .png>]

Needs Pillow. Drawn at 1024 px and scaled down for each icon size.
"""
import math
import random
import sys

from PIL import Image, ImageDraw, ImageFilter

S = 1024


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(len(a)))


def radial(size, center, radius, inner, outer):
    img = Image.new("RGBA", (size, size))
    px = img.load()
    cx, cy = center
    for y in range(size):
        for x in range(size):
            d = min(1.0, math.hypot(x - cx, y - cy) / radius)
            px[x, y] = lerp(inner, outer, d)
    return img


def draw_icon():
    # Space: rounded square with a soft violet-to-navy gradient and stars.
    bg = radial(S, (S * 0.30, S * 0.20), S * 1.1, (40, 30, 70, 255), (8, 9, 20, 255))
    d = ImageDraw.Draw(bg)
    rnd = random.Random(7)
    for _ in range(70):
        x, y = rnd.uniform(0, S), rnd.uniform(0, S * 0.65)
        r = rnd.choice([2, 2, 3, 4])
        a = rnd.randint(120, 255)
        d.ellipse([x - r, y - r, x + r, y + r], fill=(255, 255, 255, a))

    # Mars: a big lit sphere rising from the bottom right.
    mc, mr = (S * 0.66, S * 1.02), S * 0.62
    mars = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    mp = mars.load()
    lx, ly, lz = -0.55, -0.70, 0.45  # light from the upper left
    ln = math.sqrt(lx * lx + ly * ly + lz * lz)
    lx, ly, lz = lx / ln, ly / ln, lz / ln
    for y in range(S):
        for x in range(S):
            dx, dy = (x - mc[0]) / mr, (y - mc[1]) / mr
            r2 = dx * dx + dy * dy
            if r2 > 1:
                continue
            dz = math.sqrt(1 - r2)
            lit = max(0.0, dx * lx + dy * ly + dz * lz)
            # Bands of terrain colour.
            band = 0.5 + 0.5 * math.sin(dy * 9 + math.sin(dx * 5) * 1.5)
            base = lerp((196, 78, 34), (226, 116, 56), band)
            shade = 0.18 + 0.95 * lit ** 0.9
            col = tuple(min(255, int(c * shade)) for c in base)
            mp[x, y] = col + (255,)
    craters = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    md = ImageDraw.Draw(craters)
    for cx, cy, r in [(0.58, 0.58, 0.035), (0.72, 0.70, 0.025), (0.52, 0.82, 0.03), (0.86, 0.56, 0.02)]:
        x, y, rr = cx * S, cy * S, r * S
        md.ellipse([x - rr, y - rr * 0.7, x + rr, y + rr * 0.7], fill=(110, 36, 14, 90))
    alpha = mars.getchannel("A")
    mars = Image.alpha_composite(mars, craters.filter(ImageFilter.GaussianBlur(3)))
    mars.putalpha(alpha)
    mask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(mask).ellipse([mc[0] - mr, mc[1] - mr, mc[0] + mr, mc[1] + mr], fill=255)
    mars.putalpha(Image.composite(mars.getchannel("A"), Image.new("L", (S, S), 0), mask))
    # Thin atmosphere glow on the lit rim.
    glow = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    ImageDraw.Draw(glow).ellipse([mc[0] - mr - 14, mc[1] - mr - 14, mc[0] + mr + 14, mc[1] + mr + 14],
                                 outline=(255, 150, 90, 200), width=22)
    glow = glow.filter(ImageFilter.GaussianBlur(14))
    bg = Image.alpha_composite(bg, glow)
    bg = Image.alpha_composite(bg, mars)

    # Capsule under its parachute, upper left.
    fg = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    f = ImageDraw.Draw(fg)
    px, py, pw, ph = S * 0.35, S * 0.42, S * 0.46, S * 0.28  # canopy centre/size
    capsule = (S * 0.35, S * 0.68)
    # Suspension lines.
    box = [px - pw / 2, py - ph, px + pw / 2, py + ph * 0.25]
    rim_y = (box[1] + box[3]) / 2
    for t in (-0.47, -0.24, 0.0, 0.24, 0.47):
        f.line([(px + t * pw, rim_y), capsule], fill=(235, 235, 240, 230), width=9)
    # Canopy: a dome in orange and white gores, like the real parachutes.
    gores = 8
    for i in range(gores):
        a0 = 180 + i * 180 / gores
        a1 = 180 + (i + 1) * 180 / gores
        f.pieslice(box, a0, a1, fill=(241, 108, 48, 255) if i % 2 else (248, 246, 240, 255))
    # Capsule: heat shield cone seen from the side.
    cx, cy = capsule
    w = S * 0.20
    f.polygon([(cx - w * 0.30, cy - w * 0.05), (cx + w * 0.30, cy - w * 0.05),
               (cx + w * 0.55, cy + w * 0.40), (cx - w * 0.55, cy + w * 0.40)], fill=(225, 228, 235, 255))
    f.rounded_rectangle([cx - w * 0.62, cy + w * 0.36, cx + w * 0.62, cy + w * 0.55], radius=w * 0.08,
                        fill=(150, 156, 170, 255))
    f.rectangle([cx - w * 0.18, cy - w * 0.16, cx + w * 0.18, cy - w * 0.04], fill=(200, 204, 214, 255))
    shadow = fg.filter(ImageFilter.GaussianBlur(10))
    sp = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    sp.paste((0, 0, 0, 140), (8, 12), shadow.getchannel("A"))
    bg = Image.alpha_composite(bg, sp)
    bg = Image.alpha_composite(bg, fg)

    # Rounded square outline of the icon.
    rmask = Image.new("L", (S, S), 0)
    ImageDraw.Draw(rmask).rounded_rectangle([0, 0, S - 1, S - 1], radius=S * 0.20, fill=255)
    out = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    out.paste(bg, (0, 0), rmask)
    return out


def main():
    icon = draw_icon()
    sizes = [256, 128, 64, 48, 32, 24, 16]
    frames = [icon.resize((s, s), Image.LANCZOS) for s in sizes]
    frames[0].save(sys.argv[1], format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[1:])
    if len(sys.argv) > 2:
        preview = Image.new("RGBA", (256 + 128 + 64 + 48 + 32 + 16 + 60, 256), (40, 40, 48, 255))
        x = 0
        for fr in frames[:-1]:
            preview.paste(fr, (x, 256 - fr.size[1]), fr)
            x += fr.size[0] + 10
        preview.save(sys.argv[2])
    print("icon written")


if __name__ == "__main__":
    main()
