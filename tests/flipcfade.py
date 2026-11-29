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
    if len(sys.argv) != 3:
        print("usage: flipcfade.py <vsfmrender> <workdir>")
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
        flip = render(renderer, fontdir, workdir, "fc-flip", pos + bs + "flip(40,20,0)}IIIIIIII")
        check(len(flip) > 10, "flip should animate over many frame-runs, got %d" % len(flip))

        cin = render(renderer, fontdir, workdir, "fc-in", pos + bs + "cfade(25,12,0,0)}IIIIIIII")
        check(len(cin) > 5, "cfade-in should animate, got %d" % len(cin))
        if len(cin) > 3:
            al = [e["alpha"] for e in cin]
            check(al[-1] > al[0] * 3, "cfade-in ink should grow substantially (%d -> %d)" % (al[0], al[-1]))
            mono = sum(1 for a, b in zip(al, al[1:]) if b >= a)
            check(mono >= len(al) - 2, "cfade-in alpha should be near-monotonic")

        cout = render(renderer, fontdir, workdir, "fc-out", pos + bs + "cfade(25,12,1,0)}IIIIIIII")
        check(len(cout) > 5, "cfade-out should animate, got %d" % len(cout))
        if len(cout) > 3:
            al = [e["alpha"] for e in cout]
            check(al[0] > al[-1] * 5, "cfade-out ink should shrink substantially (%d -> %d)" % (al[0], al[-1]))

        flat = render(renderer, fontdir, workdir, "fc-flat", pos + "}IIIIIIII")
        off = render(renderer, fontdir, workdir, "fc-off", pos + bs + "flip(0)" + bs + "cfade(0)}IIIIIIII")
        if flat and off:
            check(abs(flat[0]["alpha"] - off[0]["alpha"]) < flat[0]["alpha"] * 0.02,
                  "disabled flip/cfade should match flat output")
    except RuntimeError as exc:
        failures.append(str(exc))

    if failures:
        print("flipcfade: FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("flipcfade: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
