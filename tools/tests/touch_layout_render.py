#!/usr/bin/env python3
"""ios-port (build 9): mock PNGs of the on-screen pad from touch_layout_test's JSON (one per device, mode "both").

    python3 tools/tests/touch_layout_render.py layout.json outdir/

Draws the safe area (dashed), the notch side and the home indicator, every control as the overlay draws it (dark
translucent fill, white ring), each hit circle (thin cyan) and the floating stick's zone boundary. The d-pad is shown
holding down-forward (a diagonal: both arms and the corner dot lit) to show the pressed state. Labels are the pad's own
(button roles), no game art.
"""
import json
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont

LABELS = {"BP": ("Y", "BP", (242, 194, 48)), "FP": ("X", "FP", (60, 141, 230)), "BK": ("B", "BK", (229, 72, 63)),
          "FK": ("A", "FK", (93, 194, 30)), "BLOCK": ("RT", "BLOCK", None), "THROW": ("RB", "THROW", None),
          "FLIP": ("LT", "FLIP", None), "TAG": ("LB", "TAG", None), "XRAY": ("LT+RT", "X-RAY", None),
          "BACK": ("Back", "", None), "START": ("Start", "", None)}


def font(size):
    for f in ("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
              "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf"):
        if os.path.exists(f):
            return ImageFont.truetype(f, int(size))
    return ImageFont.load_default()


def dashed_rect(d, box, color, dash=14, width=2):
    x0, y0, x1, y1 = box
    for x in range(int(x0), int(x1), dash * 2):
        d.line([(x, y0), (min(x + dash, x1), y0)], fill=color, width=width)
        d.line([(x, y1), (min(x + dash, x1), y1)], fill=color, width=width)
    for y in range(int(y0), int(y1), dash * 2):
        d.line([(x0, y), (x0, min(y + dash, y1))], fill=color, width=width)
        d.line([(x1, y), (x1, min(y + dash, y1))], fill=color, width=width)


def circle(d, x, y, r, **kw):
    d.ellipse([x - r, y - r, x + r, y + r], **kw)


def render(dev, out_path):
    W, H, s = int(dev["width"]), int(dev["height"]), dev["scale"]
    img = Image.new("RGBA", (W, H))
    bg = ImageDraw.Draw(img)
    for y in range(H):  # neutral gradient standing in for the game picture
        t = y / H
        bg.line([(0, y), (W, y)], fill=(int(40 + 30 * t), int(48 + 20 * t), int(70 - 20 * t), 255))
    over = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(over)
    sl, st, sr, sb = dev["safe"]
    # notch (left side in this orientation) and home indicator
    d.rounded_rectangle([0, H * 0.28, sl * 0.62, H * 0.72], radius=sl * 0.3, fill=(0, 0, 0, 255))
    d.rounded_rectangle([W * 0.36, H - (H - sb) * 0.55 - 5 * s, W * 0.64, H - (H - sb) * 0.55], radius=3 * s,
                        fill=(235, 235, 235, 220))
    dashed_rect(d, (sl, st + 1, sr, sb), (255, 210, 0, 200), dash=int(7 * s), width=max(1, int(s)))
    zx = dev["stick_zone_right"]
    for y in range(0, H, int(10 * s)):
        d.line([(zx, y), (zx, y + 5 * s)], fill=(120, 220, 255, 140), width=max(1, int(s / 2)))
    a = 0.45  # touch_controls_opacity 45 %
    fill = (20, 20, 20, int(255 * a * 0.55))
    fill_on = (255, 255, 255, int(255 * min(1, a * 1.1)))
    ring = (255, 255, 255, int(255 * min(1, a * 1.2)))
    ring_on = (255, 255, 255, int(255 * min(1, a * 2)))
    line = max(2, int(1.25 * s))
    for c in dev["controls"]:
        x, y, r, hr = c["x"], c["y"], c["r"], c["hit_r"]
        circle(d, x, y, hr, outline=(0, 230, 255, 170), width=max(1, int(s / 2)))  # hit circle
        role = c["role"]
        if role == "STICK":
            circle(d, x, y, r, fill=(20, 20, 20, int(255 * a * 0.45 * 0.45)),
                   outline=(255, 255, 255, int(255 * a * 1.2 * 0.45)), width=line)
            circle(d, x, y, r * 0.42, fill=(255, 255, 255, int(255 * a * 0.35)))
            continue
        if role == "DPAD":
            held = {"down", "right"}  # down-forward: a diagonal
            w = r * 0.36
            circle(d, x, y, r * 1.02, fill=(20, 20, 20, int(255 * a * 0.40)), outline=ring_on, width=line)
            arms = {"up": (x - w, y - r * 0.92, x + w, y - w), "down": (x - w, y + w, x + w, y + r * 0.92),
                    "left": (x - r * 0.92, y - w, x - w, y + w), "right": (x + w, y - w, x + r * 0.92, y + w)}
            d.rectangle([x - w, y - w, x + w, y + w], fill=fill)
            for name, box in arms.items():
                on = name in held
                d.rounded_rectangle(box, radius=max(3, w * 0.35), fill=fill_on if on else fill,
                                    outline=ring_on if on else ring, width=line if on else max(1, line // 2))
            circle(d, x + r * 0.58, y + r * 0.58, w * 0.55, fill=fill_on)
            circle(d, x, y, w * 0.45, fill=(255, 255, 255, int(255 * a * 0.9)))
            continue
        big, sub, accent = LABELS.get(role, (role, "", None))
        circle(d, x, y, r, fill=fill, outline=ring, width=line)
        col = accent + (int(255 * min(1, a * 2)),) if accent else (255, 255, 255, int(255 * min(1, a * 2)))
        fb = font(r * (0.62 if sub else 0.55) * (0.75 if len(big) > 3 else 1))
        tw = d.textlength(big, font=fb)
        d.text((x - tw / 2, y - (r * 0.2 if sub else 0) - fb.size * 0.6), big, font=fb, fill=col)
        if sub:
            fs = font(max(8, r * 0.32))
            tw = d.textlength(sub, font=fs)
            d.text((x - tw / 2, y + r * 0.42 - fs.size * 0.6), sub, font=fs, fill=(255, 255, 255, 215))
    img = Image.alpha_composite(img, over)
    cap = ImageDraw.Draw(img)
    cf = font(9 * s)
    cap.text((sl + 6 * s, H * 0.17),
             f"{dev['device']}  {W}x{H} @{s:g}x  movement={dev['mode']}  (yellow: safe area, cyan: hit circles, "
             f"dashed blue: stick zone; d-pad shown holding down-forward)", font=cf, fill=(255, 255, 255, 230))
    img.convert("RGB").save(out_path)


def main():
    data = json.load(open(sys.argv[1]))
    out = sys.argv[2]
    os.makedirs(out, exist_ok=True)
    for dev in data["devices"]:
        if dev["mode"] != "both":
            continue
        name = dev["device"].lower().replace(" ", "_")
        path = os.path.join(out, f"touch_layout_{name}.png")
        render(dev, path)
        print(path)


if __name__ == "__main__":
    main()
