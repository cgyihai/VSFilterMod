# Regression test for \fill (m046) — directional fill sweep/reveal.
# Validates: reveal hides the unfilled side for all four directions;
# sweep recolours toward the secondary colour; auto-speed advances over time;
# \t interpolation of prog is per-frame; zero/disabled forms match nofill.
import os
import subprocess
import sys
import xml.etree.ElementTree as ET

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

SCRIPT_TEMPLATE = """[Script Info]
ScriptType: v4.00+
PlayResX: 640
PlayResY: 360
WrapStyle: 0
ScaledBorderAndShadow: yes

[V4+ Styles]
Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding
Style: Default,Caladea,56,&H00FFFFFF,&H000000FF,&H00000000,&H80000000,0,0,0,0,100,100,0,0,0,0,0,7,20,20,20,1

[Events]
Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text
Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{text}
"""


def read_png(path):
    import struct
    import zlib
    data = open(path, "rb").read()
    pos = 8
    width = height = 0
    idat = b""
    while pos < len(data):
        length = struct.unpack(">I", data[pos:pos + 4])[0]
        tag = data[pos + 4:pos + 8]
        if tag == b"IHDR":
            width, height = struct.unpack(">II", data[pos + 8:pos + 16])
        elif tag == b"IDAT":
            idat += data[pos + 8:pos + 8 + length]
        pos += 12 + length
    raw = zlib.decompress(idat)
    stride = width * 4
    rows = []
    prev = bytearray(stride)
    off = 0
    for _ in range(height):
        filt = raw[off]
        row = bytearray(raw[off + 1:off + 1 + stride])
        off += 1 + stride
        for i in range(stride):
            a = row[i - 4] if i >= 4 else 0
            b = prev[i]
            c = prev[i - 4] if i >= 4 else 0
            if filt == 1:
                row[i] = (row[i] + a) & 0xff
            elif filt == 2:
                row[i] = (row[i] + b) & 0xff
            elif filt == 3:
                row[i] = (row[i] + (a + b) // 2) & 0xff
            elif filt == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 0xff
        rows.append(bytes(row))
        prev = row
    return width, height, rows


def analyze(rows, w, h):
    tot = lf = rt = tp = bt = bw = 0
    midx = w // 2
    midy = h // 2
    for y in range(h):
        row = rows[y]
        for x in range(w):
            o = x * 4
            bch = row[o + 2]
            op = row[o + 3]
            tot += op
            if x < midx:
                lf += op
            else:
                rt += op
            if y < midy:
                tp += op
            else:
                bt += op
            bw += op * bch // 255
    return dict(tot=tot, lf=lf, rt=rt, tp=tp, bt=bt, bw=bw)


def geom_of(workdir, name):
    xml_path = os.path.join(workdir, name, name + ".xml")
    for ev in ET.parse(xml_path).getroot().iter("Event"):
        g = ev.find("Graphic")
        if g is not None:
            return (int(g.get("X")), int(g.get("Y")), int(g.get("Width")), int(g.get("Height")))
    return None


def render(renderer, fontdir, workdir, name, text):
    ass_path = os.path.join(workdir, name + ".ass")
    out_dir = os.path.join(workdir, name)
    os.makedirs(out_dir, exist_ok=True)
    xml_path = os.path.join(out_dir, name + ".xml")
    with open(ass_path, "w", encoding="utf-8", newline=chr(10)) as fh:
        fh.write(SCRIPT_TEMPLATE.replace("{text}", text))
    proc = subprocess.run(
        [renderer, "--quiet", "--size", "640x360", "--fps", "25",
         "--fontdir", fontdir, ass_path, xml_path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        raise RuntimeError("%s: %s" % (name, proc.stderr.decode("utf-8", "replace")))
    out = []
    for ev in ET.parse(xml_path).getroot().iter("Event"):
        g = ev.find("Graphic")
        if g is None or not g.text:
            continue
        w, h, rows = read_png(os.path.join(out_dir, g.text))
        out.append((ev.get("InTC"), analyze(rows, w, h)))
    return out


def main():
    if len(sys.argv) != 3:
        print("usage: fill.py <vsfmrender> <workdir>")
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

    pos = "{" + bs + "an5" + bs + "pos(320,180)"
    try:
        base = render(renderer, fontdir, workdir, "fillbase", pos + "}ABCDEFG")
        base_tot = base[0][1]["tot"]

        # directional geometry via BDN crop offsets (PNGs are cropped to ink)
        base = render(renderer, fontdir, workdir, "fillgbase", pos + "}ABCDEFG")
        gx, gy, gw, gh = geom_of(workdir, "fillgbase")

        render(renderer, fontdir, workdir, "filllr", pos + bs + "fill(50,0,1)}ABCDEFG")
        x0, y0, w0, h0 = geom_of(workdir, "filllr")
        check(x0 <= gx + 4, "reveal-LR keeps left edge")
        check(w0 < gw * 0.75, "reveal-LR width shrunk")

        render(renderer, fontdir, workdir, "fillrl", pos + bs + "fill(50,1,1)}ABCDEFG")
        x0, y0, w0, h0 = geom_of(workdir, "fillrl")
        check(x0 > gx + gw * 0.2, "reveal-RL starts right of left edge")
        check(w0 < gw * 0.75, "reveal-RL width shrunk")

        render(renderer, fontdir, workdir, "filltb", pos + bs + "fill(50,2,1)}ABCDEFG")
        x0, y0, w0, h0 = geom_of(workdir, "filltb")
        check(y0 <= gy + 3, "reveal-TB keeps top edge")
        check(h0 < gh * 0.8, "reveal-TB height shrunk")

        render(renderer, fontdir, workdir, "fillbt", pos + bs + "fill(50,3,1)}ABCDEFG")
        x0, y0, w0, h0 = geom_of(workdir, "fillbt")
        check(y0 > gy + 2, "reveal-BT starts below top edge")
        check(h0 < gh * 0.8, "reveal-BT height shrunk")

        # reveal prog 0 hides everything; prog 100 shows everything
        c = render(renderer, fontdir, workdir, "fillz", pos + bs + "fill(0,0,1)}ABCDEFG")
        check(not c or c[0][1]["tot"] < base_tot * 0.02, "reveal-0 hidden")
        c = render(renderer, fontdir, workdir, "fillf", pos + bs + "fill(100,0,1)}ABCDEFG")
        check(c and c[0][1]["tot"] > base_tot * 0.95, "reveal-100 full")

        # sweep full: blue channel dies toward red secondary, ink preserved
        c = render(renderer, fontdir, workdir, "fillsw", pos + bs + "fill(100,0,0)}ABCDEFG")
        m = c[0][1]
        check(m["tot"] > base_tot * 0.95, "sweep preserves ink")
        check(m["bw"] < base_tot * 0.2, "sweep recolours toward secondary")

        # sweep zero = no colouring == baseline blue level
        c = render(renderer, fontdir, workdir, "fillsw0", pos + bs + "fill(0,0,0)}ABCDEFG")
        m = c[0][1]
        check(m["bw"] > base_tot * 0.8, "sweep-0 no recolour")

        # auto speed: reveal grows over time (multiple frame runs)
        c = render(renderer, fontdir, workdir, "fillauto", pos + bs + "fill(0,0,1,60)}ABCDEFG")
        check(len(c) >= 3, "auto-speed animates per-frame")
        if len(c) >= 2:
            check(c[-1][1]["tot"] > c[0][1]["tot"], "auto-speed grows")

        # \t interpolation per-frame
        c = render(renderer, fontdir, workdir, "fillt",
                   pos + bs + "fill(0,0,1)" + bs + "t(0,1000," + bs + "fill(100,0,1))}ABCDEFG")
        check(len(c) >= 3, "t-fill animates per-frame")
    finally:
        pass

    if failures:
        print("fill: FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("fill: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
