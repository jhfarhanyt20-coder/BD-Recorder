"""Makes BD Recorder's icon and short sounds into src/app/res/.
Icon: the BD Gaming Suite look (black rounded square, cyan ring) with a red
record dot in the middle. Sounds: 16-bit mono 44.1 kHz, ~0.2 s, never clip.
Run once after changing the design: python tools/make-assets.py"""
import math
import struct
import wave
from pathlib import Path
from PIL import Image, ImageDraw

OUT = Path(__file__).resolve().parent.parent / "src" / "app" / "res"
OUT.mkdir(parents=True, exist_ok=True)

# ------------------------------------------------------------------ icon
def icon(size):
    s = size * 4  # draw big, scale down = smooth edges
    im = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    r = s * 0.22
    d.rounded_rectangle([0, 0, s - 1, s - 1], radius=r, fill=(10, 10, 12, 255))
    ring = s * 0.075
    m = s * 0.17
    d.ellipse([m, m, s - m, s - m], outline=(0, 209, 255, 255), width=int(ring))
    c = s * 0.34
    d.ellipse([c, c, s - c, s - c], fill=(255, 59, 78, 255))
    return im.resize((size, size), Image.LANCZOS)

sizes = [16, 20, 24, 32, 40, 48, 64, 256]
big = icon(256)
big.save(OUT / "bdrec.ico", sizes=[(n, n) for n in sizes], append_images=[icon(n) for n in sizes[:-1]])

# ------------------------------------------------------------------ sounds
RATE = 44100

def note(freq, ms, vol=0.30):
    n = int(RATE * ms / 1000)
    out = []
    for i in range(n):
        t = i / RATE
        env = min(1.0, i / (RATE * 0.004)) * math.exp(-5.0 * i / n)
        s = math.sin(2 * math.pi * freq * t) + 0.25 * math.sin(2 * math.pi * freq * 2 * t)
        out.append(vol * env * s / 1.25)
    return out

def save(name, samples):
    with wave.open(str(OUT / name), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, s)) * 32767)) for s in samples))

save("rec_start.wav", note(659.25, 70) + note(987.77, 120))        # rising: recording on
save("rec_stop.wav", note(987.77, 70) + note(659.25, 120))         # falling: saved
save("replay_saved.wav", note(783.99, 60) + note(1046.5, 60) + note(1318.5, 110))
save("shot.wav", note(1567.98, 45, 0.22) + note(2093.0, 70, 0.18))
save("replay_on.wav", note(523.25, 70) + note(783.99, 100))
save("replay_off.wav", note(783.99, 70) + note(523.25, 100))
save("error.wav", note(220.0, 120) + note(196.0, 160))
save("mic.wav", note(880.0, 60, 0.2))
print("ok")
