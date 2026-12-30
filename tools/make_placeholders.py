import math
import random
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageFilter, ImageFont
except ImportError:
    Image = None

ROOT = Path(__file__).resolve().parent.parent
ICON_DIR = ROOT / "share" / "icons"
WALLPAPER_DIR = ROOT / "share" / "wallpapers"
SS = 4
ICON_SIZE = 64
WHITE = (255, 255, 255, 255)
SOFT = (255, 255, 255, 225)

ICONS = {
    "files": ((250, 204, 21), (250, 204, 21)),
    "notes": ((255, 255, 255), (255, 255, 255)),
    "term": ((51, 65, 85), (51, 65, 85)),
    "tasks": ((5, 150, 105), (5, 150, 105)),
    "image_viewer": ((124, 58, 237), (124, 58, 237)),
    "snake": ((22, 163, 74), (22, 163, 74)),
    "tetris": ((79, 70, 229), (79, 70, 229)),
    "pong": ((14, 165, 233), (14, 165, 233)),
    "start": ((124, 58, 237), (124, 58, 237)),
    "folder": ((217, 119, 6), (217, 119, 6)),
    "file": ((100, 116, 139), (100, 116, 139)),
    "file-text": ((2, 132, 199), (2, 132, 199)),
    "file-image": ((147, 51, 234), (147, 51, 234)),
    "home": ((234, 88, 12), (234, 88, 12)),
    "trash": ((71, 85, 105), (71, 85, 105)),
    "settings": ((71, 85, 105), (71, 85, 105)),
    "software": ((234, 88, 12), (234, 88, 12)),
    "browser": ((2, 132, 199), (2, 132, 199)),
    "wallpaper": ((2, 132, 199), (2, 132, 199)),
    "power": ((220, 38, 38), (220, 38, 38)),
    "user": ((37, 99, 235), (37, 99, 235)),
    "documents": ((37, 99, 235), (37, 99, 235)),
    "spreadsheet": ((22, 163, 74), (22, 163, 74)),
    "calendar": ((220, 38, 38), (220, 38, 38)),
    "contacts": ((124, 58, 237), (124, 58, 237)),
    "music": ((219, 39, 119), (219, 39, 119)),
    "pdfviewer": ((185, 28, 28), (185, 28, 28)),
    "mail": ((2, 132, 199), (2, 132, 199)),
    "backup": ((13, 148, 136), (13, 148, 136)),
}


def font(size):
    candidates = [
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
    ]
    for candidate in candidates:
        if Path(candidate).exists():
            return ImageFont.truetype(candidate, size)
    return ImageFont.load_default()


