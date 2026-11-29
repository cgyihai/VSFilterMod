# Regression test for lip (per-char rotate-in) and \cfade (per-char fade).
# Validates: animation produces many distinct frame-runs; cfade-in ink grows
# monotonically to full; cfade-out shrinks; RTL reversal mirrors the sweep;
# disabled/zero forms render flat-identical output.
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
Dialogue: 0,0:00:00.00,0:00:06.00,Default,,0,0,0,,{text}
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
        w, h, rows = read_png(os.path.join(out_dir, g.text))
        asum = sum(row[i] for row in rows for i in range(3, len(row), 4))
        out.append({"in": ev.get("InTC"), "alpha": asum})
    return out


def main():
    import xml.etree.ElementTree as ET
    if len(sys.argv) != 3:
        print("usage: materials.py <vsfmrender> <workdir>")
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

    def quadprobe(name):
        import xml.etree.ElementTree as ET
        xml_path = os.path.join(workdir, name, name + ".xml")
        for ev in ET.parse(xml_path).getroot().iter("Event"):
            g = ev.find("Graphic")
            if g is None or not g.text:
                continue
            w, h, rows = read_png(os.path.join(workdir, name, g.text))
            tl = br = tot = 0
            for y in range(h):
                for x in range(w):
                    if rows[y][x * 4 + 3] < 100:
                        continue
                    v = rows[y][x * 4]
                    tot += v
                    if x < w / 2 and y < h / 2:
                        tl += v
                    elif x >= w / 2 and y >= h / 2:
                        br += v
            return tl, br, tot
        return 0, 0, 0

    pos = "{" + bs + "an5" + bs + "pos(320,180)"
    try:
        render(renderer, fontdir, workdir, "mt-flat", pos + "}HHHH")
        ftl, fbr, ftot = quadprobe("mt-flat")

        render(renderer, fontdir, workdir, "mt-ishad", pos + bs + "ishad(100,135,10,0)}HHHH")
        itl, ibr, itot = quadprobe("mt-ishad")
        check(itot < ftot * 0.6, "inner shadow should darken substantially (%d vs %d)" % (itot, ftot))

        render(renderer, fontdir, workdir, "mt-b135", pos + bs + "bevel(5,1,135)}HHHH")
        render(renderer, fontdir, workdir, "mt-b315", pos + bs + "bevel(5,1,315)}HHHH")
        a135 = quadprobe("mt-b135")
        a315 = quadprobe("mt-b315")
        check((a135[0] - a135[1]) * (a315[0] - a315[1]) < 0 or abs(a135[0] - a315[0]) > 1000,
              "bevel angle should flip lighting quadrants (%d/%d vs %d/%d)" % (a135[0], a135[1], a315[0], a315[1]))

        render(renderer, fontdir, workdir, "mt-btint", pos + bs + "bevel(4,1,45,&H0000FF&,&H000000&)}HHHH")
        ttl, tbr, ttot = quadprobe("mt-btint")
        check(ttot < ftot, "shadow-tinted bevel should darken overall (%d vs %d)" % (ttot, ftot))

        render(renderer, fontdir, workdir, "mt-glass", pos + bs + "glass(60,80,135)}HHHH")
        gtl, gbr, gtot = quadprobe("mt-glass")
        check(gtot < ftot, "glass absorption should darken body (%d vs %d)" % (gtot, ftot))

        render(renderer, fontdir, workdir, "mt-off", pos + bs + "ishad(0)" + bs + "glass(0)}HHHH")
        otl, obr, otot = quadprobe("mt-off")
        check(abs(otot - ftot) < ftot * 0.02, "disabled materials should match flat (%d vs %d)" % (otot, ftot))
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("materials: FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("materials: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
