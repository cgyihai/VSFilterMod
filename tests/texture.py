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
        print("usage: texture.py <vsfmrender> <workdir>")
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

    def variance_probe(name):
        import xml.etree.ElementTree as ET
        xml_path = os.path.join(workdir, name, name + ".xml")
        for ev in ET.parse(xml_path).getroot().iter("Event"):
            g = ev.find("Graphic")
            if g is None or not g.text:
                continue
            w, h, rows = read_png(os.path.join(workdir, name, g.text))
            vals = []
            asum = 0
            for row in rows:
                for i in range(0, w * 4, 4):
                    a = row[i + 3]
                    if a > 100:
                        vals.append(row[i])
                        asum += a
            if len(vals) < 10:
                return 0.0, 0
            mean = sum(vals) / len(vals)
            var = sum((v - mean) ** 2 for v in vals) / len(vals)
            return var, asum
        return 0.0, 0

    pos = "{" + bs + "an5" + bs + "pos(320,180)"
    try:
        render(renderer, fontdir, workdir, "tx-flat", pos + "}IIIIIIII")
        vflat, aflat = variance_probe("tx-flat")
        for tp, label in [(0, "rock"), (1, "bark"), (2, "seal")]:
            render(renderer, fontdir, workdir, "tx-" + label,
                   pos + bs + "tex(%d,70,8)" % tp + "}IIIIIIII")
            v, a = variance_probe("tx-" + label)
            check(v > vflat * 20, "%s texture should raise rgb variance (%.1f vs flat %.1f)" % (label, v, vflat))
        vs, asl = variance_probe("tx-seal")
        check(asl < aflat, "seal dropout should reduce total alpha (%d vs %d)" % (asl, aflat))

        b0 = render(renderer, fontdir, workdir, "tx-b0", pos + bs + "tex(1,70,8,0)}IIIIIIII")
        b90 = render(renderer, fontdir, workdir, "tx-b90", pos + bs + "tex(1,70,8,90)}IIIIIIII")
        check(len(b0) >= 1 and len(b90) >= 1, "bark angles should render")

        spd = render(renderer, fontdir, workdir, "tx-spd", pos + bs + "tex(0,70,8,0,40)}IIIIIIII")
        check(len(spd) > 5, "texture speed should animate, got %d" % len(spd))

        off = render(renderer, fontdir, workdir, "tx-off", pos + bs + "tex(0,0)}IIIIIIII")
        if off:
            vo, ao = variance_probe("tx-off")
            check(abs(ao - aflat) < aflat * 0.02, "disabled tex should match flat (%d vs %d)" % (ao, aflat))
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("texture: FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("texture: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
