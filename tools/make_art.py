import math, sys, os
import cairocffi as cairo
from PIL import Image

OUT = sys.argv[1]
os.makedirs(OUT + "/livearea/contents", exist_ok=True)

RED = (0.93, 0.11, 0.16)
RED_D = (0.55, 0.03, 0.07)
INK = (0.035, 0.02, 0.025)
GREY = (0.30, 0.29, 0.31)
WHITE = (0.96, 0.95, 0.95)
MONO = "DejaVu Sans Mono"

A0, A1 = math.radians(135), math.radians(405)  # 270 deg sweep


def surf(w, h):
    s = cairo.ImageSurface(cairo.FORMAT_RGB24, w, h)
    return s, cairo.Context(s)


def background(c, w, h, cx, cy, glow_r, grid=24, grid_a=0.06):
    c.set_source_rgb(*INK)
    c.paint()
    g = cairo.RadialGradient(cx, cy, 0, cx, cy, glow_r)
    g.add_color_stop_rgba(0, 0.45, 0.02, 0.06, 0.55)
    g.add_color_stop_rgba(1, 0.45, 0.02, 0.06, 0.0)
    c.set_source(g)
    c.paint()
    if grid:
        c.set_line_width(1)
        c.set_source_rgba(1, 0.2, 0.25, grid_a)
        for x in range(0, w, grid):
            c.move_to(x + 0.5, 0); c.line_to(x + 0.5, h)
        for y in range(0, h, grid):
            c.move_to(0, y + 0.5); c.line_to(w, y + 0.5)
        c.stroke()
    # vignette
    v = cairo.RadialGradient(w / 2, h / 2, min(w, h) * 0.35, w / 2, h / 2, max(w, h) * 0.75)
    v.add_color_stop_rgba(0, 0, 0, 0, 0)
    v.add_color_stop_rgba(1, 0, 0, 0, 0.7)
    c.set_source(v)
    c.paint()


def wifi(c, x, y, s, col=RED):
    c.set_source_rgb(*col)
    c.arc(x, y, s * 0.16, 0, 2 * math.pi); c.fill()
    c.set_line_cap(cairo.LINE_CAP_ROUND)
    c.set_line_width(s * 0.17)
    for i, r in enumerate((0.55, 0.95)):
        c.arc(x, y, s * r, math.radians(225), math.radians(315)); c.stroke()


def gauge(c, cx, cy, r, frac=0.78, ticks=True, wifi_glyph=True, needle=True):
    w = r * 0.17
    c.set_line_cap(cairo.LINE_CAP_BUTT)
    # track
    c.set_line_width(w)
    c.set_source_rgb(*GREY)
    c.arc(cx, cy, r, A0, A1); c.stroke()
    # value arc with gradient
    av = A0 + (A1 - A0) * frac
    g = cairo.LinearGradient(cx - r, cy + r, cx + r, cy - r)
    g.add_color_stop_rgb(0, *RED_D)
    g.add_color_stop_rgb(1, *RED)
    c.set_source(g)
    c.arc(cx, cy, r, A0, av); c.stroke()
    # glow on value arc
    c.set_line_width(w * 2.2)
    c.set_source_rgba(*RED, 0.12)
    c.arc(cx, cy, r, A0, av); c.stroke()
    if ticks:
        for i in range(11):
            a = A0 + (A1 - A0) * i / 10
            r0, r1 = r - w * 0.5 - r * 0.05, r - w * 0.5 - r * (0.13 if i % 5 == 0 else 0.08)
            c.set_line_width(max(1, r * (0.022 if i % 5 == 0 else 0.013)))
            c.set_source_rgba(*WHITE, 0.85 if i % 5 == 0 else 0.45)
            c.move_to(cx + r0 * math.cos(a), cy + r0 * math.sin(a))
            c.line_to(cx + r1 * math.cos(a), cy + r1 * math.sin(a)); c.stroke()
    if wifi_glyph:
        wifi(c, cx, cy - r * 0.30, r * 0.30)
    if needle:
        L = r * 0.80
        bw = r * 0.06
        px, py = cx + L * math.cos(av), cy + L * math.sin(av)
        nx, ny = -math.sin(av), math.cos(av)
        c.move_to(cx + nx * bw, cy + ny * bw)
        c.line_to(px, py)
        c.line_to(cx - nx * bw, cy - ny * bw)
        c.close_path()
        c.set_source_rgb(*WHITE); c.fill()
        c.arc(cx, cy, r * 0.13, 0, 2 * math.pi)
        c.set_source_rgb(*INK); c.fill_preserve()
        c.set_line_width(max(1.5, r * 0.035)); c.set_source_rgb(*RED); c.stroke()
        c.arc(cx, cy, r * 0.06, 0, 2 * math.pi); c.set_source_rgb(*RED); c.fill()


