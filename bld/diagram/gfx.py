"""Small drawing helpers for the XtraBackup animated diagram (Pillow only).

Frames are drawn at SS x the output size and downscaled, which gives
anti-aliased shapes and text without any extra dependency.
"""
import os
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
SS = 2  # supersampling factor

_fonts = {}


def font(size, bold=False, mono=False):
    """Return a cached DejaVu font at output-pixel size (scaled by SS)."""
    key = (size, bold, mono)
    if key not in _fonts:
        name = "DejaVuSansMono.ttf" if mono else (
            "DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf")
        path = os.path.join(HERE, "fonts", name)
        _fonts[key] = ImageFont.truetype(path, size * SS)
    return _fonts[key]


def lerp(a, b, t):
    return a + (b - a) * t


def ease(t):
    """Smoothstep easing, clamped to [0, 1]."""
    t = max(0.0, min(1.0, t))
    return t * t * (3 - 2 * t)


def mix(c1, c2, t):
    """Blend two RGB colours."""
    return tuple(int(round(lerp(a, b, t))) for a, b in zip(c1, c2))


class Canvas:
    """One supersampled frame; all coordinates are output pixels."""

    def __init__(self, w, h, bg):
        self.w, self.h = w, h
        self.img = Image.new("RGB", (w * SS, h * SS), bg)
        self.d = ImageDraw.Draw(self.img)

    @staticmethod
    def _s(v):
        return int(round(v * SS))

    def rect(self, x, y, w, h, fill=None, outline=None, r=8, width=2):
        s = self._s
        self.d.rounded_rectangle([s(x), s(y), s(x + w), s(y + h)], radius=s(r),
                                 fill=fill, outline=outline,
                                 width=s(width) if outline else 0)

    def circle(self, cx, cy, r, fill=None, outline=None, width=2):
        s = self._s
        self.d.ellipse([s(cx - r), s(cy - r), s(cx + r), s(cy + r)], fill=fill,
                       outline=outline, width=s(width) if outline else 0)

    def line(self, pts, fill, width=2):
        s = self._s
        self.d.line([(s(x), s(y)) for x, y in pts], fill=fill, width=s(width),
                    joint="curve")

    def dashed(self, x1, y1, x2, y2, fill, width=2, dash=6, gap=5):
        import math
        L = math.hypot(x2 - x1, y2 - y1)
        if L == 0:
            return
        ux, uy = (x2 - x1) / L, (y2 - y1) / L
        p = 0.0
        while p < L:
            q = min(L, p + dash)
            self.line([(x1 + ux * p, y1 + uy * p), (x1 + ux * q, y1 + uy * q)],
                      fill, width)
            p = q + gap

    def arrow(self, x1, y1, x2, y2, fill, width=2, head=8):
        import math
        self.line([(x1, y1), (x2, y2)], fill, width)
        a = math.atan2(y2 - y1, x2 - x1)
        p1 = (x2 - head * math.cos(a - 0.45), y2 - head * math.sin(a - 0.45))
        p2 = (x2 - head * math.cos(a + 0.45), y2 - head * math.sin(a + 0.45))
        s = self._s
        self.d.polygon([(s(x2), s(y2)), (s(p1[0]), s(p1[1])),
                        (s(p2[0]), s(p2[1]))], fill=fill)

    def text(self, x, y, txt, size=14, fill=(0, 0, 0), bold=False, mono=False,
             anchor="la"):
        self.d.text((self._s(x), self._s(y)), txt, font=font(size, bold, mono),
                    fill=fill, anchor=anchor)

    def text_w(self, txt, size=14, bold=False, mono=False):
        return self.d.textlength(txt, font=font(size, bold, mono)) / SS

    def pill(self, cx, cy, txt, size, fg, bg, bold=True, pad=8):
        """Centered rounded label."""
        w = self.text_w(txt, size, bold) + 2 * pad
        h = size + 10
        self.rect(cx - w / 2, cy - h / 2, w, h, fill=bg, r=h / 2)
        self.text(cx, cy, txt, size, fg, bold, anchor="mm")
        return w

    def badge(self, cx, cy, n, fg, bg, r=12):
        """Numbered step circle."""
        self.circle(cx, cy, r, fill=bg)
        self.text(cx, cy + 0.5, str(n), int(r * 1.15), fg, True, anchor="mm")

    def done(self):
        return self.img.resize((self.w, self.h), Image.LANCZOS)
