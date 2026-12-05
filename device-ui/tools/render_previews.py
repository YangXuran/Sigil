#!/usr/bin/env python3
"""Convert the CardputerZero RGB565 framebuffer and assemble UI previews."""
from pathlib import Path
from PIL import Image, ImageOps
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
SHOTS = ROOT / "screenshot"
raw = (SHOTS / "device-fb0.raw").read_bytes()
pixels = np.frombuffer(raw[: 320 * 170 * 2], dtype="<u2").reshape(170, 320)
rgb = np.empty((170, 320, 3), dtype=np.uint8)
rgb[..., 0] = ((pixels >> 11) & 0x1F) * 255 // 31
rgb[..., 1] = ((pixels >> 5) & 0x3F) * 255 // 63
rgb[..., 2] = (pixels & 0x1F) * 255 // 31
device = Image.fromarray(rgb, "RGB")
device.resize((960, 510), Image.Resampling.NEAREST).save(SHOTS / "device-framebuffer.png")

names = [
    "template_20261116_101230_863.png",
    "template_20261116_101231_067.png",
    "template_20261116_101234_770.png",
    "template_20261116_101234_975.png",
]
canvas = Image.new("RGB", (1320, 760), "#0B100F")
for index, name in enumerate(names):
    image = Image.open(SHOTS / name).convert("RGB").resize((640, 340), Image.Resampling.NEAREST)
    x = 10 + (index % 2) * 660
    y = 10 + (index // 2) * 370
    canvas.paste(image, (x, y))
canvas.save(SHOTS / "sigil-native-preview.png")
print(SHOTS / "device-framebuffer.png")
print(SHOTS / "sigil-native-preview.png")