def lerp(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


def gradient(size, top, bottom, diagonal=True):
    small = Image.new("RGB", (64, 64))
    pixels = []
    for y in range(64):
        for x in range(64):
            t = (x + y) / 126 if diagonal else y / 63
            pixels.append(lerp(top, bottom, t))
    small.putdata(pixels)
    return small.resize(size, Image.BICUBIC)


def s(value):
    return value * SS


def box(x0, y0, x1, y1):
    return [s(x0), s(y0), s(x1), s(y1)]


def draw_folder(d, fill=WHITE):
    d.rounded_rectangle(box(13, 20, 51, 48), radius=s(4), fill=fill)
    d.rounded_rectangle(box(13, 15, 32, 24), radius=s(4), fill=fill)
    d.rectangle(box(13, 20, 32, 24), fill=fill)


def draw_page(d, fill=WHITE):
    d.polygon([(s(20), s(13)), (s(38), s(13)), (s(46), s(21)), (s(46), s(51)), (s(20), s(51))], fill=fill)
    d.polygon([(s(38), s(13)), (s(38), s(21)), (s(46), s(21))], fill=(203, 213, 225, 255))


def draw_picture(d, x0, y0, x1, y1, sky, ground):
    d.rounded_rectangle(box(x0, y0, x1, y1), radius=s(3), fill=sky)
    cx = x0 + (x1 - x0) * 0.72
    cy = y0 + (y1 - y0) * 0.3
    r = (x1 - x0) * 0.11
    d.ellipse(box(cx - r, cy - r, cx + r, cy + r), fill=(253, 224, 71, 255))
    d.polygon([(s(x0 + 2), s(y1 - 2)), (s(x0 + (x1 - x0) * 0.38), s(y0 + (y1 - y0) * 0.45)),
               (s(x0 + (x1 - x0) * 0.62), s(y1 - 2))], fill=ground)
    d.polygon([(s(x0 + (x1 - x0) * 0.42), s(y1 - 2)), (s(x0 + (x1 - x0) * 0.72), s(y0 + (y1 - y0) * 0.55)),
               (s(x1 - 2), s(y1 - 2))], fill=ground)


def symbol(name, d):
    if name == "files":
        outline = (146, 64, 14, 255)
        d.rounded_rectangle(box(10, 18, 34, 28), radius=s(4), fill=(245, 158, 11, 255),
                            outline=outline, width=s(2))
        d.rounded_rectangle(box(10, 22, 54, 52), radius=s(5), fill=(250, 204, 21, 255),
                            outline=outline, width=s(2))
        d.rounded_rectangle(box(10, 30, 54, 52), radius=s(5), fill=(253, 224, 71, 255),
                            outline=outline, width=s(2))
        d.rectangle(box(12, 30, 52, 34), fill=(253, 224, 71, 255))
    elif name == "folder":
        draw_folder(d)
        d.rounded_rectangle(box(13, 25, 51, 48), radius=s(4), fill=(255, 255, 255, 190))
    elif name == "notes":
        outline = (51, 65, 85, 255)
        page = [(s(18), s(10)), (s(39), s(10)), (s(49), s(20)), (s(49), s(54)), (s(18), s(54))]
        d.polygon(page, fill=WHITE)
        d.line(page + [page[0]], fill=outline, width=int(s(2.5)), joint="curve")
        d.polygon([(s(39), s(10)), (s(39), s(20)), (s(49), s(20))], fill=(203, 213, 225, 255),
                  outline=outline, width=s(2))
        for i, width in enumerate((19, 21, 15)):
            y = 28 + i * 8
            d.rounded_rectangle(box(24, y, 24 + width, y + 3.5), radius=s(1.75),
                                fill=(37, 99, 235, 255))
    elif name == "term":
        d.rounded_rectangle(box(12, 16, 52, 48), radius=s(4), fill=(2, 6, 23, 255))
        d.line([(s(19), s(26)), (s(27), s(32)), (s(19), s(38))], fill=(74, 222, 128, 255), width=s(3), joint="curve")
        d.rounded_rectangle(box(30, 37, 42, 40), radius=s(1.5), fill=WHITE)
        for i, color in enumerate(((248, 113, 113, 255), (251, 191, 36, 255), (74, 222, 128, 255))):
            cx = 18 + i * 6
            d.ellipse(box(cx - 2, 19, cx + 2, 23), fill=color)
    elif name == "tasks":
        d.rounded_rectangle(box(15, 11, 49, 53), radius=s(5), fill=(5, 150, 105, 255),
                            outline=(6, 78, 59, 255), width=s(2))
        for i in range(3):
            y = 20 + i * 11
            d.line([(s(20), s(y + 3)), (s(23.5), s(y + 6.5)), (s(29), s(y))], fill=WHITE, width=int(s(3.5)), joint="curve")
            d.rounded_rectangle(box(33, y + 1, 44, y + 5), radius=s(2), fill=WHITE)
    elif name == "image_viewer":
        d.rounded_rectangle(box(12, 15, 52, 49), radius=s(4), fill=WHITE)
        draw_picture(d, 16, 19, 48, 45, (186, 230, 253, 255), (109, 40, 217, 255))
    elif name == "snake":
        points = [(18, 44), (18, 34), (28, 34), (28, 24), (40, 24)]
        d.line([(s(x), s(y)) for x, y in points], fill=WHITE, width=s(7), joint="curve")
        for x, y in points:
            d.ellipse(box(x - 3.5, y - 3.5, x + 3.5, y + 3.5), fill=WHITE)
        d.ellipse(box(43, 18, 51, 26), fill=(248, 113, 113, 255))
        d.ellipse(box(45, 15, 50, 19), fill=(187, 247, 208, 255))
        d.ellipse(box(38, 21, 40.5, 23.5), fill=(21, 128, 61, 255))
    elif name == "tetris":
        blocks = [((16, 38), (56, 189, 248, 255)), ((26, 38), (56, 189, 248, 255)),
                  ((36, 38), (56, 189, 248, 255)), ((26, 28), (167, 139, 250, 255)),
                  ((16, 18), (251, 191, 36, 255)), ((26, 18), (251, 191, 36, 255)),
                  ((36, 18), (251, 191, 36, 255)), ((36, 28), (248, 113, 113, 255))]
        for (x, y), color in blocks:
            d.rounded_rectangle(box(x, y, x + 9, y + 9), radius=s(1.5), fill=color, outline=(255, 255, 255, 160), width=s(1))
    elif name == "pong":
        for y in range(10, 54, 9):
            d.rounded_rectangle(box(30.5, y, 33.5, y + 5), radius=s(1.5),
                                fill=(226, 232, 240, 255), outline=(51, 65, 85, 255), width=s(1))
        d.rounded_rectangle(box(6, 18, 16, 48), radius=s(4), fill=(14, 165, 233, 255),
                            outline=(12, 74, 110, 255), width=int(s(2.5)))
        d.rounded_rectangle(box(48, 13, 58, 43), radius=s(4), fill=(236, 72, 153, 255),
                            outline=(131, 24, 67, 255), width=int(s(2.5)))
        d.ellipse(box(24, 24, 40, 40), fill=(250, 204, 21, 255),
                  outline=(146, 64, 14, 255), width=int(s(2.5)))
        d.ellipse(box(28, 27.5, 33, 32.5), fill=(255, 255, 255, 220))
    elif name == "start":
        for i, color in enumerate(((125, 211, 252, 255), (167, 139, 250, 255),
                                   (52, 211, 153, 255), (251, 191, 36, 255))):
            x = 17 + (i % 2) * 16
            y = 17 + (i // 2) * 16
            d.rounded_rectangle(box(x, y, x + 14, y + 14), radius=s(4), fill=color)
    elif name == "file":
        draw_page(d)
    elif name == "file-text":
        draw_page(d)
        for i, width in enumerate((14, 16, 11)):
            y = 28 + i * 7
            d.rounded_rectangle(box(25, y, 25 + width, y + 3), radius=s(1.5), fill=WHITE)
    elif name == "file-image":
        draw_page(d)
        draw_picture(d, 24, 25, 43, 44, (186, 230, 253, 255), (124, 58, 237, 255))
    elif name == "home":
        d.polygon([(s(32), s(13)), (s(52), s(31)), (s(46), s(31)), (s(46), s(50)),
                   (s(18), s(50)), (s(18), s(31)), (s(12), s(31))], fill=WHITE)
        d.rounded_rectangle(box(27, 37, 37, 50), radius=s(2), fill=(194, 65, 12, 255))
    elif name == "trash":
        d.rounded_rectangle(box(17, 20, 47, 24), radius=s(2), fill=WHITE)
        d.rounded_rectangle(box(26, 14, 38, 20), radius=s(2), fill=WHITE)
        d.polygon([(s(20), s(27)), (s(44), s(27)), (s(42), s(50)), (s(22), s(50))], fill=WHITE)
        for x in (27, 32, 37):
            d.rounded_rectangle(box(x - 1, 31, x + 1, 45), radius=s(1), fill=(100, 116, 139, 255))
    elif name == "settings":
        cx, cy = 32, 32
        for i in range(8):
            angle = i * math.pi / 4
            x = cx + math.cos(angle) * 14
            y = cy + math.sin(angle) * 14
            d.rounded_rectangle(box(x - 3.5, y - 3.5, x + 3.5, y + 3.5), radius=s(2), fill=WHITE)
        d.ellipse(box(19, 19, 45, 45), fill=WHITE)
        d.ellipse(box(26, 26, 38, 38), fill=(51, 65, 85, 255))
    elif name == "software":
        outline = (124, 45, 18, 255)
        d.polygon([(s(32), s(10)), (s(54), s(21)), (s(32), s(32)), (s(10), s(21))],
                  fill=(251, 146, 60, 255), outline=outline, width=s(2))
        d.polygon([(s(10), s(21)), (s(32), s(32)), (s(32), s(54)), (s(10), s(43))],
                  fill=(234, 88, 12, 255), outline=outline, width=s(2))
        d.polygon([(s(54), s(21)), (s(32), s(32)), (s(32), s(54)), (s(54), s(43))],
                  fill=(14, 165, 233, 255), outline=(12, 74, 110, 255), width=s(2))
        d.line([(s(21), s(15.5)), (s(43), s(26.5))], fill=WHITE, width=s(3))
        d.line([(s(32), s(32)), (s(32), s(54))], fill=WHITE, width=s(2))
    elif name == "browser":
        outline = (12, 74, 110, 255)
        d.ellipse(box(11, 11, 53, 53), fill=(56, 189, 248, 255), outline=outline, width=s(2))
        d.ellipse(box(22, 11, 42, 53), outline=WHITE, width=s(2))
        d.line([(s(11), s(32)), (s(53), s(32))], fill=WHITE, width=s(2))
        d.arc(box(13, 18, 51, 46), start=20, end=160, fill=WHITE, width=s(2))
        d.arc(box(13, 18, 51, 46), start=200, end=340, fill=WHITE, width=s(2))
    elif name == "wallpaper":
        draw_picture(d, 13, 16, 51, 48, (224, 242, 254, 255), (29, 78, 216, 255))
        d.rounded_rectangle(box(13, 16, 51, 48), radius=s(4), outline=WHITE, width=s(3))
    elif name == "power":
        d.arc(box(17, 18, 47, 50), start=-55, end=235, fill=WHITE, width=s(5))
        d.rounded_rectangle(box(29.5, 13, 34.5, 31), radius=s(2.5), fill=WHITE)
    elif name == "user":
        d.ellipse(box(23, 14, 41, 32), fill=WHITE)
        d.pieslice(box(15, 30, 49, 58), start=180, end=360, fill=WHITE)
        d.rectangle(box(15, 44, 49, 51), fill=WHITE)

    elif name == "documents":
        draw_page(d)
        for i, width in enumerate((15, 17, 12)):
            y = 28 + i * 7
            d.rounded_rectangle(box(25, y, 25 + width, y + 3), radius=s(1.5), fill=WHITE)
    elif name == "spreadsheet":
        d.rounded_rectangle(box(13, 15, 51, 49), radius=s(3), fill=WHITE)
        for x in (25, 38):
            d.line([(s(x), s(15)), (s(x), s(49))], fill=(22, 163, 74, 255), width=s(2))
        for y in (26, 37):
            d.line([(s(13), s(y)), (s(51), s(y))], fill=(22, 163, 74, 255), width=s(2))
    elif name == "calendar":
        d.rounded_rectangle(box(13, 16, 51, 50), radius=s(4), fill=WHITE)
        d.rectangle(box(13, 16, 51, 27), fill=(220, 38, 38, 255))
        for x in (21, 32, 43):
            for y in (34, 43):
                d.ellipse(box(x - 2.5, y - 2.5, x + 2.5, y + 2.5), fill=(220, 38, 38, 255))
    elif name == "contacts":
        d.rounded_rectangle(box(17, 12, 49, 52), radius=s(4), fill=WHITE)
        d.ellipse(box(27, 19, 39, 31), fill=(124, 58, 237, 255))
        d.pieslice(box(22, 31, 44, 50), start=180, end=360, fill=(124, 58, 237, 255))
    elif name == "music":
        d.ellipse(box(16, 40, 30, 52), fill=WHITE)
        d.ellipse(box(38, 36, 52, 48), fill=WHITE)
        d.rectangle(box(27, 16, 31, 46), fill=WHITE)
        d.rectangle(box(49, 12, 53, 42), fill=WHITE)
        d.polygon([(s(27), s(16)), (s(53), s(12)), (s(53), s(21)), (s(27), s(25))], fill=WHITE)
    elif name == "pdfviewer":
        draw_page(d)
        d.rounded_rectangle(box(20, 36, 46, 47), radius=s(2), fill=(185, 28, 28, 255))
        d.text((s(24), s(37)), "PDF", font=font(int(s(8))), fill=WHITE)
    elif name == "mail":
        d.rounded_rectangle(box(10, 19, 54, 47), radius=s(4), fill=WHITE)
        d.line([(s(12), s(21)), (s(32), s(36)), (s(52), s(21))], fill=(2, 132, 199, 255), width=s(3), joint="curve")
    elif name == "backup":
        d.arc(box(15, 15, 49, 49), start=40, end=330, fill=WHITE, width=s(6))
        d.polygon([(s(48), s(12)), (s(55), s(27)), (s(40), s(26))], fill=WHITE)
        d.ellipse(box(27, 27, 37, 37), fill=WHITE)


def make_icon(name, top, bottom):
    size = ICON_SIZE * SS
    layer = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    ld = ImageDraw.Draw(layer)
    symbol(name, ld)
    if name not in ("files", "notes", "tasks", "pong", "software", "browser", "documents", "spreadsheet", "calendar", "contacts", "music", "pdfviewer", "mail", "backup"):
        pixels = layer.load()
        for y in range(size):
            for x in range(size):
                r, g, b, a = pixels[x, y]
                if a == 0:
                    continue
                if min(r, g, b) > 175 and max(r, g, b) - min(r, g, b) < 70:
                    pixels[x, y] = top + (a,)
    shadow = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    alpha = layer.split()[3].point(lambda value: value * 90 // 255)
    shadow.paste((15, 23, 42, 255), (0, int(s(1.5))), alpha)
    shadow = shadow.filter(ImageFilter.GaussianBlur(s(1.2)))
    art = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    art.alpha_composite(shadow)
    art.alpha_composite(layer)
    icon = art.resize((ICON_SIZE, ICON_SIZE), Image.LANCZOS)
    path = ICON_DIR / (name + ".png")
    icon.save(path, optimize=True)
    return path


def soft_orbs(image, orbs):
    overlay = Image.new("RGBA", image.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(overlay)
    for x, y, r, color in orbs:
        d.ellipse([x - r, y - r, x + r, y + r], fill=color)
    image.alpha_composite(overlay.filter(ImageFilter.GaussianBlur(90)))


def hills(image, layers):
    d = ImageDraw.Draw(image)
    width, height = image.size
    for base_y, amp, phase, color in layers:
        points = [(0, height)]
        for x in range(0, width + 32, 32):
            y = base_y + math.sin(x / width * math.pi * 2 + phase) * amp
            y += math.sin(x / width * math.pi * 5 + phase * 2) * amp * 0.35
            points.append((x, y))
        points.append((width, height))
        d.polygon(points, fill=color)


def make_wallpaper(name):
    width, height = 1024, 768
    rng = random.Random("japos-" + name)
    if name == "default":
        image = gradient((width, height), (30, 27, 75), (8, 47, 73)).convert("RGBA")
        soft_orbs(image, [(790, 150, 260, (56, 189, 248, 110)), (180, 620, 300, (167, 139, 250, 90)),
                          (520, 330, 180, (45, 212, 191, 60))])
        hills(image, [(560, 42, 0.4, (30, 41, 82, 150)), (640, 34, 2.1, (15, 23, 42, 190))])
    elif name == "dark":
        image = gradient((width, height), (2, 6, 23), (17, 24, 39)).convert("RGBA")
        soft_orbs(image, [(820, 620, 280, (76, 29, 149, 80)), (150, 140, 220, (8, 145, 178, 55))])
        d = ImageDraw.Draw(image)
        for _ in range(220):
            x, y = rng.uniform(0, width), rng.uniform(0, height * 0.8)
            r = rng.uniform(0.6, 2.0)
            alpha = rng.randint(40, 170)
            d.ellipse([x - r, y - r, x + r, y + r], fill=(255, 255, 255, alpha))
        hills(image, [(650, 26, 1.2, (0, 0, 0, 170))])
    elif name == "light":
        image = gradient((width, height), (224, 242, 254), (237, 233, 255)).convert("RGBA")
        soft_orbs(image, [(800, 150, 260, (125, 211, 252, 130)), (170, 630, 300, (196, 181, 253, 120)),
                          (540, 360, 180, (167, 243, 208, 110))])
        hills(image, [(580, 40, 0.8, (186, 230, 253, 160)), (660, 30, 2.6, (196, 181, 253, 150))])
    elif name == "nature":
        image = gradient((width, height), (125, 211, 252), (20, 83, 45), diagonal=False).convert("RGBA")
        soft_orbs(image, [(790, 140, 170, (253, 224, 71, 150)), (180, 260, 240, (255, 255, 255, 60))])
        d = ImageDraw.Draw(image)
        d.ellipse([716, 66, 864, 214], fill=(254, 240, 138, 235))
        hills(image, [(470, 46, 0.2, (21, 128, 61, 170)), (580, 38, 1.9, (22, 101, 52, 210)),
                      (670, 26, 3.4, (20, 83, 45, 255))])
        for x, y, scale in [(120, 612, 1.0), (205, 640, 0.75), (845, 626, 0.9), (925, 652, 0.7)]:
            d.rectangle([x - 5 * scale, y, x + 5 * scale, y + 42 * scale], fill=(69, 26, 3, 255))
            for i in range(3):
                w = (42 - i * 10) * scale
                base = y - i * 22 * scale
                d.polygon([(x - w, base), (x + w, base), (x, base - 36 * scale)],
                          fill=(20, 83, 45, 255))
    else:
        image = gradient((width, height), (76, 29, 149), (190, 24, 93)).convert("RGBA")
        overlay = Image.new("RGBA", (width, height), (0, 0, 0, 0))
        d = ImageDraw.Draw(overlay)
        bands = [((249, 115, 22, 120), -220), ((56, 189, 248, 90), 120), ((167, 139, 250, 110), 430)]
        for color, offset in bands:
            d.polygon([(offset, height), (offset + 420, 0), (offset + 620, 0), (offset + 200, height)], fill=color)
        for x, y, r in [(770, 210, 150), (250, 560, 110), (560, 430, 70)]:
            d.ellipse([x - r, y - r, x + r, y + r], outline=(255, 255, 255, 110), width=3)
            d.ellipse([x - r * 0.62, y - r * 0.62, x + r * 0.62, y + r * 0.62],
                      outline=(255, 255, 255, 70), width=2)
        image.alpha_composite(overlay.filter(ImageFilter.GaussianBlur(18)))
        soft_orbs(image, [(850, 640, 240, (251, 191, 36, 80)), (120, 120, 220, (45, 212, 191, 70))])
    path = WALLPAPER_DIR / (name + ".jpg")
    image.convert("RGB").save(path, quality=88, optimize=True, progressive=False)
    return path


def write_png(path, width, height, rows):
    import struct
    import zlib

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    raw = b"".join(b"\x00" + row for row in rows)
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 6))
    png += chunk(b"IEND", b"")
    path.write_bytes(png)
    return path


def fallback_pixel(name, top, x, y):
    if name == "files":
        if 10 <= x < 54 and 22 <= y < 52 or 10 <= x < 34 and 18 <= y < 28:
            edge = x < 12 or x >= 52 or y >= 50 or (y < 24 and x >= 32)
            return (146, 64, 14, 255) if edge else (250, 204, 21, 255)
        return (0, 0, 0, 0)
    if name == "notes":
        if 18 <= x < 49 and 10 <= y < 54:
            if x < 20 or x >= 47 or y < 12 or y >= 52:
                return (51, 65, 85, 255)
            if y in (28, 29, 36, 37, 44, 45) and 24 <= x < 43:
                return (37, 99, 235, 255)
            return (255, 255, 255, 255)
        return (0, 0, 0, 0)
    if name == "tasks":
        if 15 <= x < 49 and 11 <= y < 53:
            if y in (21, 22, 32, 33, 43, 44) and 33 <= x < 44:
                return (255, 255, 255, 255)
            if 20 <= x < 29 and y in (23, 24, 34, 35, 45, 46):
                return (255, 255, 255, 255)
            return (5, 150, 105, 255)
        return (0, 0, 0, 0)
    if name == "pong":
        if 6 <= x < 16 and 18 <= y < 48:
            return (14, 165, 233, 255)
        if 48 <= x < 58 and 13 <= y < 43:
            return (236, 72, 153, 255)
        if (x - 32) ** 2 + (y - 32) ** 2 < 64:
            return (250, 204, 21, 255)
        if 30 <= x < 34 and 10 <= y < 54 and y % 9 < 5:
            return (226, 232, 240, 255)
        return (0, 0, 0, 0)
    if 18 <= x < 46 and 18 <= y < 46:
        return top + (255,)
    return (0, 0, 0, 0)


def fallback_icon(name, top, bottom):
    rows = []
    for y in range(ICON_SIZE):
        row = bytearray()
        for x in range(ICON_SIZE):
            row += bytes(fallback_pixel(name, top, x, y))
        rows.append(bytes(row))
    return write_png(ICON_DIR / (name + ".png"), ICON_SIZE, ICON_SIZE, rows)


def fallback_wallpaper(name):
    palettes = {
        "default": ((30, 27, 75), (8, 47, 73)),
        "dark": ((2, 6, 23), (17, 24, 39)),
        "light": ((224, 242, 254), (237, 233, 255)),
        "nature": ((125, 211, 252), (20, 83, 45)),
        "abstract": ((76, 29, 149), (190, 24, 93)),
    }
    top, bottom = palettes[name]
    width, height = 1024, 768
    rows = []
    for y in range(height):
        row = bytearray()
        for x in range(width):
            color = lerp(top, bottom, (x + y) / (width + height))
            row += bytes(color + (255,))
        rows.append(bytes(row))
    return write_png(WALLPAPER_DIR / (name + ".png"), width, height, rows)


def fallback_main():
    print("Pillow not found, generating simple PNG placeholders with the standard library")
    for name, colors in ICONS.items():
        print(fallback_icon(name, colors[0], colors[1]).relative_to(ROOT))
    for name in ("default", "dark", "light", "nature", "abstract"):
        print(fallback_wallpaper(name).relative_to(ROOT))


def main():
    ICON_DIR.mkdir(parents=True, exist_ok=True)
    WALLPAPER_DIR.mkdir(parents=True, exist_ok=True)
    if Image is None:
        fallback_main()
        return
    for name, colors in ICONS.items():
        print(make_icon(name, colors[0], colors[1]).relative_to(ROOT))
    for name in ("default", "dark", "light", "nature", "abstract"):
        print(make_wallpaper(name).relative_to(ROOT))


if __name__ == "__main__":
    main()
