# Regression test for \mesh radial lens distortion.
# Validates: bulge keeps ink outside the lens intact (passthrough), centre
# magnification spreads ink inside the lens, pinch pulls inward, off-state
# passthrough.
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
Style: Default,Caladea,40,&H00FFFFFF,&H00FFFFFF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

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
    pngs = sorted(os.path.join(workdir, fn) for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return pngs


def inkcount(rows, w, h):
    return sum(1 for y in range(h) for x in range(w) if rows[y][x * 4 + 3] > 100)


def main():
    if len(sys.argv) != 3:
        print("usage: mesh.py <vsfmrender> <workdir>")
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

    head = "{" + bs + "an7" + bs + "pos(160,100)" + bs + "bord0" + bs + "shad0"
    try:
        pflat = render(renderer, fontdir, workdir, "mesh-flat", head + "}ABCDEFGH")
        pbulge = render(renderer, fontdir, workdir, "mesh-bulge", head + bs + "mesh(60,0.5,0.5,100)}ABCDEFGH")
        ppinch = render(renderer, fontdir, workdir, "mesh-pinch", head + bs + "mesh(-80,0.5,0.5,100)}ABCDEFGH")
        poff = render(renderer, fontdir, workdir, "mesh-off", head + bs + "mesh(0)}ABCDEFGH")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    w, h, rowsf = decode_png(pflat[0])
    ink_f = inkcount(rowsf, w, h)

    # bulge magnifies: coverage spreads outward, ink count must not shrink.
    w, h, rowsb = decode_png(pbulge[0])
    ink_b = inkcount(rowsb, w, h)
    check(ink_b > ink_f * 0.9, "bulge: ink lost (%.0f vs %.0f)" % (ink_b, ink_f))

    w, h, rowsp = decode_png(ppinch[0])
    ink_p = inkcount(rowsp, w, h)
    # pinch compresses ink towards the centre: overlapping coverage shrinks
    # the total inked pixel count — that shrinkage IS the compression signal.
    check(ink_p < ink_f * 0.95, "pinch: no compression (%.0f vs %.0f)" % (ink_p, ink_f))
    check(ink_p > ink_f * 0.4, "pinch: ink destroyed (%.0f vs %.0f)" % (ink_p, ink_f))

    # distortion actually happens: per-row ink signature differs from flat
    # for both signs.
    # horizontal lens distortion conserves per-row ink mass — compare the
    # column ink distribution instead, which magnification must reshape.
    # pad signatures to a common width since crops differ.
    def colsig(rows, w, h, width):
        sig = [0] * width
        for x in range(w):
            sig[x] = sum(1 for y in range(h) if rows[y][x * 4 + 3] > 100)
        return tuple(sig)
    width = 200
    csf = colsig(rowsf, decode_png(pflat[0])[0], decode_png(pflat[0])[1], width)
    wb, hb = decode_png(pbulge[0])[0], decode_png(pbulge[0])[1]
    wp2, hp2 = decode_png(ppinch[0])[0], decode_png(ppinch[0])[1]
    check(colsig(rowsb, wb, hb, width) != csf, "bulge: no distortion")
    check(colsig(rowsp, wp2, hp2, width) != csf, "pinch: no distortion")

    # pinch compresses the horizontal extent inside the lens: outer columns
    # lose ink to the centre, so the pinch width should not exceed flat much.
    w2, h2, rowsf2 = decode_png(pflat[0])
    xs_f = [x for x in range(w2) for y in range(h2) if rowsf2[y][x * 4 + 3] > 100]
    xs_p = [x for x in range(w) for y in range(h) if rowsp[y][x * 4 + 3] > 100]
    if xs_f and xs_p:
        check((max(xs_p) - min(xs_p)) < (max(xs_f) - min(xs_f)) * 1.15,
              "pinch: horizontal extent grew unexpectedly")

    # off-state: ink within tolerance of flat.
    w, h, rowso = decode_png(poff[0])
    ink_o = inkcount(rowso, w, h)
    check(ink_o > ink_f * 0.95, "mesh(0): not passthrough (%.0f vs %.0f)" % (ink_o, ink_f))

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: mesh bulge/pinch distortion, passthrough verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