def text(c, s, x, y, size, col, bold=True, anchor="l", alpha=1.0, track=0):
    c.select_font_face(MONO, cairo.FONT_SLANT_NORMAL,
                       cairo.FONT_WEIGHT_BOLD if bold else cairo.FONT_WEIGHT_NORMAL)
    c.set_font_size(size)
    adv = c.text_extents(s)[4] + track * (len(s) - 1)
    if anchor == "c": x -= adv / 2
    elif anchor == "r": x -= adv
    c.set_source_rgba(*col, alpha)
    for ch in s:
        c.move_to(x, y); c.show_text(ch)
        x += c.text_extents(ch)[4] + track
    return adv


def scanlines(c, w, h, a=0.10):
    c.set_source_rgba(0, 0, 0, a)
    for y in range(0, h, 3):
        c.rectangle(0, y, w, 1)
    c.fill()


def save(s, path, colors=256):
    s.flush()
    im = Image.frombuffer("RGBA", (s.get_width(), s.get_height()), bytes(s.get_data()),
                          "raw", "BGRA", s.get_stride(), 1).convert("RGB")
    im.quantize(colors=colors, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.FLOYDSTEINBERG).save(path)


# ---------- icon0.png 128x128 (bubble: Vita masks to a circle) ----------
s, c = surf(128, 128)
background(c, 128, 128, 64, 70, 70, grid=16, grid_a=0.05)
gauge(c, 64, 70, 41, frac=0.78)
save(s, OUT + "/icon0.png")

# ---------- startup.png 280x158 (LiveArea gate = tap to launch) ----------
s, c = surf(280, 158)
background(c, 280, 158, 66, 82, 110, grid=14, grid_a=0.05)
gauge(c, 66, 84, 44, frac=0.78)
text(c, "VITA", 128, 62, 26, WHITE)
text(c, "SPEED", 128, 90, 26, RED)
text(c, "TEST", 128, 118, 26, RED)
c.set_source_rgba(*RED, 0.9); c.rectangle(0, 154, 280, 4); c.fill()
scanlines(c, 280, 158, 0.08)
save(s, OUT + "/livearea/contents/startup.png")

# ---------- bg.png 840x500 (LiveArea wallpaper, decorative only) ----------
s, c = surf(840, 500)
background(c, 840, 500, 640, 270, 420, grid=28, grid_a=0.05)
# big faint gauge on the right, bleeding off the edge
c.push_group()
gauge(c, 660, 280, 210, frac=0.78, wifi_glyph=True)
c.pop_group_to_source(); c.paint_with_alpha(0.55)
# circuit traces
c.set_line_width(1.5); c.set_source_rgba(*RED, 0.35)
for pts in [[(0, 430), (180, 430), (230, 380), (420, 380)],
            [(0, 70), (120, 70), (160, 110), (330, 110)],
            [(840, 40), (720, 40), (690, 70)]]:
    c.move_to(*pts[0])
    for p in pts[1:]: c.line_to(*p)
    c.stroke()
    c.arc(*pts[-1], 4, 0, 2 * math.pi); c.fill()
c.set_source_rgba(*RED, 0.8); c.rectangle(0, 0, 840, 3); c.fill()
text(c, "> speed.cloudflare.com", 24, 482, 15, WHITE, bold=False, alpha=0.35)
scanlines(c, 840, 500, 0.08)
save(s, OUT + "/livearea/contents/bg.png")

# ---------- pic0.png 960x544 (launch splash) ----------
s, c = surf(960, 544)
background(c, 960, 544, 770, 290, 420, grid=32, grid_a=0.05)
gauge(c, 772, 292, 158, frac=0.78)
text(c, ">_", 64, 210, 64, RED)
text(c, "VITA", 64 + 110, 210, 64, WHITE)
text(c, "SPEED TEST", 64, 290, 70, RED)
text(c, "latency / download / upload", 66, 340, 22, WHITE, bold=False, alpha=0.7)
c.set_source_rgba(*RED, 0.9); c.rectangle(66, 366, 120, 4); c.fill()
c.set_source_rgba(*RED, 0.8); c.rectangle(0, 0, 960, 3); c.fill()
text(c, "loading...", 66, 500, 18, WHITE, bold=False, alpha=0.4)
scanlines(c, 960, 544, 0.08)
save(s, OUT + "/pic0.png")
print("ok")
