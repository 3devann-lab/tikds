#!/usr/bin/env python3
"""Regenerate resources/icon.png, resources/banner.png and resources/banner.wav.

Usage: python3 tools/make_assets.py [output_dir]
Needs Pillow. The output is deterministic, so running it again gives the same files.
"""
import math
import os
import struct
import sys
import wave

from PIL import Image, ImageDraw, ImageFont

PINK = (0xFF, 0x4F, 0x8B)
AQUA = (0x3F, 0xE0, 0xD0)
SURFACE = (0x1C, 0x1C, 0x24)
TEXT = (0xF5, 0xF5, 0xF7)
SS = 8  # supersampling factor


def lerp(a, b, t):
    return tuple(round(x + (y - x) * t) for x, y in zip(a, b))


def gradient(size):
    w, h = size
    img = Image.new("RGBA", size)
    px = img.load()
    for y in range(h):
        for x in range(w):
            t = (x + y) / (w + h - 2)
            px[x, y] = lerp(PINK, AQUA, t) + (255,)
    return img


def rounded_mask(size, radius):
    mask = Image.new("L", size, 0)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, size[0] - 1, size[1] - 1), radius=radius, fill=255)
    return mask


def play_glyph(draw, cx, cy, r, fill):
    # equilateral-ish triangle, nudged right so it looks centered
    pts = [(cx - r * 0.5 + r * 0.12, cy - r * 0.866), (cx - r * 0.5 + r * 0.12, cy + r * 0.866), (cx + r + r * 0.12, cy)]
    draw.polygon(pts, fill=fill)


def make_icon(size):
    big = size * SS
    tile = gradient((big, big))
    out = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    out.paste(tile, (0, 0), rounded_mask((big, big), int(big * 0.22)))
    d = ImageDraw.Draw(out)
    play_glyph(d, big / 2, big / 2, big * 0.24, TEXT + (255,))
    return out.resize((size, size), Image.LANCZOS)


def font(px):
    try:
        return ImageFont.load_default(size=px)
    except TypeError:
        return ImageFont.load_default()


def make_banner():
    w, h = 256, 128
    big = Image.new("RGBA", (w * SS, h * SS), (0, 0, 0, 0))
    d = ImageDraw.Draw(big)
    d.rounded_rectangle((4 * SS, 14 * SS, (w - 4) * SS, (h - 14) * SS), radius=18 * SS, fill=SURFACE + (255,))
    stripe = gradient(((w - 8) * SS, 6 * SS))
    big.paste(stripe, (4 * SS, (h - 26) * SS), rounded_mask(stripe.size, 3 * SS))
    banner = big.resize((w, h), Image.LANCZOS)

    icon = make_icon(72)
    banner.alpha_composite(icon, (16, 22))

    d = ImageDraw.Draw(banner)
    d.text((98, 30), "ShortTube", font=font(26), fill=TEXT + (255,))
    d.text((98, 60), "3DS", font=font(26), fill=AQUA + (255,))
    return banner


def make_jingle(path, rate=44100):
    notes = [(659.25, 0.00, 0.35), (987.77, 0.14, 0.45), (1318.51, 0.30, 0.75)]
    length = 1.2
    n = int(rate * length)
    frames = bytearray()
    for i in range(n):
        t = i / rate
        s = 0.0
        for freq, start, dur in notes:
            dt = t - start
            if 0 <= dt < dur:
                env = min(1.0, dt / 0.008) * math.exp(-dt * 6.0)
                s += env * (math.sin(2 * math.pi * freq * dt) + 0.25 * math.sin(4 * math.pi * freq * dt))
        v = max(-1.0, min(1.0, s * 0.35))
        sample = int(v * 32767)
        frames += struct.pack("<hh", sample, sample)
    with wave.open(path, "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(rate)
        wf.writeframes(bytes(frames))


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "resources")
    os.makedirs(out, exist_ok=True)
    make_icon(48).save(os.path.join(out, "icon.png"), optimize=True)
    make_banner().save(os.path.join(out, "banner.png"), optimize=True)
    make_jingle(os.path.join(out, "banner.wav"))
    print("assets written to", os.path.abspath(out))


if __name__ == "__main__":
    main()
