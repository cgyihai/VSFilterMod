# Regression test for the \cyl(radius[,angle[,speed]]) cylinder text tag.
# Validates: horizontal compression matches sin(k)/k geometry, per-glyph
# rotation foreshortening (edge glyphs narrower than center), speed rolling
# animation, and disable passthrough.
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
    pngs = sorted(fn for fn in os.listdir(workdir)
                  if fn.startswith(name + "_") and fn.endswith(".png"))
    if not pngs:
        raise RuntimeError("%s: no output bitmaps" % name)
    return [decode_png(os.path.join(workdir, p)) for p in pngs]


def colsig(rows, w, h):
    return tuple(sum(1 for y in range(h) if rows[y][x * 4 + 3] > 100)
                 for x in range(w))


def xextent(rows, w, h):
    xs = [x for x in range(w) for y in range(h) if rows[y][x * 4 + 3] > 100]
    return (min(xs), max(xs)) if xs else None


def clusters(rows, w, h):
    colink = [sum(1 for y in range(h) if rows[y][x * 4 + 3] > 100) for x in range(w)]
    out = []
    cur = []
    for x, c in enumerate(colink):
        if c > 0:
            cur.append(x)
        else:
            if cur:
                out.append(cur)
                cur = []
    if cur:
        out.append(cur)
    return out


def main():
    if len(sys.argv) != 3:
        print("usage: cyl.py <vsfmrender> <workdir>")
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
        flat = render(renderer, fontdir, workdir, "cyl-flat", head + "}ABCDEFGH")
        cyl100 = render(renderer, fontdir, workdir, "cyl-100", head + bs + "cyl(100)}ABCDEFGH")
        cyl0 = render(renderer, fontdir, workdir, "cyl-0", head + bs + "cyl(0)}ABCDEFGH")
        probe = render(renderer, fontdir, workdir, "cyl-probe", head + bs + "cyl(60)}IIIIIIII")
        flatprobe = render(renderer, fontdir, workdir, "cyl-fprobe", head + "}IIIIIIII")
        spin = render(renderer, fontdir, workdir, "cyl-spin", head + bs + "cyl(100,0,180)}ABCDEFGH")
        nospin = render(renderer, fontdir, workdir, "cyl-nospin", head + bs + "cyl(100,0,0)}ABCDEFGH")
    except RuntimeError as exc:
        print("FAIL: %s" % exc)
        return 1

    # --- compression: cylinder width must be meaningfully smaller than flat.
    w, h, rows = flat[0]
    ef = xextent(rows, w, h)
    w, h, rows = cyl100[0]
    ep = xextent(rows, w, h)
    check(ef is not None and ep is not None, "missing ink extents")
    if ef and ep:
        wf = ef[1] - ef[0] + 1
        wp = ep[1] - ep[0] + 1
        ratio = wp / wf
        check(0.65 < ratio < 0.97,
              "compression ratio out of range (%.3f, expect sin geometry ~0.89)" % ratio)

    # --- rotation foreshortening: uniform-probe edge glyphs narrower than center.
    w, h, rows = probe[0]
    cl = clusters(rows, w, h)
    check(len(cl) >= 5, "probe: insufficient glyph clusters (%d)" % len(cl))
    if len(cl) >= 5:
        widths = [len(c) for c in cl]
        mid = widths[len(widths) // 2]
        edge = (widths[0] + widths[-1]) / 2.0
        check(edge / mid < 0.85,
              "edge glyphs not foreshortened (ratio %.2f)" % (edge / mid))
    # flat probe control: widths roughly uniform
    w, h, rows = flatprobe[0]
    cl = clusters(rows, w, h)
    if len(cl) >= 5:
        widths = [len(c) for c in cl]
        mid = widths[len(widths) // 2]
        edge = (widths[0] + widths[-1]) / 2.0
        check(edge / mid > 0.85,
              "flat probe unexpectedly non-uniform (ratio %.2f)" % (edge / mid))

    # --- disable passthrough: cyl(0) identical ink extent behavior to flat.
    w, h, rows = cyl0[0]
    e0 = xextent(rows, w, h)
    if ef and e0:
        wf = ef[1] - ef[0] + 1
        w0 = e0[1] - e0[0] + 1
        check(abs(w0 - wf) <= 2, "cyl(0) width deviates from flat (%d vs %d)" % (w0, wf))

    # --- animation: the BDN muxer collapses identical frames, so a static
    # cylinder yields a single frame while a rolling one yields many.
    check(len(spin) >= 5, "spin: frames collapsed despite speed (%d)" % len(spin))
    check(len(nospin) <= 2, "static: frames diverge despite speed 0 (%d)" % len(nospin))

    if failures:
        for failure in failures:
            print("FAIL: " + failure)
        return 1
    print("OK: compression, foreshortening, disable and rolling verified")
    return 0


if __name__ == "__main__":
    sys.exit(main())
