# Draws the icons of the AI window (paperclip, thumbs up/down and their grey "already rated" variants)
# and writes classic BMP-format .ico files (16 and 24 px, 32-bit with alpha) - they load on every Windows
# from Server 2008 R2 on. Run: python make_icons.py (needs Pillow); the .ico files are committed.
import os, struct
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
S = 96  # drawing canvas, scaled down with antialiasing


def thumb(color):
    im = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    # cuff
    d.rounded_rectangle((8, 44, 26, 88), 4, fill=color)
    # palm with fingers
    d.rounded_rectangle((32, 42, 84, 88), 12, fill=color)
    for y in (50, 61, 72):
        d.line((58, y, 84, y), fill=(255, 255, 255, 255), width=3)
    # thumb going up
    d.rounded_rectangle((34, 8, 54, 52), 10, fill=color)
    d.polygon([(34, 40), (54, 26), (62, 46), (40, 52)], fill=color)
    return im


def clip(color):
    im = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    w = 8
    # outer loop
    d.arc((26, 4, 70, 40), 180, 360, fill=color, width=w)
    d.line((30, 22, 30, 72), fill=color, width=w)
    d.line((66, 22, 66, 62), fill=color, width=w)
    d.arc((30, 52, 66, 90), 0, 180, fill=color, width=w)
    # inner loop
    d.arc((38, 52, 58, 72), 0, 180, fill=color, width=w)
    d.line((42, 30, 42, 62), fill=color, width=w)
    d.line((54, 30, 54, 62), fill=color, width=w)
    d.arc((42, 22, 54, 38), 180, 360, fill=color, width=w)
    im = im.rotate(-35, resample=Image.BICUBIC, center=(S / 2, S / 2))
    return im


def write_ico(path, img):
    entries, datas = [], []
    for n in (16, 24):
        im = img.resize((n, n), Image.LANCZOS)
        px = im.load()
        xor = bytearray()
        for y in range(n - 1, -1, -1):  # bottom-up
            for x in range(n):
                r, g, b, a = px[x, y]
                xor += bytes((b, g, r, a))
        row = ((n + 31) // 32) * 4
        andm = bytearray()
        for y in range(n - 1, -1, -1):
            bits = bytearray(row)
            for x in range(n):
                if px[x, y][3] == 0:
                    bits[x // 8] |= 0x80 >> (x % 8)
            andm += bits
        hdr = struct.pack('<IiiHHIIiiII', 40, n, n * 2, 1, 32, 0, len(xor) + len(andm), 0, 0, 0, 0)
        datas.append(hdr + bytes(xor) + bytes(andm))
        entries.append(n)
    off = 6 + 16 * len(entries)
    out = struct.pack('<HHH', 0, 1, len(entries))
    for n, data in zip(entries, datas):
        out += struct.pack('<BBBBHHII', n, n, 0, 0, 1, 32, len(data), off)
        off += len(data)
    for data in datas:
        out += data
    open(path, 'wb').write(out)


GREEN, RED, GREY, BLUE = (46, 150, 80, 255), (205, 70, 60, 255), (190, 190, 190, 255), (70, 90, 140, 255)
up = thumb(GREEN)
write_ico(os.path.join(HERE, 'up.ico'), up)
write_ico(os.path.join(HERE, 'down.ico'), thumb(RED).transpose(Image.FLIP_TOP_BOTTOM))
write_ico(os.path.join(HERE, 'up_gray.ico'), thumb(GREY))
write_ico(os.path.join(HERE, 'down_gray.ico'), thumb(GREY).transpose(Image.FLIP_TOP_BOTTOM))
write_ico(os.path.join(HERE, 'clip.ico'), clip(BLUE))
# preview for a look: 4x of the 16 and 24 px sizes
prev = Image.new('RGBA', (5 * 110, 220), (255, 255, 255, 255))
for i, (name, im) in enumerate([('up', up), ('down', thumb(RED).transpose(Image.FLIP_TOP_BOTTOM)), ('upg', thumb(GREY)),
                                ('downg', thumb(GREY).transpose(Image.FLIP_TOP_BOTTOM)), ('clip', clip(BLUE))]):
    for j, n in enumerate((16, 24)):
        s = im.resize((n, n), Image.LANCZOS).resize((n * 4, n * 4), Image.NEAREST)
        prev.alpha_composite(s, (i * 110 + 5, j * 105 + 5))
prev.save(os.path.join(HERE, 'preview.png'))
print('ok')
