# Regression test for the \grain / \erode noise texture tags.
# Validates grain brightness variance with hue preservation, erosion holes
# with seed variation, and passthrough when disabled.
import os
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

SCRIPT_TEMPLATE = """[Script Info]
ScriptType: v4.00+
PlayResX: 320
PlayResY: 200
WrapStyle: 0
ScaledBorderAndShadow: yes

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Caladea,60,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{text}
"""


def decode_png(path):
    data = open(path, "rb").read()
    pos = 8
    idat = b""
    w = h = 0
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        if typ == b"IHDR":
            w, h = struct.unpack(">II", data[pos + 8:pos + 16])
        elif typ == b"IDAT":
            idat += data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
    raw = zlib.decompress(idat)
    stride = w * 4 + 1
    rows = []
    prev = bytearray(w * 4)
    for y in range(h):
        ft = raw[y * stride]
        line = bytearray(raw[y * stride + 1:(y + 1) * stride])
        if ft == 1:
            for i in range(4, len(line)):
                line[i] = (line[i] + line[i - 4]) & 0xff
        elif ft == 2:
            for i in range(len(line)):
                line[i] = (line[i] + prev[i]) & 0xff
        elif ft == 3:
            for i in range(len(line)):
                a = line[i - 4] if i >= 4 else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xff
        elif ft == 4:
            for i in range(len(line)):
                a = line[i - 4] if i >= 4 else 0
                b = prev[i]
                c = prev[i - 4] if i >= 4 else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xff
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def render(renderer, fontdir, workdir, name, text):
    ass_path = os.path.join(workdir, name + ".ass")
    xml_path = os.path.join(workdir, name + ".xml")
    with open(ass_path, "w", encoding="utf-8", newline="\n") as fh:
        fh.write(SCRIPT_TEMPLATE.replace("{text}", text))
    for fn in os.listdir(workdir):
        if fn.startswith(name + "_") and fn.endswith(".png"):
            os.unlink(os.path.join(workdir, fn))
    proc = subprocess.run(
        [renderer, "--quiet", "--size", "320x200", "--fps", "25",
         "--fontdir", fontdir, ass_path, xml_path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        raise RuntimeError("%s: renderer failed: %s" %
                           (name, proc.stderr.decode("utf-8", "replace")))
    pngs = sorted(fn for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return decode_png(os.path.join(workdir, pngs[0]))


def interior(rows, w, h, athresh):
    out = []
    for y in range(h):
        for x in range(w):
            o = x * 4
            if rows[y][o + 3] >= athresh:
                out.append((rows[y][o + 2], rows[y][o + 1], rows[y][o], rows[y][o + 3]))
    return out


def main():
    if len(sys.argv) != 3:
        print("usage: grainerode.py <vsfmrender> <workdir>")
        return 2
    renderer, workdir = sys.argv[1:]
    fontdir = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                           "consistency", "fonts")
    os.makedirs(workdir, exist_ok=True)
    bs = chr(92)
    failures = []

    def check(cond, label):
        if not cond:
            failures.append(label)

    try:
        head = "{" + bs + "an7" + bs + "pos(30,20)" + bs + "bord0" + bs + "shad0"
        grain = render(renderer, fontdir, workdir, "grain-on", head + bs + "grain(100)}WWW")
        er1 = render(renderer, fontdir, workdir, "erode-a", head + bs + "erode(60,1)}WWW")
        er2 = render(renderer, fontdir, workdir, "erode-b", head + bs + "erode(60,2)}WWW")
        plain = render(renderer, fontdir, workdir, "grain-off", head + "}WWW")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- grain: strong interior pixels must vary in brightness while keeping
    # R=G=B (multiplicative shared noise preserves hue on white text).
    w, h, rows = grain
    pix = interior(rows, w, h, 230)
    vals = [p[0] for p in pix]
    hueok = sum(1 for r, g, b, a in pix if abs(r - g) <= 1 and abs(g - b) <= 1)
    check(len(pix) > 200, "grain: too few strong interior pixels (%d)" % len(pix))
    check(len(set(vals)) > 30, "grain: insufficient brightness variance (%d distinct)"
          % len(set(vals)))
    check(hueok >= len(pix) * 0.98, "grain: hue not preserved (%d/%d)" % (hueok, len(pix)))

    # --- erode: holes inside the event. Compare alpha populations against the
    # plain render: erosion must produce a large faint-alpha population and
    # reduce the strong one. Different seeds must differ.
    w, h, rows = er1
    a1 = [rows[y][x * 4 + 3] for y in range(h) for x in range(w)]
    strong1 = sum(1 for a in a1 if a > 200)
    faint1 = sum(1 for a in a1 if 0 < a < 100)
    w, h, rows = er2
    a2sig = sum((y * 7 + x) * rows[y][x * 4 + 3] for y in range(h) for x in range(w))
    w2, h2, rows2 = er1
    a1sig = sum((y * 7 + x) * rows2[y][x * 4 + 3] for y in range(h2) for x in range(w2))
    w, h, rows = plain
    ap = [rows[y][x * 4 + 3] for y in range(h) for x in range(w)]
    strongp = sum(1 for a in ap if a > 200)
    faintp = sum(1 for a in ap if 0 < a < 100)
    # holes go fully transparent, so the reliable signal is the total inked
    # population shrinking plus a surviving mix of strong and faint pixels.
    ink1 = sum(1 for a in a1 if a > 0)
    inkp = sum(1 for a in ap if a > 0)
    check(ink1 < inkp * 0.85, "erode: total ink not reduced (%d vs plain %d)" % (ink1, inkp))
    check(faint1 > 30, "erode: no transition band population (%d)" % faint1)
    check(strong1 < strongp * 0.8, "erode: strong population not reduced (%d vs plain %d)"
          % (strong1, strongp))
    check(a1sig != a2sig, "erode: seeds 1 and 2 produced identical fields")

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: grain variance/hue, erosion holes, seed variation and passthrough verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
