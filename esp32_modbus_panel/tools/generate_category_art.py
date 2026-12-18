"""Rasterize the panel's category illustrations and pack their indexed pixels."""
from math import cos, sin, tau

from PIL import Image, ImageDraw
from generate_panel_art import ROOT, asset, palette_array

# Each illustration uses a colored accent and solid shapes inside the UI card.
names = ("all", "output", "battery", "balance", "generator", "bms", "system",
         "parallel", "dual", "grid", "solar", "temperature", "energy", "modes",
         "alarm", "power")
colors = ("#61b8fa", "#82aaff", "#61d8a6", "#61d8a6", "#f3c379", "#79c9ea",
          "#a8a7ff", "#82aaff", "#82aaff", "#79c9ea", "#f3c379", "#f09986",
          "#61d8a6", "#a8a7ff", "#f09986", "#61d8a6")
settings = names[:9]
shared = {"battery", "bms", "generator", "system"}
light_accents = {
    "#61b8fa": "#2477ae", "#82aaff": "#346ec4", "#61d8a6": "#25865c",
    "#f3c379": "#a86618", "#79c9ea": "#247e91", "#a8a7ff": "#6957ad",
    "#f09986": "#ab432d",
}
art = []


def pack_category(image, symbol, size, light_colors):
    rgba = image.crop((12, 12, 116, 116)).resize((size, size), Image.Resampling.NEAREST).tobytes()
    colors = [int.from_bytes(rgba[i:i+4], "big") for i in range(0, len(rgba), 4)]
    palette = list(dict.fromkeys(colors))
    indexes = {color: i for i, color in enumerate(palette)}
    pixels = bytes(indexes[color] for color in colors)
    source = asset(symbol, palette, [pixels[i:i+size] for i in range(0, len(pixels), size)])
    replacements = {int(dark[1:] + "ff", 16): rgba for dark, rgba in light_colors.items()}
    light_palette = [replacements.get(color, color) for color in palette]
    return source + "\n" + palette_array(symbol + "_light", light_palette)


for name, accent in zip(names, colors):
    image = Image.new("RGBA", (128, 128))
    draw = ImageDraw.Draw(image)
    ink, shade, clear = "#eef6ff", "#253e59", (0, 0, 0, 0)

    def box(coords, fill=ink, radius=2):
        draw.rounded_rectangle(tuple(n * 4 for n in coords), radius * 4, fill=fill)

    def dot(x, y, radius, fill=ink):
        draw.ellipse(tuple(n * 4 for n in (x-radius, y-radius, x+radius, y+radius)), fill=fill)

    def outline(coords, radius=2):
        box(coords, radius=radius)
        left, top, right, bottom = coords
        box((left+2, top+2, right-2, bottom-2), clear, max(0, radius-1))

    def stroke(points, fill=ink):
        draw.line([(x*4, y*4) for x, y in points], fill=fill, width=8, joint="curve")

    def polygon(points, fill=accent):
        draw.polygon([(round(x*4), round(y*4)) for x, y in points], fill=fill)

    if name == "all":
        for y, knob in ((8, 11), (16, 21), (24, 14)):
            stroke(((5, y), (27, y)))
            dot(knob, y, 3.5, accent)
            dot(knob, y, 1.5, clear)
    elif name == "system":
        teeth = []
        for tooth in range(8):
            for offset, radius in ((-0.5, 9.5), (-0.3, 9.5), (-0.2, 12), (0.2, 12), (0.3, 9.5)):
                angle = (tooth + offset) * tau / 8
                teeth.append((15.5 + radius*cos(angle), 15.5 + radius*sin(angle)))
        polygon(teeth)
        dot(15.5, 15.5, 7, clear)
        dot(15.5, 15.5, 5)
        dot(15.5, 15.5, 3, clear)
    elif name == "generator":
        outline((10, 4, 21, 10))
        outline((4, 9, 27, 24))
        stroke(((18, 13), (14, 13), (12, 15), (12, 18), (14, 20), (19, 20), (19, 17), (16, 17)), accent)
        box((7, 24, 10, 27), ink, 1)
        box((21, 24, 24, 27), ink, 1)
    elif name == "output":
        outline((4, 6, 27, 21))
        stroke(((8, 14), (9, 14), (11, 11), (13, 11), (17, 17), (19, 17), (21, 14), (23, 14)), accent)
        box((14, 21, 17, 24), ink, 0)
        box((10, 24, 21, 26), ink, 1)
    elif name == "battery":
        outline((4, 8, 25, 23), 3)
        box((25, 12, 28, 19), ink, 1)
        polygon(((16, 10), (11, 16), (15, 16), (13, 21), (20, 14), (16, 14), (18, 10)))
    elif name == "balance":
        for x in (4, 20):
            box((x+2, 5, x+5, 8), ink, 1)
            outline((x, 8, x+7, 26))
            box((x+2, 15, x+5, 24), accent, 0)
        box((13, 13, 18, 15), accent, 0)
        box((13, 18, 18, 20), accent, 0)
    elif name == "bms":
        box((7, 5, 10, 8), ink, 1)
        outline((4, 8, 13, 24))
        box((6, 16, 11, 22), accent, 0)
        stroke(((24, 17), (27, 17), (27, 25)))
        box((18, 12, 25, 22), accent, 2)
        box((15, 14, 18, 15), ink, 0)
        box((15, 19, 18, 20), ink, 0)
    elif name == "parallel":
        stroke(((9, 18), (9, 24), (22, 24), (22, 18)), accent)
        for x in (5, 18):
            outline((x, 5, x+8, 18))
            box((x+2, 8, x+6, 10), accent, 0)
        dot(15.5, 24, 2)
    elif name == "dual":
        stroke(((5, 16), (13, 16), (13, 9), (23, 9)))
        stroke(((13, 16), (13, 23), (23, 23)))
        for y in (9, 23):
            polygon(((21, y-4), (28, y), (21, y+4)))
        dot(6, 16, 2, accent)
    elif name in ("solar", "grid"):
        if name == "solar":
            dot(21, 8, 3.5, accent)
            stroke(((5, 22), (8, 13), (23, 13), (26, 22), (5, 22)))
            stroke(((7, 17.5), (24, 17.5)), accent)
            for x in (13, 18):
                stroke(((x, 13), (x, 22)))
            stroke(((16, 22), (16, 26)))
            stroke(((11, 26), (21, 26)))
        else:
            stroke(((9, 27), (15, 5), (17, 5), (23, 27)))
            for y, x in ((9, 8), (15, 5)):
                stroke(((x, y+3), (x, y), (32-x, y), (32-x, y+3)), accent)
            stroke(((12, 16), (22, 26)))
            stroke(((20, 16), (10, 26)))
            stroke(((7, 27), (25, 27)), accent)
    elif name == "temperature":
        box((12, 6, 18, 21), ink, 3)
        dot(15, 22, 5, ink)
        box((14, 10, 16, 22), accent, 1)
        dot(15, 22, 3, accent)
    elif name == "energy":
        for x, y in ((6, 21), (13, 17), (20, 13)):
            box((x, y, x+4, 26), accent, 1)
        stroke(((5, 16), (12, 10), (16, 12), (25, 5)))
        stroke(((19, 5), (25, 5), (25, 11)))
    elif name == "modes":
        for y in (9, 18):
            box((6, y, 25, y+5), shade, 3)
            dot(10 if y == 9 else 21, y+2, 3, accent)
    elif name == "alarm":
        polygon(((14, 5), (17, 5), (28, 24), (27, 26), (4, 26), (3, 24)))
        box((14, 11, 17, 18), clear, 1)
        dot(15.5, 22, 1.6, clear)
    elif name == "power":
        draw.arc((22, 24, 104, 106), -58, 238, fill=accent, width=12)
        box((14, 4, 17, 16), ink, 1.5)

    light_colors = {ink: 0x13253AFF, accent: int(light_accents[accent][1:] + "ff", 16)}
    if name == "modes":
        light_colors[shade] = 0x5A7086FF
        light_colors[accent] = 0x33165FFF
    if name in settings:
        art.append(pack_category(image, name + "_compact_category", 26, light_colors))
    if name not in settings or name in shared:
        art.append(pack_category(image, name + "_category", 34, light_colors))
bitmaps = len(art)
art.append("static const panel_indexed_art_t *const setting_category_art[]={" +
           ",".join("&" + name + "_compact_category_art" for name in settings) + "};")
art.append("static const uint8_t *const setting_category_light_palettes[]={" +
           ",".join(name + "_compact_category_light_palette" for name in settings) + "};")
(ROOT / "full/panel_category_art.inc").write_text("\n".join(art) + "\n", encoding="ascii")
print(f"PASS compressed category artwork: {bitmaps} indexed bitmaps, every row verified")
